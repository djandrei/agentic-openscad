#include "mcp/library/Download.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <sstream>
#include <string>

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>
#include <openssl/evp.h>

#include "core/HTTPClient.h"
#include "mcp/Capabilities.h"
#include "mcp/protocol/Registry.h"

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
namespace ssl = net::ssl;
using tcp = net::ip::tcp;

namespace mcp::library {

namespace {

constexpr int kMaxRedirects = 5;
constexpr std::uint64_t kDefaultMaxDownloadMegabytes = 64;
constexpr const char *kMaxDownloadVariable = "AGENTIC_OPENSCAD_MAX_DOWNLOAD_MB";

bool plainHttpAllowed = false;

bool startsWith(const std::string& text, const char *prefix)
{
  return text.rfind(prefix, 0) == 0;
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
  const std::uint64_t limit = maxDownloadBytes();
  parser.body_limit(limit);
  beast::error_code ec;
  http::read(stream, buffer, parser, ec);
  if (ec == http::error::body_limit) {
    throw ToolError("download of " + url.scheme + "://" + url.host_header + url.target +
                    " aborted: larger than the limit of " + std::to_string(limit / (1024 * 1024)) +
                    " MB (" + kMaxDownloadVariable + ")");
  }
  if (ec) throw beast::system_error(ec);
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
  if (url.scheme != "https" && !(url.scheme == "http" && plainHttpAllowed)) {
    throw ToolError("refused to download " + urlText + ": only https:// URLs are allowed");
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

std::uint64_t maxDownloadBytes()
{
  const char *value = std::getenv(kMaxDownloadVariable);
  if (!value || !*value) return kDefaultMaxDownloadMegabytes * 1024 * 1024;
  const std::string text = value;
  const bool digits = text.size() <= 9 && text.find_first_not_of("0123456789") == std::string::npos;
  const std::uint64_t megabytes = digits ? std::stoull(text) : 0;
  if (megabytes == 0) {
    throw ToolError(std::string(kMaxDownloadVariable) + " must be a positive whole number of megabytes");
  }
  return megabytes * 1024 * 1024;
}

std::string sha256Hex(const std::string& data)
{
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int length = 0;
  if (!EVP_Digest(data.data(), data.size(), digest, &length, EVP_sha256(), nullptr)) {
    throw ToolError("cannot compute SHA-256");
  }
  static const char hex[] = "0123456789abcdef";
  std::string result;
  for (unsigned int i = 0; i < length; ++i) {
    result += hex[digest[i] >> 4];
    result += hex[digest[i] & 0x0f];
  }
  return result;
}

namespace testing {
void allowPlainHttp(bool allow)
{
  plainHttpAllowed = allow;
}
}  // namespace testing

std::string download(const std::string& url)
{
  if (networkOff()) {
    throw ToolError("refused to download " + url +
                    ": the network capability is switched off (AGENTIC_CAPABILITIES_OFF)");
  }
  if (!startsWith(url, "https://") && !(plainHttpAllowed && startsWith(url, "http://"))) {
    throw ToolError("refused to download " + url + ": only https:// URLs are allowed");
  }
  maxDownloadBytes();  // an invalid limit fails before any connection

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
      const std::string next = resolveLocation(current, fetched.location);
      // Redirects must stay on https, even from a test's plain-http server.
      if (!startsWith(next, "https://")) {
        throw ToolError("refused redirect from " + current + " to " + next +
                        ": only https:// URLs are allowed");
      }
      current = next;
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
