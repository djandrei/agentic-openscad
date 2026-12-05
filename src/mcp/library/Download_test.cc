#include "mcp/library/Download.h"

#include <catch2/catch_all.hpp>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <thread>

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include "mcp/protocol/Registry.h"

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
using tcp = net::ip::tcp;

namespace {

const char *const kProxyVariables[] = {"http_proxy",
                                       "HTTP_PROXY",
                                       "https_proxy",
                                       "HTTPS_PROXY",
                                       "no_proxy",
                                       "NO_PROXY",
                                       "AGENTIC_OPENSCAD_MAX_DOWNLOAD_MB"};

void setEnv(const char *name, const std::optional<std::string>& value)
{
#ifdef _WIN32
  _putenv_s(name, value ? value->c_str() : "");
#else
  if (value) setenv(name, value->c_str(), 1);
  else unsetenv(name);
#endif
}

// Clears the proxy and size-limit variables for the test and restores them afterwards.
struct ProxyEnvironment {
  std::map<std::string, std::optional<std::string>> saved;
  ProxyEnvironment()
  {
    for (const char *name : kProxyVariables) {
      const char *value = std::getenv(name);
      saved[name] = value ? std::optional<std::string>(value) : std::nullopt;
      setEnv(name, std::nullopt);
    }
  }
  ~ProxyEnvironment()
  {
    for (const auto& [name, value] : saved) setEnv(name.c_str(), value);
  }
  void set(const char *name, const std::string& value) { setEnv(name, value); }
};

// Lets download() use plain http:// for the duration of a test, so the
// loopback servers below can stand in for https ones.
struct PlainHttp {
  PlainHttp() { mcp::library::testing::allowPlainHttp(true); }
  ~PlainHttp() { mcp::library::testing::allowPlainHttp(false); }
};

// Accepts one connection on a loopback port, records the request line and
// answers with `status`, `body` and an optional Location header, with a
// Content-Length or chunked. Stands in for a proxy or an origin server.
struct OneShotServer {
  net::io_context ioc;
  tcp::acceptor acceptor{ioc, tcp::endpoint(net::ip::make_address("127.0.0.1"), 0)};
  std::string method;
  std::string target;
  std::thread thread;

