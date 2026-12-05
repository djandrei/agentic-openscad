#include "mcp/library/Download.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <string>

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>

#include "core/HTTPClient.h"
#include "mcp/protocol/Registry.h"

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
namespace ssl = net::ssl;
using tcp = net::ip::tcp;

namespace mcp::library {

namespace {

constexpr int kMaxRedirects = 5;

std::string readLocal(const std::filesystem::path& path)
{
  std::ifstream in(path, std::ios::binary);
  if (!in) throw ToolError("cannot read " + path.string());
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Fetched {
  unsigned status = 0;
  std::string location;
  std::string body;
};

// The first non-empty one of the named environment variables.
std::string firstEnv(std::initializer_list<const char *> names)
{
  for (const char *name : names) {
    const char *value = std::getenv(name);
    if (value && *value) return value;
  }
  return {};
}

std::string lowercase(std::string text)
{
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return text;
}

// no_proxy / NO_PROXY: comma-separated host names. "*" matches every host;
// "example.com" and ".example.com" both match example.com and its
// subdomains. Ports and CIDR ranges are not supported.
bool bypassesProxy(const std::string& host)
{
  const std::string target = lowercase(host);
  std::stringstream entries(firstEnv({"no_proxy", "NO_PROXY"}));
  std::string entry;
  while (std::getline(entries, entry, ',')) {
    entry.erase(0, entry.find_first_not_of(" \t"));
    entry.erase(entry.find_last_not_of(" \t") + 1);
    entry = lowercase(entry);
    if (entry.empty()) continue;
    if (entry == "*") return true;
    if (entry.front() == '.') entry.erase(0, 1);
    if (target == entry) return true;
    const bool isSubdomain = target.size() > entry.size() &&
                             target.compare(target.size() - entry.size(), entry.size(), entry) == 0 &&
                             target[target.size() - entry.size() - 1] == '.';
    if (isSubdomain) return true;
  }
  return false;
}

// The proxy for `url`: https_proxy / HTTPS_PROXY for https URLs, http_proxy /
// HTTP_PROXY for http URLs, unless no_proxy exempts the host. Only http://
// proxies without credentials are supported; a value without a scheme is
// taken as http://.
std::optional<ParsedURL> proxyFor(const ParsedURL& url)
{
  const std::string proxy = url.scheme == "https" ? firstEnv({"https_proxy", "HTTPS_PROXY"})
                                                  : firstEnv({"http_proxy", "HTTP_PROXY"});
  if (proxy.empty() || bypassesProxy(url.host)) return std::nullopt;
  const ParsedURL parsed = parseURL(proxy.find("://") == std::string::npos ? "http://" + proxy : proxy);
  // The messages leave out the proxy value: it may carry credentials.
  if (!parsed.error.empty())
    throw ToolError("invalid proxy setting for " + url.scheme + ": " + parsed.error);
  if (parsed.scheme != "http") {
    throw ToolError("unsupported proxy setting for " + url.scheme +
                    ": only http:// proxies are supported");
  }
  if (!parsed.userinfo.empty()) {
    throw ToolError("unsupported proxy setting for " + url.scheme +
                    ": proxy credentials are not supported");
  }
  return parsed;
}

// `target` is the request target: the path for a direct request, the
// absolute URL for a plain-HTTP request through a proxy.
template <typename Stream>
Fetched exchange(Stream& stream, const ParsedURL& url, const std::string& target)
{
  http::request<http::empty_body> request{http::verb::get, target, 11};
  request.set(http::field::host, url.host_header);
  request.set(http::field::user_agent, "agentic-openscad");
  request.set(http::field::accept, "*/*");
  http::write(stream, request);

  beast::flat_buffer buffer;
  http::response_parser<http::string_body> parser;
  parser.body_limit(std::numeric_limits<std::uint64_t>::max());
  http::read(stream, buffer, parser);
  auto response = parser.release();
  Fetched result;
  result.status = response.result_int();
  if (response.count(http::field::location))
    result.location = std::string(response[http::field::location]);
  result.body = std::move(response.body());
  return result;
}

// Asks the proxy connected on `stream` for a tunnel to the host and port of
// `url` (HTTP CONNECT). Throws ToolError unless the proxy answers 2xx.
void openTunnel(beast::tcp_stream& stream, const ParsedURL& url, const ParsedURL& proxy)
{
  const std::string authority =
    (url.ipv6 ? "[" + url.host + "]" : url.host) + ":" + std::to_string(url.port);
  http::request<http::empty_body> request{http::verb::connect, authority, 11};
  request.set(http::field::host, authority);
  request.set(http::field::user_agent, "agentic-openscad");
  http::write(stream, request);

  beast::flat_buffer buffer;
  http::response_parser<http::empty_body> parser;
  parser.skip(true);  // the response to CONNECT has no body
  http::read(stream, buffer, parser);
  const unsigned status = parser.get().result_int();
  if (status < 200 || status >= 300) {
    throw ToolError("proxy " + proxy.host_header + " refused a tunnel to " + authority + ": HTTP " +
                    std::to_string(status));
  }
  if (buffer.size() != 0) {
    throw ToolError("proxy " + proxy.host_header + " sent unexpected data after accepting the tunnel");
  }
}

Fetched fetchOnce(const std::string& urlText)
{
  const ParsedURL url = parseURL(urlText);
  if (!url.error.empty()) throw ToolError("invalid URL " + urlText + ": " + url.error);
  if (url.scheme != "https" && url.scheme != "http") {
    throw ToolError("unsupported URL scheme in " + urlText);
  }
  // Through a proxy only the proxy's name is resolved here; the proxy
  // resolves the target host.
  const std::optional<ParsedURL> proxy = proxyFor(url);
  const ParsedURL& peer = proxy ? *proxy : url;
  net::io_context ioc;
  tcp::resolver resolver(ioc);
  const auto endpoints = resolver.resolve(peer.host, std::to_string(peer.port));

  if (url.scheme == "https") {
    ssl::context ctx(ssl::context::tlsv12_client);
    ctx.set_default_verify_paths();
    ctx.set_verify_mode(ssl::verify_peer);
    beast::ssl_stream<beast::tcp_stream> stream(ioc, ctx);
    if (!SSL_set_tlsext_host_name(stream.native_handle(), url.host.c_str())) {
      throw ToolError("cannot set TLS server name for " + url.host);
    }
    beast::get_lowest_layer(stream).connect(endpoints);
    if (proxy) openTunnel(beast::get_lowest_layer(stream), url, *proxy);
    stream.handshake(ssl::stream_base::client);
    Fetched result = exchange(stream, url, url.target);
    beast::error_code ec;
    stream.shutdown(ec);
    return result;
  }
  beast::tcp_stream stream(ioc);
  stream.connect(endpoints);
  Fetched result = exchange(stream, url, proxy ? urlText : url.target);
  beast::error_code ec;
  stream.socket().shutdown(tcp::socket::shutdown_both, ec);
  return result;
}

std::string resolveLocation(const std::string& base, const std::string& location)
{
  if (location.rfind("http://", 0) == 0 || location.rfind("https://", 0) == 0) return location;
  const ParsedURL url = parseURL(base);
  const std::string origin = url.scheme + "://" + url.host_header;
  if (!location.empty() && location[0] == '/') return origin + location;
  const auto slash = base.rfind('/');
  return (slash == std::string::npos ? base : base.substr(0, slash)) + "/" + location;
}

}  // namespace

std::string download(const std::string& url)
{
  if (url.rfind("file://", 0) == 0) return readLocal(url.substr(7));
  if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return readLocal(url);

  std::string current = url;
  for (int hop = 0; hop <= kMaxRedirects; ++hop) {
    Fetched fetched;
    try {
      fetched = fetchOnce(current);
    } catch (const ToolError&) {
      throw;
    } catch (const std::exception& e) {
      throw ToolError("download failed for " + current + ": " + e.what());
    }
    if (fetched.status >= 300 && fetched.status < 400 && !fetched.location.empty()) {
      current = resolveLocation(current, fetched.location);
      continue;
    }
    if (fetched.status >= 400) {
      throw ToolError("download failed for " + current + ": HTTP " + std::to_string(fetched.status),
                      nlohmann::json{{"status", fetched.status}, {"url", current}});
    }
    return fetched.body;
  }
  throw ToolError("too many redirects for " + url);
}

}  // namespace mcp::library
