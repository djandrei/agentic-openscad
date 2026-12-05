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

const char *const kProxyVariables[] = {"http_proxy",  "HTTP_PROXY", "https_proxy",
                                       "HTTPS_PROXY", "no_proxy",   "NO_PROXY"};

void setEnv(const char *name, const std::optional<std::string>& value)
{
#ifdef _WIN32
  _putenv_s(name, value ? value->c_str() : "");
#else
  if (value) setenv(name, value->c_str(), 1);
  else unsetenv(name);
#endif
}

// Clears the proxy variables for the test and restores them afterwards.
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

// Accepts one connection on a loopback port, records the request line and
// answers with `status` and `body`. Stands in for a proxy or an origin server.
struct OneShotServer {
  net::io_context ioc;
  tcp::acceptor acceptor{ioc, tcp::endpoint(net::ip::make_address("127.0.0.1"), 0)};
  std::string method;
  std::string target;
  std::thread thread;

  OneShotServer(unsigned status, std::string body)
  {
    thread = std::thread([this, status, body = std::move(body)] {
      tcp::socket socket(ioc);
      acceptor.accept(socket);
      beast::flat_buffer buffer;
      http::request<http::string_body> req;
      http::read(socket, buffer, req);
      method = std::string(req.method_string());
      target = std::string(req.target());
      http::response<http::string_body> res{static_cast<http::status>(status), 11};
      res.body() = body;
      res.prepare_payload();
      http::write(socket, res);
      beast::error_code ec;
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