  OneShotServer(unsigned status, std::string body, std::string location = "", bool chunked = false)
  {
    thread =
      std::thread([this, status, body = std::move(body), location = std::move(location), chunked] {
        // Error codes, not exceptions: the client may hang up early.
        beast::error_code ec;
        tcp::socket socket(ioc);
        acceptor.accept(socket, ec);
        if (ec) return;
        beast::flat_buffer buffer;
        http::request<http::string_body> req;
        http::read(socket, buffer, req, ec);
        if (ec) return;
        method = std::string(req.method_string());
        target = std::string(req.target());
        http::response<http::string_body> res{static_cast<http::status>(status), 11};
        if (!location.empty()) res.set(http::field::location, location);
        res.body() = body;
        if (chunked) res.chunked(true);
        else res.prepare_payload();
        http::write(socket, res, ec);
        socket.shutdown(tcp::socket::shutdown_both, ec);
      });
  }
  ~OneShotServer()
  {
    if (thread.joinable()) thread.join();
  }
  std::string address() const { return "127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()); }
};

// A loopback port with nothing listening on it.
std::string closedAddress()
{
  net::io_context ioc;
  tcp::acceptor acceptor(ioc, tcp::endpoint(net::ip::make_address("127.0.0.1"), 0));
  return "127.0.0.1:" + std::to_string(acceptor.local_endpoint().port());
}

}  // namespace

TEST_CASE("download sends plain HTTP to the proxy with the absolute URL", "[mcp][library][proxy]")
{
  ProxyEnvironment env;
  PlainHttp plainHttp;
  OneShotServer proxy(200, "payload");
  env.set("http_proxy", proxy.address());  // no scheme: taken as http://
  // .invalid never resolves, so this only succeeds through the proxy.
  REQUIRE(mcp::library::download("http://example.invalid/lib.zip") == "payload");
  proxy.thread.join();
  REQUIRE(proxy.method == "GET");
  REQUIRE(proxy.target == "http://example.invalid/lib.zip");
}

TEST_CASE("download tunnels HTTPS through the proxy with CONNECT", "[mcp][library][proxy]")
{
  ProxyEnvironment env;
  OneShotServer proxy(403, "");
  env.set("HTTPS_PROXY", "http://" + proxy.address());
  REQUIRE_THROWS_WITH(
    mcp::library::download("https://example.invalid/lib.zip"),
    Catch::Matchers::ContainsSubstring("refused a tunnel to example.invalid:443: HTTP 403"));
  proxy.thread.join();
  REQUIRE(proxy.method == "CONNECT");
  REQUIRE(proxy.target == "example.invalid:443");
}

TEST_CASE("download bypasses the proxy for hosts in no_proxy", "[mcp][library][proxy]")
{
  ProxyEnvironment env;
  PlainHttp plainHttp;
  OneShotServer origin(200, "direct");
  env.set("http_proxy", "http://" + closedAddress());
  env.set("NO_PROXY", "example.com, 127.0.0.1");
  REQUIRE(mcp::library::download("http://" + origin.address() + "/lib.zip") == "direct");
  origin.thread.join();
  REQUIRE(origin.target == "/lib.zip");
}

TEST_CASE("download refuses proxies it cannot use without leaking the setting", "[mcp][library][proxy]")
{
  ProxyEnvironment env;
  env.set("https_proxy", "http://user:hunter2@127.0.0.1:1");
  try {
    mcp::library::download("https://example.invalid/lib.zip");
    FAIL("expected a ToolError");
  } catch (const mcp::ToolError& e) {
    const std::string message = e.what();
    REQUIRE(message.find("credentials are not supported") != std::string::npos);
    REQUIRE(message.find("hunter2") == std::string::npos);
  }

  env.set("https_proxy", "socks5://127.0.0.1:1080");
  REQUIRE_THROWS_AS(mcp::library::download("https://example.invalid/lib.zip"), mcp::ToolError);
}

TEST_CASE("download refuses everything but https URLs", "[mcp][library][download]")
{
  ProxyEnvironment env;
  for (const std::string url : {"http://example.invalid/lib.zip", "file:///etc/hostname",
                                "/etc/hostname", "lib.zip", "ftp://example.invalid/lib.zip"}) {
    INFO(url);
    REQUIRE_THROWS_WITH(mcp::library::download(url),
                        "refused to download " + url + ": only https:// URLs are allowed");
  }
}

TEST_CASE("download refuses a redirect to http", "[mcp][library][download]")
{
  ProxyEnvironment env;
  PlainHttp plainHttp;
  OneShotServer origin(302, "", "http://example.invalid/lib.zip");
  const std::string url = "http://" + origin.address() + "/lib.zip";
  REQUIRE_THROWS_WITH(mcp::library::download(url),
                      "refused redirect from " + url +
                        " to http://example.invalid/lib.zip: only https:// URLs are allowed");
  origin.thread.join();
  REQUIRE(origin.target == "/lib.zip");
}

TEST_CASE("download aborts once the size limit is exceeded", "[mcp][library][download]")
{
  ProxyEnvironment env;
  PlainHttp plainHttp;
  env.set("AGENTIC_OPENSCAD_MAX_DOWNLOAD_MB", "1");
  const std::string limit = std::string(1024 * 1024, 'x');
  const auto larger = Catch::Matchers::ContainsSubstring(
    "aborted: larger than the limit of 1 MB (AGENTIC_OPENSCAD_MAX_DOWNLOAD_MB)");

  {  // Exactly at the limit is fine.
    OneShotServer origin(200, limit);
    REQUIRE(mcp::library::download("http://" + origin.address() + "/a").size() == limit.size());
  }
  {  // Content-Length over the limit: refused before the body is read.
    OneShotServer origin(200, limit + "y");
    REQUIRE_THROWS_WITH(mcp::library::download("http://" + origin.address() + "/b"), larger);
  }
  {  // Chunked, no length announced: aborted once the limit is passed.
    OneShotServer origin(200, limit + "y", "", true);
    REQUIRE_THROWS_WITH(mcp::library::download("http://" + origin.address() + "/c"), larger);
  }

  for (const char *invalid : {"0", "-1", "ten", "1.5"}) {
    env.set("AGENTIC_OPENSCAD_MAX_DOWNLOAD_MB", invalid);
    REQUIRE_THROWS_WITH(mcp::library::download("https://example.invalid/lib.zip"),
                        Catch::Matchers::ContainsSubstring("must be a positive whole number"));
  }
  env.set("AGENTIC_OPENSCAD_MAX_DOWNLOAD_MB", "");
  REQUIRE(mcp::library::maxDownloadBytes() == 64ull * 1024 * 1024);
}

TEST_CASE("sha256Hex matches the standard test vector", "[mcp][library][download]")
{
  REQUIRE(mcp::library::sha256Hex("abc") ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}
