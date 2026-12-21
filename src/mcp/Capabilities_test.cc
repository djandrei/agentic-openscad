#include "mcp/Capabilities.h"

#include <catch2/catch_all.hpp>
#include <set>
#include <string>

#include "mcp/library/Download.h"
#include "mcp/protocol/Registry.h"

using mcp::parseCapabilitiesOff;
using Names = std::set<std::string>;

TEST_CASE("AGENTIC_CAPABILITIES_OFF parsing", "[mcp][capabilities]")
{
  CHECK(parseCapabilitiesOff("") == Names{});
  CHECK(parseCapabilitiesOff("network") == Names{"network"});
  CHECK(parseCapabilitiesOff("code") == Names{"code"});
  CHECK(parseCapabilitiesOff(" network , code ") == Names{"code", "network"});
  // Empty and unknown names are ignored; names are case-sensitive.
  CHECK(parseCapabilitiesOff(",,network,,") == Names{"network"});
  CHECK(parseCapabilitiesOff("network,foo") == Names{"network"});
  CHECK(parseCapabilitiesOff("foo,NETWORK") == Names{});
}

TEST_CASE("applyCapabilities removes the network tools", "[mcp][capabilities]")
{
  const auto makeRegistry = [] {
    mcp::ToolRegistry tools;
    for (const char *name : {"status", "library_install", "library_registry_add", "library_catalog",
                             "docs_update", "library_remove", "library_registry_list", "docs_search"}) {
      tools.add(mcp::ToolDef{name, "", {}, [](const mcp::json&) { return mcp::ToolResult::text(""); }});
    }
    return tools;
  };

  SECTION("nothing switched off")
  {
    auto tools = makeRegistry();
    mcp::applyCapabilities(tools, {});
    CHECK(tools.size() == 8);
  }
  SECTION("code turns nothing off")
  {
    auto tools = makeRegistry();
    mcp::applyCapabilities(tools, {"code"});
    CHECK(tools.size() == 8);
  }
  SECTION("network")
  {
    auto tools = makeRegistry();
    mcp::applyCapabilities(tools, {"network"});
    CHECK(tools.size() == 4);
    for (const char *name :
         {"library_install", "library_registry_add", "library_catalog", "docs_update"}) {
      CHECK(tools.find(name) == nullptr);
    }
    for (const char *name : {"status", "library_remove", "library_registry_list", "docs_search"}) {
      CHECK(tools.find(name) != nullptr);
    }
  }
}

TEST_CASE("ToolRegistry::remove", "[mcp][capabilities]")
{
  mcp::ToolRegistry tools;
  tools.add(mcp::ToolDef{"a", "", {}, [](const mcp::json&) { return mcp::ToolResult::text(""); }});
  tools.remove("missing");
  CHECK(tools.size() == 1);
  tools.remove("a");
  CHECK(tools.size() == 0);
  CHECK(tools.listJson().empty());
}

TEST_CASE("download is refused with the network switched off", "[mcp][capabilities]")
{
  mcp::testing::setCapabilitiesOff({"network"});
  // The host does not resolve: a refusal that names the capability shows that
  // no connection was attempted.
  CHECK_THROWS_WITH(mcp::library::download("https://agentic-capabilities.invalid/x.zip"),
                    Catch::Matchers::ContainsSubstring("network capability is switched off"));
  mcp::testing::setCapabilitiesOff({});
  CHECK_THROWS_WITH(mcp::library::download("https://agentic-capabilities.invalid/x.zip"),
                    !Catch::Matchers::ContainsSubstring("network capability"));
}
