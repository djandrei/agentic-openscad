#include "mcp/protocol/Server.h"

#include <atomic>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "mcp/protocol/CallContext.h"
#include "mcp/protocol/JsonRpc.h"
#include "mcp/protocol/Registry.h"

using nlohmann::json;
namespace jsonrpc = mcp::jsonrpc;

namespace {

struct Fixture {
  mcp::ToolRegistry tools;
  mcp::ResourceRegistry resources;
  mcp::PromptRegistry prompts;
  mcp::Server server;

  Fixture()
    : server(mcp::ServerInfo{"test-server", "1.0", "Use the echo tool."}, tools, resources, prompts)
  {
    tools.add(mcp::ToolDef{"echo", "Echo text",
                           json{{"type", "object"},
                                {"properties", json{{"text", json{{"type", "string"}}}}},
                                {"required", json::array({"text"})}},
                           [](const json& args) { return mcp::ToolResult::text(args["text"]); }});
    tools.add(mcp::ToolDef{"boom", "Always fails", json{{"type", "object"}},
                           [](const json&) -> mcp::ToolResult { throw mcp::ToolError("kaboom"); }});
    resources.add(
      mcp::ResourceDef{"test://alpha", "Alpha", "A resource", "text/plain",
                       [] { return mcp::ResourceContent{"test://alpha", "text/plain", "alpha", ""}; }});
    prompts.add(mcp::PromptDef{
      "greet", "Greeting", json::array({json{{"name", "who"}, {"required", true}}}),
      [](const json& args) {
        return json{
          {"description", "greeting"},
          {"messages",
           json::array({json{
             {"role", "user"},
             {"content", json{{"type", "text"}, {"text", "hi " + args["who"].get<std::string>()}}}}})}};
      }});
  }

  json request(const std::string& method, json params = json::object(), json id = 1)
  {
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}};
  }

  json call(const json& message)
  {
    auto response = server.handleMessage(message);
    REQUIRE(response.has_value());
    return *response;
  }

  json initialize(const std::string& version = "2025-06-18")
  {
    return call(request("initialize", json{{"protocolVersion", version},
                                           {"capabilities", json::object()},
                                           {"clientInfo", json{{"name", "test"}, {"version", "0"}}}}));
  }
};

}  // namespace

TEST_CASE("Server negotiates the protocol version", "[mcp][server]")
{
  Fixture f;
  json response = f.initialize("2025-03-26");
  REQUIRE(response["result"]["protocolVersion"] == "2025-03-26");
  REQUIRE(response["result"]["serverInfo"]["name"] == "test-server");
  REQUIRE(response["result"]["instructions"] == "Use the echo tool.");
  REQUIRE(response["result"]["capabilities"].contains("tools"));

  Fixture g;
  response = g.initialize("1999-01-01");
  REQUIRE(response["result"]["protocolVersion"] == "2025-06-18");
}

TEST_CASE("Server rejects requests before initialize except ping", "[mcp][server]")
{
  Fixture f;
  json pong = f.call(f.request("ping"));
  REQUIRE(pong["result"].is_object());
  json response = f.call(f.request("tools/list"));
  REQUIRE(response["error"]["code"] == jsonrpc::kInvalidRequest);
}

TEST_CASE("Server lists and calls tools", "[mcp][server]")
{
  Fixture f;
  f.initialize();
  json list = f.call(f.request("tools/list"));
  REQUIRE(list["result"]["tools"].size() == 2);
  REQUIRE(list["result"]["tools"][0]["name"] == "echo");
  REQUIRE(list["result"]["tools"][0]["inputSchema"]["type"] == "object");

  json ok =
    f.call(f.request("tools/call", json{{"name", "echo"}, {"arguments", json{{"text", "hello"}}}}));
  REQUIRE(ok["result"]["isError"] == false);
  REQUIRE(ok["result"]["content"][0]["type"] == "text");
  REQUIRE(ok["result"]["content"][0]["text"] == "hello");
}

TEST_CASE("Server validates tool arguments and names", "[mcp][server]")
{
  Fixture f;
  f.initialize();
  json missing = f.call(f.request("tools/call", json{{"name", "echo"}, {"arguments", json::object()}}));
  REQUIRE(missing["error"]["code"] == jsonrpc::kInvalidParams);
  REQUIRE(missing["error"]["message"].get<std::string>().find("text") != std::string::npos);

  json unknown = f.call(f.request("tools/call", json{{"name", "nope"}}));
  REQUIRE(unknown["error"]["code"] == jsonrpc::kInvalidParams);

  json noName = f.call(f.request("tools/call", json::object()));
  REQUIRE(noName["error"]["code"] == jsonrpc::kInvalidParams);
}

TEST_CASE("Server reports tool failures as tool results", "[mcp][server]")
{
  Fixture f;
  f.initialize();
  json failed = f.call(f.request("tools/call", json{{"name", "boom"}}));
  REQUIRE_FALSE(failed.contains("error"));
  REQUIRE(failed["result"]["isError"] == true);
  REQUIRE(failed["result"]["content"][0]["text"] == "kaboom");
}

