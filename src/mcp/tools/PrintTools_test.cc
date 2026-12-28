#include "mcp/tools/PrintTools.h"

#include <catch2/catch_all.hpp>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>

#include "core/Builtins.h"
#include "core/parsersettings.h"
#include "mcp/protocol/Registry.h"
#include "mcp/protocol/Server.h"
#include "mcp/session/EngineSession.h"
#include "mcp/session/MessageLog.h"
#include "mcp/session/SessionManager.h"
#include "mcp/testing/TempDir.h"
#include "mcp/tools/CompileTools.h"
#include "mcp/tools/CoreTools.h"
#include "mcp/tools/FileTools.h"
#include "platform/PlatformUtils.h"

#ifdef ENABLE_MANIFOLD

using Catch::Approx;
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
    mcp::registerPrintTools(tools, sessions);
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
    if (response->contains("error")) return *response;  // JSON-RPC error (schema rejection)
    return (*response)["result"];
  }

  json ok(const std::string& name, json args = json::object())
  {
    json result = call(name, args);
    INFO(result.dump());
    REQUIRE(result["isError"] == false);
    return result["structuredContent"];
  }

  void render(const std::string& script)
  {
    ok("file_write", json{{"path", "main.scad"}, {"content", script}});
    REQUIRE(ok("render")["ok"] == true);
  }

  json check(const std::string& script, json args = json::object())
  {
    render(script);
    return ok("printability_check", args);
  }

  std::string refusal()
  {
    const json result = call("printability_check");
    REQUIRE(result["isError"] == true);
    return result["content"][0]["text"];
  }
};

const double kPi = std::acos(-1.0);

}  // namespace

TEST_CASE("printability_check finds nothing on a cube", "[mcp][print]")
{
  Fixture f;
  const json cube = f.check("cube(20);\n");
  REQUIRE(cube["bedContactArea"].get<double>() == Approx(400));
  REQUIRE(cube["overhangs"]["area"] == 0);
  REQUIRE(cube["overhangs"]["regions"] == 0);
  REQUIRE(cube["overhangs"]["largest"].empty());
  REQUIRE(cube["overhangAngle"] == 45);
}

TEST_CASE("printability_check measures flat overhangs and tells them apart", "[mcp][print]")
{
  Fixture f;
  // A bar 30 x 10 on a stem 10 x 10, off centre: 5 mm out on one side, 15 on the other.
  const json tee = f.check(
    "translate([5, 0, -3]) cube(10);\n"
    "translate([0, 0, 7]) cube([30, 10, 5]);\n");
  REQUIRE(tee["bedContactArea"].get<double>() == Approx(100));
  REQUIRE(tee["overhangs"]["area"].get<double>() == Approx(200));
  REQUIRE(tee["overhangs"]["regions"] == 2);
  const json& first = tee["overhangs"]["largest"][0];
  REQUIRE(first["area"].get<double>() == Approx(150));
  REQUIRE(first["steepestAngle"].get<double>() == Approx(90));
  REQUIRE(first["boundingBox"]["min"] == json::array({15, 0, 7}));
  REQUIRE(first["boundingBox"]["max"] == json::array({30, 10, 7}));
  REQUIRE(tee["overhangs"]["largest"][1]["area"].get<double>() == Approx(50));

  const json table = f.check(
    "translate([0, 0, 10]) cube([40, 40, 2]);\n"
    "for (x = [2, 33], y = [2, 33]) translate([x, y, 0]) cube([5, 5, 10]);\n");
  REQUIRE(table["bedContactArea"].get<double>() == Approx(100));
  REQUIRE(table["overhangs"]["area"].get<double>() == Approx(1500));
  REQUIRE(table["overhangs"]["regions"] == 1);
}

TEST_CASE("printability_check applies the angle limit to slopes", "[mcp][print]")
{
  Fixture f;
  const auto cone = [](double angle) {
    return "cylinder(h = 10, r1 = 5, r2 = 5 + 10 * tan(" + std::to_string(angle) + "), $fn = 200);\n";
  };
  REQUIRE(f.check(cone(44))["overhangs"]["regions"] == 0);
  const json steep = f.check(cone(46));
  REQUIRE(steep["overhangs"]["regions"] == 1);
  REQUIRE(steep["overhangs"]["largest"][0]["steepestAngle"].get<double>() == Approx(46).margin(0.05));
  REQUIRE(f.ok("printability_check", json{{"overhangAngle", 50}})["overhangs"]["regions"] == 0);

  // The part of a sphere below 45 degrees south. Facets count whole, and with
  // $fn = 600 the ring at 45 degrees is 2.5 % of that area.
  const json sphere = f.check("sphere(10, $fn = 600);\n");
  REQUIRE(sphere["overhangs"]["area"].get<double>() ==
          Approx(2 * kPi * 100 * (1 - std::sqrt(0.5))).epsilon(0.02));
}

TEST_CASE("printability_check refuses what it cannot measure", "[mcp][print]")
{
  Fixture f;
  REQUIRE(f.refusal().find("render first") != std::string::npos);
  f.render("square(10);\n");
  REQUIRE(f.refusal().find("3D") != std::string::npos);

  // A cube without its lid.
  f.ok("file_write", json{{"path", "open.off"},
                          {"content",
                           "OFF\n8 5 0\n0 0 0\n1 0 0\n1 1 0\n0 1 0\n0 0 1\n1 0 1\n1 1 1\n0 1 1\n"
                           "4 3 2 1 0\n4 0 1 5 4\n4 1 2 6 5\n4 2 3 7 6\n4 3 0 4 7\n"}});
  f.render("import(\"open.off\");\n");
  REQUIRE(f.refusal().find("not closed") != std::string::npos);
  REQUIRE(f.call("printability_check", json{{"overhangAngle", 91}}).contains("error"));
}

#endif
