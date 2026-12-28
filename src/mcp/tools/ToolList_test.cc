#include <catch2/catch_all.hpp>
#include <memory>
#include <set>
#include <string>

#include "mcp/protocol/Registry.h"
#include "mcp/session/EngineSession.h"
#include "mcp/session/SessionManager.h"
#include "mcp/tools/CompileTools.h"
#include "mcp/tools/CoreTools.h"
#include "mcp/tools/DocsTools.h"
#include "mcp/tools/FileTools.h"
#include "mcp/tools/LibraryTools.h"
#include "mcp/tools/ParamTools.h"
#include "mcp/tools/PrintTools.h"
#include "mcp/tools/ViewTools.h"

using nlohmann::json;

namespace {

// Every tool of the server, as headless and viewer mode register them.
struct AllTools {
  mcp::ToolRegistry tools;
  mcp::SessionManager sessions{"headless", [](std::shared_ptr<mcp::Project> project) {
                                 return std::make_unique<mcp::EngineSession>(std::move(project));
                               }};
  AllTools()
  {
    mcp::registerCoreTools(tools, sessions);
    mcp::registerFileTools(tools, sessions);
    mcp::registerCompileTools(tools, sessions);
    mcp::registerViewTools(tools, sessions);
    mcp::registerPrintTools(tools, sessions);
    mcp::registerParamTools(tools, sessions);
    mcp::registerLibraryTools(tools, sessions);
    mcp::registerDocsTools(tools, sessions);
  }
};

std::set<std::string> withHint(const json& list, const char *hint)
{
  std::set<std::string> names;
  for (const auto& tool : list) {
    if (tool["annotations"][hint].get<bool>()) names.insert(tool["name"].get<std::string>());
  }
  return names;
}

}  // namespace

TEST_CASE("Every tool states all four hints", "[mcp][tools]")
{
  const AllTools all;
  const json list = all.tools.listJson();
  REQUIRE(list.size() > 0);
  for (const auto& tool : list) {
    INFO(tool["name"]);
    REQUIRE(tool.contains("annotations"));
    for (const char *hint : {"readOnlyHint", "destructiveHint", "idempotentHint", "openWorldHint"}) {
      REQUIRE(tool["annotations"][hint].is_boolean());
    }
    const bool contradictory = tool["annotations"]["readOnlyHint"].get<bool>() &&
                               tool["annotations"]["destructiveHint"].get<bool>();
    REQUIRE_FALSE(contradictory);
  }
}

// Only the most used tools: clients load the whole list, and schemas for all of
// them would make it half again as large.
TEST_CASE("The most used tools describe their replies", "[mcp][tools]")
{
  const AllTools all;
  std::set<std::string> described;
  for (const auto& tool : all.tools.listJson()) {
    if (!tool.contains("outputSchema")) continue;
    INFO(tool["name"]);
    described.insert(tool["name"].get<std::string>());
    REQUIRE(tool["outputSchema"]["type"] == "object");  // MCP allows nothing else
    REQUIRE_FALSE(tool["outputSchema"].contains("additionalProperties"));
  }
  REQUIRE(described == std::set<std::string>{"project_open", "project_info", "file_list", "file_read",
                                             "file_write", "check", "preview", "render", "view_capture",
                                             "geometry_info", "printability_check", "export",
                                             "params_get", "params_set"});
}

// Clients approve calls by these, so a tool moves between the sets only on purpose.
TEST_CASE("The hints name the tools that write, destroy and use the network", "[mcp][tools]")
{
  const AllTools all;
  const json list = all.tools.listJson();
  REQUIRE(withHint(list, "readOnlyHint") == std::set<std::string>{"version",
                                                                  "status",
                                                                  "project_list",
                                                                  "project_info",
                                                                  "file_list",
                                                                  "file_read",
                                                                  "check",
                                                                  "preview",
                                                                  "render",
                                                                  "ast_dump",
                                                                  "csg_tree_dump",
                                                                  "log_get",
                                                                  "csg_products_dump",
                                                                  "camera_get",
                                                                  "geometry_info",
                                                                  "params_get",
                                                                  "library_catalog",
                                                                  "params_presets_list",
                                                                  "docs_search",
                                                                  "docs_page",
                                                                  "library_installed",
                                                                  "library_files",
                                                                  "library_registry_list",
                                                                  "docs_builtin",
                                                                  "docs_status",
                                                                  "printability_check"});
  REQUIRE(withHint(list, "destructiveHint") ==
          std::set<std::string>{"file_write", "file_rename", "file_delete", "export", "view_capture",
                                "params_preset_save", "library_install", "library_remove"});
  REQUIRE(withHint(list, "openWorldHint") == std::set<std::string>{"library_catalog", "library_install",
                                                                   "library_registry_add",
                                                                   "docs_update"});
}
