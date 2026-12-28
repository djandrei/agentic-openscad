#include "mcp/tools/CompileTools.h"

#include <catch2/catch_all.hpp>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "core/Builtins.h"
#include "core/parsersettings.h"
#include "platform/PlatformUtils.h"
#include "mcp/session/EngineSession.h"
#include "mcp/protocol/Registry.h"
#include "mcp/protocol/Server.h"
#include "mcp/session/MessageLog.h"
#include "mcp/session/SessionManager.h"
#include "mcp/testing/OutputCheck.h"
#include "mcp/testing/TempDir.h"
#include "mcp/tools/CoreTools.h"
#include "mcp/tools/FileTools.h"

using nlohmann::json;

namespace {

struct Fixture {
  mcp::testing::TempDir tmp;
  mcp::ToolRegistry tools;
  mcp::ResourceRegistry resources;
  mcp::PromptRegistry prompts;
  mcp::SessionManager sessions{"headless", [](std::shared_ptr<mcp::Project> project) {
                                 return std::make_unique<mcp::EngineSession>(std::move(project));
                               }};
  mcp::Server server{mcp::ServerInfo{"t", "1", ""}, tools, resources, prompts};

  Fixture()
  {
    static bool initialized = false;
    if (!initialized) {
      // parser_init() resolves the bundled library folder relative to the
      // application path, which the unit test binary must register itself.
      std::error_code ec;
      auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
      PlatformUtils::registerApplicationPath(
        (ec ? std::filesystem::current_path() : exe.parent_path()).string());
      parser_init();
      Builtins::initialize();
      initialized = true;
    }
    mcp::MessageLog::instance().attach();
    mcp::registerCoreTools(tools, sessions);
    mcp::registerFileTools(tools, sessions);
    mcp::registerCompileTools(tools, sessions);
    server.handleMessage(json{{"jsonrpc", "2.0"},
                              {"id", 0},
                              {"method", "initialize"},
                              {"params", json{{"protocolVersion", "2025-06-18"}}}});
    sessions.open(tmp.path);
  }

  json call(const std::string& name, json args = json::object())
  {
    auto response = server.handleMessage(json{{"jsonrpc", "2.0"},
                                              {"id", 1},
                                              {"method", "tools/call"},
                                              {"params", json{{"name", name}, {"arguments", args}}}});
    REQUIRE(response.has_value());
    REQUIRE(response->contains("result"));
    mcp::testing::checkOutput(tools, name, (*response)["result"]);
    return (*response)["result"];
  }

  json compile(const std::string& tool, const std::string& file, const std::string& content)
  {
    call("file_write", json{{"path", file}, {"content", content}});
    json result = call(tool, json{{"file", file}});
    REQUIRE(result["isError"] == false);
    return result["structuredContent"];
  }

  static bool hasMessage(const json& outcome, const std::string& severity, const std::string& fragment)
  {
    for (const auto& message : outcome["messages"]) {
      if (message["severity"] == severity &&
          message["text"].get<std::string>().find(fragment) != std::string::npos) {
        return true;
      }
    }
    return false;
  }
};

}  // namespace

TEST_CASE("check reports syntax errors with locations", "[mcp][compile]")
{
  Fixture f;
  json bad = f.compile("check", "bad.scad", "cube(10);\nsphere(;\n");
  REQUIRE(bad["ok"] == false);
  REQUIRE(bad["parsed"] == false);
  REQUIRE(bad["errors"] >= 1);
  bool located = false;
  for (const auto& message : bad["messages"]) {
    if (message["severity"] == "error" && message.value("line", 0) == 2) located = true;
  }
  REQUIRE(located);

  json good = f.compile("check", "good.scad", "cube(10);\n");
  REQUIRE(good["ok"] == true);
  REQUIRE(good["parsed"] == true);
  REQUIRE(good["errors"] == 0);
  REQUIRE(good["mode"] == "check");
}