TEST_CASE("Server handles unknown methods, notifications, parse errors and batches", "[mcp][server]")
{
  Fixture f;
  f.initialize();
  json unknown = f.call(f.request("does/not/exist"));
  REQUIRE(unknown["error"]["code"] == jsonrpc::kMethodNotFound);

  REQUIRE_FALSE(f.server.handleMessage(json{{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}})
                  .has_value());

  auto parseError = f.server.handleText("{oops");
  REQUIRE(parseError.has_value());
  REQUIRE((*parseError)["id"].is_null());
  REQUIRE((*parseError)["error"]["code"] == jsonrpc::kParseError);

  json wrongVersion = f.call(json{{"jsonrpc", "1.0"}, {"id", 3}, {"method", "ping"}});
  REQUIRE(wrongVersion["error"]["code"] == jsonrpc::kInvalidRequest);

  auto batch = f.server.handleText(
    R"([{"jsonrpc":"2.0","id":10,"method":"ping"},{"jsonrpc":"2.0","method":"notifications/x"}])");
  REQUIRE(batch.has_value());
  REQUIRE(batch->is_array());
  REQUIRE(batch->size() == 1);
  REQUIRE((*batch)[0]["id"] == 10);
}

TEST_CASE("Server rejects a jsonrpc field that is missing or not a string", "[mcp][server]")
{
  Fixture f;
  const std::string text =
    GENERATE(R"({"jsonrpc":2,"id":1,"method":"ping"})", R"({"jsonrpc":null,"id":1,"method":"ping"})",
             R"({"id":1,"method":"ping"})");
  CAPTURE(text);
  const auto response = f.server.handleText(text);
  REQUIRE(response.has_value());
  REQUIRE((*response)["id"] == 1);
  REQUIRE((*response)["error"]["code"] == jsonrpc::kInvalidRequest);
}

TEST_CASE("Server serves resources and prompts", "[mcp][server]")
{
  Fixture f;
  f.initialize();
  json list = f.call(f.request("resources/list"));
  REQUIRE(list["result"]["resources"][0]["uri"] == "test://alpha");

  json read = f.call(f.request("resources/read", json{{"uri", "test://alpha"}}));
  REQUIRE(read["result"]["contents"][0]["text"] == "alpha");
  REQUIRE(read["result"]["contents"][0]["mimeType"] == "text/plain");

  json notFound = f.call(f.request("resources/read", json{{"uri", "test://missing"}}));
  REQUIRE(notFound["error"]["code"] == jsonrpc::kResourceNotFound);

  json prompts = f.call(f.request("prompts/list"));
  REQUIRE(prompts["result"]["prompts"][0]["name"] == "greet");
  json prompt =
    f.call(f.request("prompts/get", json{{"name", "greet"}, {"arguments", json{{"who", "bob"}}}}));
  REQUIRE(prompt["result"]["messages"][0]["content"]["text"] == "hi bob");
  json missingArg = f.call(f.request("prompts/get", json{{"name", "greet"}}));
  REQUIRE(missingArg["error"]["code"] == jsonrpc::kInvalidParams);
}

TEST_CASE("Server forwards notifications to the sink", "[mcp][server]")
{
  Fixture f;
  json captured;
  f.server.setNotificationSink([&](const json& message) { captured = message; });
  f.server.notify("notifications/message", json{{"level", "info"}, {"data", "hello"}});
  REQUIRE(captured["method"] == "notifications/message");
  REQUIRE(captured["params"]["data"] == "hello");
  REQUIRE_FALSE(captured.contains("id"));
}

namespace {

std::string cancelText(const json& id)
{
  return json{
    {"jsonrpc", "2.0"}, {"method", "notifications/cancelled"}, {"params", json{{"requestId", id}}}}
    .dump();
}

// A tool that runs until its call is cancelled, or for `ms` milliseconds.
struct CancelFixture : Fixture {
  std::atomic<int> started{0};

  CancelFixture()
  {
    tools.add(mcp::ToolDef{"wait", "", json{{"type", "object"}}, [this](const json& args) {
                             ++started;
                             const auto end = std::chrono::steady_clock::now() +
                                              std::chrono::milliseconds(args.value("ms", 10000));
                             while (std::chrono::steady_clock::now() < end) {
                               if (mcp::CallContext::isCancelled())
                                 return mcp::ToolResult::text("cancelled");
                             }
                             return mcp::ToolResult::text("finished");
                           }});
    initialize();
  }

  std::string waitCall(const json& id, int ms = 10000)
  {
    return request("tools/call", json{{"name", "wait"}, {"arguments", json{{"ms", ms}}}}, id).dump();
  }
};

std::string resultText(const std::optional<json>& response)
{
  REQUIRE(response.has_value());
  return (*response)["result"]["content"][0]["text"];
}

}  // namespace

