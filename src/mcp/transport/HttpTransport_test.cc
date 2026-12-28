#include "mcp/transport/HttpTransport.h"

#include <atomic>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <future>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include "mcp/protocol/CallContext.h"
#include "mcp/protocol/Registry.h"
#include "mcp/protocol/Server.h"

using nlohmann::json;
namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
using tcp = net::ip::tcp;

namespace {

const std::string kInitialize =
  R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18"}})";

struct Fixture {
  mcp::ToolRegistry tools;
  mcp::ResourceRegistry resources;
  mcp::PromptRegistry prompts;
  mcp::Server server{mcp::ServerInfo{"t", "1", ""}, tools, resources, prompts};
  mcp::HttpOptions options;
  Fixture() { options.token = "secret"; }
  std::map<std::string, std::string> authHeaders() { return {{"authorization", "Bearer secret"}}; }
};

http::response<http::string_body> post(unsigned short port, const std::string& body,
                                       const std::string& token)
{
  net::io_context ioc;
  tcp::socket socket(ioc);
  socket.connect(tcp::endpoint(net::ip::make_address("127.0.0.1"), port));
  http::request<http::string_body> req{http::verb::post, "/mcp", 11};
  req.set(http::field::host, "127.0.0.1");
  req.set(http::field::content_type, "application/json");
  req.set(http::field::accept, "application/json, text/event-stream");
  if (!token.empty()) req.set(http::field::authorization, "Bearer " + token);
  req.body() = body;
  req.prepare_payload();
  http::write(socket, req);
  beast::flat_buffer buffer;
  http::response<http::string_body> res;
  http::read(socket, buffer, res);
  return res;
}

}  // namespace

TEST_CASE("HTTP transport rejects wrong path, bad origin, missing token and non-POST", "[mcp][http]")
{
  Fixture f;
  mcp::HttpTransport transport(f.server, f.options);

  REQUIRE(transport.handle("POST", "/other", f.authHeaders(), kInitialize).status == 404);

  auto badOrigin = f.authHeaders();
  badOrigin["origin"] = "http://evil.example.com";
  REQUIRE(transport.handle("POST", "/mcp", badOrigin, kInitialize).status == 403);

  auto goodOrigin = f.authHeaders();
  goodOrigin["origin"] = "http://localhost:3000";
  REQUIRE(transport.handle("POST", "/mcp", goodOrigin, kInitialize).status == 200);

  REQUIRE(transport.handle("POST", "/mcp", {}, kInitialize).status == 401);
  REQUIRE(transport.handle("POST", "/mcp", {{"authorization", "Bearer wrong"}}, kInitialize).status ==
          401);

  auto get = transport.handle("GET", "/mcp", f.authHeaders(), "");
  REQUIRE(get.status == 405);
  REQUIRE(get.headers.at("Allow") == "POST");
  REQUIRE(transport.handle("DELETE", "/mcp", f.authHeaders(), "").status == 405);
}