TEST_CASE("preview reports warnings, echo and assertion failures", "[mcp][compile]")
{
  Fixture f;
  json warned = f.compile("preview", "warn.scad", "echo(\"hi\");\ncube(undefined_size);\n");
  REQUIRE(warned["parsed"] == true);
  REQUIRE(warned["warnings"] >= 1);
  INFO(warned.dump());
  REQUIRE(Fixture::hasMessage(warned, "warning", "undefined_size"));
  REQUIRE(Fixture::hasMessage(warned, "echo", "hi"));
  bool relativeFile = false;
  for (const auto& message : warned["messages"]) {
    if (message.contains("file") && message["file"] == "warn.scad") relativeFile = true;
  }
  REQUIRE(relativeFile);

  json failed = f.compile("preview", "assert.scad", "assert(1 == 2, \"math broke\");\ncube(1);\n");
  REQUIRE(failed["ok"] == false);
  REQUIRE(failed["errors"] >= 1);
  REQUIRE(Fixture::hasMessage(failed, "error", "math broke"));

  json clean = f.compile("preview", "clean.scad", "difference() { cube(10); sphere(6); }\n");
  REQUIRE(clean["ok"] == true);
  REQUIRE(clean["errors"] == 0);
  REQUIRE(clean["warnings"] == 0);
  REQUIRE(clean["millis"].get<double>() >= 0);
}

TEST_CASE("render returns a geometry summary", "[mcp][compile]")
{
  Fixture f;
  json rendered = f.compile("render", "box.scad", "translate([1, 2, 3]) cube([4, 5, 6]);\n");
  REQUIRE(rendered["ok"] == true);
  REQUIRE(rendered["mode"] == "render");
  INFO(rendered.dump());
  REQUIRE(rendered["geometry"]["dimension"] == 3);
  REQUIRE(rendered["geometry"]["empty"] == false);
  REQUIRE(rendered["geometry"]["facets"].get<int>() >= 6);
  REQUIRE(rendered["geometry"]["boundingBox"]["min"][0].get<double>() == Catch::Approx(1.0));
  REQUIRE(rendered["geometry"]["boundingBox"]["max"][2].get<double>() == Catch::Approx(9.0));
  REQUIRE(rendered["geometry"]["size"].is_null());

  json flat = f.compile("render", "flat.scad", "square(5);\n");
  REQUIRE(flat["geometry"]["dimension"] == 2);

  json nothing = f.compile("render", "empty.scad", "// nothing here\n");
  REQUIRE(nothing["geometry"]["empty"] == true);
}

TEST_CASE("dumps return AST, CSG tree and products", "[mcp][compile]")
{
  Fixture f;
  f.call("file_write",
         json{{"path", "main.scad"}, {"content", "x = 3;\ntranslate([x, 0, 0]) cube(x);\n"}});
  json ast = f.call("ast_dump")["structuredContent"];
  REQUIRE(ast["parsed"] == true);
  REQUIRE(ast["text"].get<std::string>().find("x = 3;") != std::string::npos);

  json csg = f.call("csg_tree_dump")["structuredContent"];
  INFO(csg.dump());
  REQUIRE(csg["text"].get<std::string>().find("cube(size = [3, 3, 3]") != std::string::npos);
  REQUIRE(csg["text"].get<std::string>().find("multmatrix") != std::string::npos);

  json products = f.call("csg_products_dump")["structuredContent"];
  REQUIRE_FALSE(products["text"].get<std::string>().empty());

  json missing = f.call("ast_dump", json{{"file", "nope.scad"}});
  REQUIRE(missing["isError"] == true);
}

TEST_CASE("log_get pages through messages", "[mcp][compile]")
{
  Fixture f;
  const auto before = mcp::MessageLog::instance().lastSeq();
  f.compile("preview", "echo.scad", "echo(\"one\");\necho(\"two\");\n");
  json page = f.call("log_get", json{{"since", before}, {"limit", 1}})["structuredContent"];
  REQUIRE(page["messages"].size() == 1);
  REQUIRE(page["lastSeq"].get<std::uint64_t>() > before);
  json rest = f.call("log_get", json{{"since", page["messages"][0]["seq"]}})["structuredContent"];
  REQUIRE(rest["messages"].size() >= 1);
}