TEST_CASE("A running call sees its cancellation", "[mcp][server][cancel]")
{
  CancelFixture f;
  const auto received = f.server.receive("a", f.waitCall(7));
  std::thread canceller([&] {
    while (f.started == 0) std::this_thread::yield();
    // Not this call: another client's, another id, and the same id as text.
    REQUIRE_FALSE(f.server.receive("b", cancelText(7)).has_value());
    f.server.receive("a", cancelText(8));
    f.server.receive("a", cancelText("7"));
    f.server.receive("a", R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":[]})");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    f.server.receive("a", cancelText(7));
  });
  const auto before = std::chrono::steady_clock::now();
  const auto response = f.server.handle(*received, true);
  canceller.join();
  REQUIRE(std::chrono::steady_clock::now() - before >= std::chrono::milliseconds(50));
  REQUIRE(resultText(response) == "cancelled");
  REQUIRE_FALSE(mcp::CallContext::isCancelled());
}

TEST_CASE("A call cancelled while it waits is not carried out", "[mcp][server][cancel]")
{
  CancelFixture f;
  const auto received = f.server.receive("a", f.waitCall(1));
  f.server.receive("a", cancelText(1));

  // HTTP has to answer, stdio does not.
  const auto answer = f.server.handle(*received, true);
  REQUIRE(resultText(answer).find("before it started") != std::string::npos);
  REQUIRE((*answer)["result"]["isError"] == true);
  REQUIRE_FALSE(f.server.handle(*received, false).has_value());
  REQUIRE(f.started == 0);

  const auto list = f.server.receive("a", f.request("tools/list", json::object(), 2).dump());
  f.server.receive("a", cancelText(2));
  REQUIRE(f.server.handle(*list, true)->contains("error"));
}

TEST_CASE("initialize cannot be cancelled", "[mcp][server][cancel]")
{
  Fixture f;
  const auto received = f.server.receive("a", f.request("initialize").dump());
  f.server.receive("a", cancelText(1));
  REQUIRE(f.server.handle(*received, false)->contains("result"));
}

TEST_CASE("Only the cancelled request of a batch is dropped", "[mcp][server][cancel]")
{
  CancelFixture f;
  const auto received =
    f.server.receive("a", "[" + f.waitCall(1) + "," + f.request("ping", json::object(), 2).dump() + "]");
  f.server.receive("a", cancelText(1));
  const auto responses = f.server.handle(*received, false);
  REQUIRE(responses->is_array());
  REQUIRE(responses->size() == 1);
  REQUIRE((*responses)[0]["id"] == 2);
}

TEST_CASE("A cancellation that comes too late does not reach the next call", "[mcp][server][cancel]")
{
  CancelFixture f;
  for (int i = 0; i < 200; ++i) {
    INFO(i);
    f.started = 0;
    const auto first = f.server.receive("a", f.waitCall(i, 1));
    const auto second = f.server.receive("a", f.waitCall(1000 + i, 2));
    std::thread canceller([&f, i] {
      while (f.started == 0) std::this_thread::yield();
      std::this_thread::sleep_for(std::chrono::microseconds(800 + i * 2));
      f.server.receive("a", cancelText(i));
    });
    f.server.handle(*first, true);
    const auto response = f.server.handle(*second, true);
    canceller.join();
    REQUIRE(resultText(response) == "finished");
  }
}

TEST_CASE("Progress goes to requests with a token, rising and once a second", "[mcp][server][progress]")
{
  Fixture f;
  f.initialize();
  f.tools.add(
    mcp::ToolDef{"count", "", json{{"type", "object"}}, [](const json&) {
                   const auto start = std::chrono::steady_clock::now();
                   while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(2300)) {
                     const std::chrono::duration<double> t = std::chrono::steady_clock::now() - start;
                     mcp::CallContext::reportProgress(t.count(), 3);
                     mcp::CallContext::reportProgress(0.5, 3);  // never goes back
                     std::this_thread::sleep_for(std::chrono::milliseconds(1));
                   }
                   return mcp::ToolResult::text("");
                 }});
  std::vector<json> notes;
  const auto collect = [&](const json& note) { notes.push_back(note); };
  const json token = GENERATE(json("t"), json(12), json(nullptr));
  json params{{"name", "count"}};
  if (!token.is_null()) params["_meta"] = json{{"progressToken", token}};
  const auto received = f.server.receive("a", f.request("tools/call", params).dump());
  REQUIRE(received->wantsProgress() == !token.is_null());
  REQUIRE(f.server.handle(*received, true, collect)->contains("result"));
  if (token.is_null()) {
    REQUIRE(notes.empty());
    return;
  }
  REQUIRE(notes.size() == 2);
  for (const auto& note : notes) {
    REQUIRE(note["method"] == "notifications/progress");
    REQUIRE(note["params"]["progressToken"] == token);
    REQUIRE(note["params"]["total"] == 3);
  }
  REQUIRE(notes[1]["params"]["progress"] > notes[0]["params"]["progress"]);
}