TEST_CASE("HTTP transport returns JSON-RPC responses and 202 for notifications", "[mcp][http]")
{
  Fixture f;
  mcp::HttpTransport transport(f.server, f.options);

  auto response = transport.handle("POST", "/mcp?x=1", f.authHeaders(), kInitialize);
  REQUIRE(response.status == 200);
  REQUIRE(response.contentType == "application/json");
  json body = json::parse(response.body);
  REQUIRE(body["result"]["protocolVersion"] == "2025-06-18");

  auto accepted = transport.handle("POST", "/mcp", f.authHeaders(),
                                   R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
  REQUIRE(accepted.status == 202);
  REQUIRE(accepted.body.empty());

  auto parseError = transport.handle("POST", "/mcp", f.authHeaders(), "nope");
  REQUIRE(parseError.status == 200);
  REQUIRE(json::parse(parseError.body)["error"]["code"] == -32700);
}

TEST_CASE("HTTP transport serves requests on a loopback socket", "[mcp][http]")
{
  Fixture f;
  int executions = 0;
  mcp::HttpTransport transport(f.server, f.options, [&](const std::function<void()>& fn) {
    ++executions;
    fn();
  });
  transport.start();
  REQUIRE(transport.running());
  REQUIRE(transport.port() != 0);
  REQUIRE(transport.url() == "http://127.0.0.1:" + std::to_string(transport.port()) + "/mcp");

  auto res = post(transport.port(), kInitialize, "secret");
  REQUIRE(res.result_int() == 200);
  REQUIRE(json::parse(res.body())["result"]["serverInfo"]["name"] == "t");
  REQUIRE(executions == 1);

  auto denied = post(transport.port(), kInitialize, "");
  REQUIRE(denied.result_int() == 401);

  transport.stop();
  REQUIRE_FALSE(transport.running());
}

TEST_CASE("HTTP transport closes each connection after one response", "[mcp][http]")
{
  Fixture f;
  mcp::HttpTransport transport(f.server, f.options);
  transport.start();

  // An HTTP/1.1 client asks for keep-alive by default.
  net::io_context ioc;
  tcp::socket idle(ioc);
  idle.connect(tcp::endpoint(net::ip::make_address("127.0.0.1"), transport.port()));
  http::request<http::string_body> req{http::verb::post, "/mcp", 11};
  req.set(http::field::host, "127.0.0.1");
  req.set(http::field::content_type, "application/json");
  req.set(http::field::authorization, "Bearer secret");
  req.keep_alive(true);
  req.body() = kInitialize;
  req.prepare_payload();
  http::write(idle, req);
  beast::flat_buffer buffer;
  http::response<http::string_body> res;
  http::read(idle, buffer, res);
  REQUIRE(res.result_int() == 200);
  REQUIRE_FALSE(res.keep_alive());

  // The server has closed its end, so the client's connection sees EOF...
  beast::error_code ec;
  http::response<http::string_body> none;
  http::read(idle, buffer, none, ec);
  REQUIRE(ec == http::error::end_of_stream);

  // ...and a request on a new connection is served while the old socket stays open.
  REQUIRE(post(transport.port(), kInitialize, "secret").result_int() == 200);
  transport.stop();
}

TEST_CASE("HTTP transport authenticates against a token store", "[mcp][http][tokens]")
{
  Fixture f;
  auto store = std::make_shared<mcp::TokenStore>();
  f.options.tokens = store;
  mcp::HttpTransport transport(f.server, f.options);
  auto bearer = [](const std::string& token) {
    return std::map<std::string, std::string>{{"authorization", "Bearer " + token}};
  };

  const auto a = store->add("a");
  REQUIRE(transport.handle("POST", "/mcp", bearer(a.value), kInitialize).status == 200);
  // The store replaces options.token entirely.
  REQUIRE(transport.handle("POST", "/mcp", f.authHeaders(), kInitialize).status == 401);
  REQUIRE(transport.handle("POST", "/mcp", {{"authorization", a.value}}, kInitialize).status == 401);

  const auto b = store->add("b");
  REQUIRE(transport.handle("POST", "/mcp", bearer(b.value), kInitialize).status == 200);
  REQUIRE(transport.handle("POST", "/mcp", bearer(a.value), kInitialize).status == 200);

  store->remove(a.id);
  auto revoked = transport.handle("POST", "/mcp", bearer(a.value), kInitialize);
  REQUIRE(revoked.status == 401);
  REQUIRE(revoked.headers.at("WWW-Authenticate") == "Bearer");
  REQUIRE(transport.handle("POST", "/mcp", bearer(b.value), kInitialize).status == 200);

  // An empty store rejects everything; it never disables authentication.
  store->remove(b.id);
  REQUIRE(transport.handle("POST", "/mcp", bearer(b.value), kInitialize).status == 401);
  REQUIRE(transport.handle("POST", "/mcp", {}, kInitialize).status == 401);
}

TEST_CASE("generateToken yields distinct hex strings", "[mcp][http]")
{
  const auto a = mcp::generateToken();
  const auto b = mcp::generateToken();
  REQUIRE(a.size() == 32);
  REQUIRE(a != b);
  REQUIRE(a.find_first_not_of("0123456789abcdef") == std::string::npos);
}

namespace {

// A tool that runs until it is released.
struct Blocker {
  std::atomic<int> running{0};
  std::atomic<int> most{0};
  std::atomic<int> finished{0};
  std::atomic<bool> released{false};

  void addTo(mcp::ToolRegistry& tools)
  {
    tools.add(mcp::ToolDef{"block", "", json{{"type", "object"}}, [this](const json&) {
                             const int now = ++running;
                             if (now > most) most = now;
                             while (!released) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                             --running;
                             ++finished;
                             return mcp::ToolResult::text("done");
                           }});
  }
  void waitUntilRunning() const
  {
    while (running == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
};

const std::string kBlock = R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"block"}})";

std::future<unsigned> postLater(unsigned short port, const std::string& body)
{
  return std::async(std::launch::async,
                    [port, body] { return post(port, body, "secret").result_int(); });
}

tcp::socket connectTo(net::io_context& ioc, unsigned short port)
{
  tcp::socket socket(ioc);
  socket.connect(tcp::endpoint(net::ip::make_address("127.0.0.1"), port));
  return socket;
}

}  // namespace