// Each script needs far longer than its limit; the time measured includes the
// way out of the evaluation.
TEST_CASE("timeoutSeconds stops a running script", "[mcp][compile]")
{
  const auto [name, script] = GENERATE(table<std::string, std::string>({
    {"function calls",
     "function f(n) = n <= 0 ? 0 : 1 + f(n - 1);\n"
     "x = [for (i = [0:9999]) for (j = [0:9999]) f(4)];\ncube(1);\n"},
    {"loop without calls", "x = [for (i = [0:9999]) for (j = [0:9999]) if (i + j < 0) 1];\ncube(1);\n"},
    {"C-style loops", "x = [for (k = [0:999]) [for (i = 0; i < 900000; i = i + 1) if (i < 0) 1]];\n"},
    {"tail recursion", "function t(n) = n <= 0 ? 0 : t(n - 1);\nx = [for (i = [0:999]) t(900000)];\n"},
    {"module recursion", "module m(n) { if (n > 0) { m(n - 1); m(n - 1); } }\nm(40);\n"},
    {"module loop", "for (i = [0:9999]) for (j = [0:9999]) if (i + j < 0) cube(1);\n"},
  }));
  INFO(name);
  Fixture f;
  f.call("file_write", json{{"path", "slow.scad"}, {"content", script}});
  f.compile("render", "good.scad", "cube(2);\n");

  const auto started = std::chrono::steady_clock::now();
  const json slow =
    f.call("preview", json{{"file", "slow.scad"}, {"timeoutSeconds", 1}})["structuredContent"];
  const std::chrono::duration<double> took = std::chrono::steady_clock::now() - started;
  REQUIRE(slow["timedOut"] == true);
  REQUIRE(slow["ok"] == false);
  REQUIRE(Fixture::hasMessage(slow, "error", "timeout"));
  REQUIRE(took.count() < 3);

  // The process is fit for the next compile, and the model before is kept.
  REQUIRE(f.call("status")["structuredContent"]["projects"][0]["lastFile"] == "good.scad");
  const json next = f.compile("render", "next.scad", "function g(n) = n; cube(g(3));\n");
  REQUIRE(next["ok"] == true);
  REQUIRE(next["geometry"]["boundingBox"]["size"] == json::array({3, 3, 3}));
}

TEST_CASE("A client can cancel a compile", "[mcp][compile][cancel]")
{
  // The second one spends its time in the geometry of many nodes.
  const auto [tool, script] = GENERATE(table<std::string, std::string>({
    {"preview", "x = [for (i = [0:9999]) for (j = [0:9999]) if (i + j < 0) 1];\ncube(1);\n"},
    {"render", "for (i = [0:2999]) translate([i * 30, 0, 0]) sphere(10 + i / 1000, $fn = 300);\n"},
  }));
  INFO(tool);
  Fixture f;
  f.call("file_write", json{{"path", "slow.scad"}, {"content", script}});
  const json call{{"jsonrpc", "2.0"},
                  {"id", 9},
                  {"method", "tools/call"},
                  {"params", json{{"name", tool}, {"arguments", json{{"file", "slow.scad"}}}}}};
  const auto received = f.server.receive("", call.dump());
  std::chrono::steady_clock::time_point cancelledAt;
  std::thread canceller([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    cancelledAt = std::chrono::steady_clock::now();
    f.server.receive("",
                     R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":9}})");
  });
  const json outcome = (*f.server.handle(*received, true))["result"]["structuredContent"];
  const auto ended = std::chrono::steady_clock::now();
  canceller.join();
  REQUIRE(ended > cancelledAt);
  REQUIRE(ended - cancelledAt < std::chrono::seconds(1));
  REQUIRE(outcome["cancelled"] == true);
  REQUIRE(outcome["timedOut"] == false);
  REQUIRE(outcome["ok"] == false);
  REQUIRE(Fixture::hasMessage(outcome, "error", "cancelled by the client"));

  const json next = f.compile("render", "next.scad", "cube(3);\n");
  REQUIRE(next["ok"] == true);
  REQUIRE(next["cancelled"] == false);
}

TEST_CASE("A long render reports its progress in nodes", "[mcp][compile][progress]")
{
  Fixture f;
  f.call("file_write",
         json{{"path", "slow.scad"},
              {"content",
               "for (i = [0:2999]) translate([i * 30, 0, 0]) sphere(10 + i / 1000, $fn = 300);\n"}});
  const json call{{"jsonrpc", "2.0"},
                  {"id", 9},
                  {"method", "tools/call"},
                  {"params", json{{"name", "render"},
                                  {"arguments", json{{"file", "slow.scad"}, {"timeoutSeconds", 4}}},
                                  {"_meta", json{{"progressToken", 1}}}}}};
  const auto received = f.server.receive("", call.dump());
  std::vector<json> notes;
  f.server.handle(*received, true, [&](const json& note) { notes.push_back(note["params"]); });
  REQUIRE(notes.size() >= 2);
  double last = 0;
  for (const auto& note : notes) {
    REQUIRE(note["progress"] > last);
    REQUIRE(note["progress"] <= note["total"]);
    REQUIRE(note["total"] >= 6000);  // 3000 spheres and as many transforms
    last = note["progress"];
  }
}