TEST_CASE("HTTP transport checks requests while a call runs", "[mcp][http]")
{
  Fixture f;
  Blocker blocker;
  blocker.addTo(f.tools);
  mcp::HttpTransport transport(f.server, f.options);
  transport.start();
  post(transport.port(), kInitialize, "secret");

  auto call = postLater(transport.port(), kBlock);
  blocker.waitUntilRunning();
  REQUIRE(post(transport.port(), kInitialize, "wrong").result_int() == 401);
  REQUIRE(blocker.finished == 0);

  blocker.released = true;
  REQUIRE(call.get() == 200);
}

TEST_CASE("HTTP transport runs calls one at a time and refuses too many", "[mcp][http]")
{
  Fixture f;
  Blocker blocker;
  blocker.addTo(f.tools);
  mcp::HttpTransport transport(f.server, f.options);
  transport.start();
  post(transport.port(), kInitialize, "secret");

  // One more than may wait: whichever comes last is refused, and at once.
  std::vector<std::future<unsigned>> calls;
  for (int i = 0; i < 17; ++i) calls.push_back(postLater(transport.port(), kBlock));
  int refused = 0;
  while (refused == 0) {
    for (auto& call : calls) {
      if (call.valid() && call.wait_for(std::chrono::milliseconds(1)) == std::future_status::ready) {
        REQUIRE(call.get() == 503);
        ++refused;
      }
    }
  }
  REQUIRE(refused == 1);
  blocker.released = true;
  for (auto& call : calls) {
    if (call.valid()) REQUIRE(call.get() == 200);
  }
  REQUIRE(blocker.finished == 16);
  REQUIRE(blocker.most == 1);
  REQUIRE(post(transport.port(), kBlock, "secret").result_int() == 200);
}

TEST_CASE("HTTP transport disconnects a client that sends nothing", "[mcp][http]")
{
  Fixture f;
  f.options.ioTimeout = std::chrono::milliseconds(200);
  mcp::HttpTransport transport(f.server, f.options);
  transport.start();
  net::io_context ioc;
  tcp::socket idle = connectTo(ioc, transport.port());
  net::write(idle, net::buffer(std::string("POST /mcp HTTP/1.1\r\n")));

  REQUIRE(post(transport.port(), kInitialize, "secret").result_int() == 200);
  char byte = 0;
  beast::error_code ec;
  REQUIRE(idle.read_some(net::buffer(&byte, 1), ec) == 0);  // returns once the server hangs up
  REQUIRE(ec);
}

TEST_CASE("HTTP transport lets a call run longer than the socket timeout", "[mcp][http]")
{
  Fixture f;
  f.options.ioTimeout = std::chrono::milliseconds(100);
  Blocker blocker;
  blocker.addTo(f.tools);
  mcp::HttpTransport transport(f.server, f.options);
  transport.start();
  post(transport.port(), kInitialize, "secret");
  auto call = postLater(transport.port(), kBlock);
  blocker.waitUntilRunning();
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  blocker.released = true;
  REQUIRE(call.get() == 200);
}

TEST_CASE("HTTP transport stops with idle connections and waiting calls", "[mcp][http]")
{
  Fixture f;
  Blocker blocker;
  blocker.addTo(f.tools);
  std::atomic<bool> stopping{false};
  std::mutex mutex;
  // Like the headless queue and the viewer: gives up on waiting calls when stopping.
  mcp::HttpTransport transport(f.server, f.options, [&](const std::function<void()>& fn) {
    while (!mutex.try_lock()) {
      if (stopping) return;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!stopping) fn();
    mutex.unlock();
  });
  transport.start();
  post(transport.port(), kInitialize, "secret");
  net::io_context ioc;
  tcp::socket idle = connectTo(ioc, transport.port());
  auto running = std::async(std::launch::async, [&] {
    try {
      post(transport.port(), kBlock, "secret");
    } catch (const std::exception&) {  // the connection may be closed first
    }
  });
  blocker.waitUntilRunning();
  auto waiting = std::async(std::launch::async, [&] {
    try {
      post(transport.port(), kBlock, "secret");
    } catch (const std::exception&) {
    }
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  stopping = true;
  auto stopped = std::async(std::launch::async, [&] { transport.stop(); });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  blocker.released = true;
  REQUIRE(stopped.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
  running.get();
  waiting.get();
  REQUIRE(blocker.finished == 1);

  stopping = false;
  transport.start();  // and it can be started again
  REQUIRE(post(transport.port(), kInitialize, "secret").result_int() == 200);
}

TEST_CASE("HTTP transport cancels only the calls of the same token", "[mcp][http][cancel]")
{
  Fixture f;
  auto store = std::make_shared<mcp::TokenStore>();
  const auto a = store->add("a");
  const auto b = store->add("b");
  f.options.tokens = store;
  std::atomic<bool> running{false};
  f.tools.add(mcp::ToolDef{"wait", "", json{{"type", "object"}}, [&](const json&) {
                             running = true;
                             while (!mcp::CallContext::isCancelled()) std::this_thread::yield();
                             return mcp::ToolResult::text("cancelled");
                           }});
  mcp::HttpTransport transport(f.server, f.options);
  transport.start();
  post(transport.port(), kInitialize, a.value);
  const std::string call = R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"wait"}})";
  const std::string cancel =
    R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":5}})";
  auto response =
    std::async(std::launch::async, [&] { return post(transport.port(), call, a.value).body(); });
  while (!running) std::this_thread::yield();

  REQUIRE(post(transport.port(), cancel, "wrong").result_int() == 401);
  REQUIRE(post(transport.port(), cancel, b.value).result_int() == 202);
  REQUIRE(response.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout);
  REQUIRE(post(transport.port(), cancel, a.value).result_int() == 202);
  REQUIRE(json::parse(response.get())["result"]["content"][0]["text"] == "cancelled");
}

namespace {

// Reports rising progress until it is released.
void addReporter(mcp::ToolRegistry& tools, std::atomic<bool>& released)
{
  tools.add(mcp::ToolDef{"report", "", json{{"type", "object"}}, [&released](const json&) {
                           for (int i = 1; !released; ++i) {
                             mcp::CallContext::reportProgress(i, 1000000);
                             std::this_thread::sleep_for(std::chrono::milliseconds(1));
                           }
                           return mcp::ToolResult::text("done");
                         }});
}

const std::string kReport =
  R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"report","_meta":{"progressToken":"p"}}})";

std::vector<json> eventsOf(const std::string& body)
{
  std::vector<json> events;
  std::istringstream in(body);
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("data: ", 0) == 0) events.push_back(json::parse(line.substr(6)));
  }
  return events;
}

}  // namespace

TEST_CASE("HTTP transport streams progress and then the result", "[mcp][http][progress]")
{
  Fixture f;
  std::atomic<bool> released{false};
  addReporter(f.tools, released);
  mcp::HttpTransport transport(f.server, f.options);
  transport.start();
  post(transport.port(), kInitialize, "secret");
  auto streamed =
    std::async(std::launch::async, [&] { return post(transport.port(), kReport, "secret"); });
  std::this_thread::sleep_for(std::chrono::milliseconds(2200));
  released = true;
  const auto response = streamed.get();
  REQUIRE(response.result_int() == 200);
  REQUIRE(response[http::field::content_type] == "text/event-stream");
  const auto events = eventsOf(response.body());
  REQUIRE(events.size() == 3);
  REQUIRE(events[0]["method"] == "notifications/progress");
  REQUIRE(events[0]["params"]["progressToken"] == "p");
  REQUIRE(events[1]["params"]["progress"] > events[0]["params"]["progress"]);
  REQUIRE(events[2]["id"] == 3);
  REQUIRE(events[2]["result"]["content"][0]["text"] == "done");

  // A call that ends before there is anything to report has a plain response.
  const auto quick = post(transport.port(), kReport, "secret");
  REQUIRE(quick[http::field::content_type] == "application/json");
  REQUIRE(json::parse(quick.body())["id"] == 3);
}

TEST_CASE("HTTP transport does not stream to a client that cannot read it", "[mcp][http][progress]")
{
  Fixture f;
  std::atomic<bool> released{false};
  addReporter(f.tools, released);
  mcp::HttpTransport transport(f.server, f.options);
  transport.handle("POST", "/mcp", f.authHeaders(), kInitialize);
  int events = 0;
  auto headers = f.authHeaders();
  headers["accept"] = "application/json";
  auto call = std::async(std::launch::async, [&] {
    return transport.handle("POST", "/mcp", headers, kReport, [&](const json&) { ++events; });
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  released = true;
  REQUIRE(call.get().contentType == "application/json");
  REQUIRE(events == 0);
}

TEST_CASE("A client that leaves a stream does not disturb the next call", "[mcp][http][progress]")
{
  Fixture f;
  std::atomic<bool> released{false};
  addReporter(f.tools, released);
  mcp::HttpTransport transport(f.server, f.options);
  transport.start();
  post(transport.port(), kInitialize, "secret");
  {
    net::io_context ioc;
    tcp::socket leaving = connectTo(ioc, transport.port());
    http::request<http::string_body> req{http::verb::post, "/mcp", 11};
    req.set(http::field::accept, "text/event-stream");
    req.set(http::field::authorization, "Bearer secret");
    req.body() = kReport;
    req.prepare_payload();
    http::write(leaving, req);
    char byte = 0;
    leaving.read_some(net::buffer(&byte, 1));  // the stream has begun
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(2200));  // two more events to nobody
  released = true;
  REQUIRE(post(transport.port(), kReport, "secret").result_int() == 200);
}
