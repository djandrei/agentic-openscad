#pragma once

#include <set>
#include <string>

#include "mcp/protocol/Registry.h"

// Capability switches (jigwork tool-hosting contract H-11). The platform turns
// capabilities off with the environment variable AGENTIC_CAPABILITIES_OFF, a
// comma-separated list of names. Known names:
//   network  every tool that downloads, changes registries or updates docs;
//   code     paths that run code other than OpenSCAD's language. OpenSCAD's
//            MCP server has none, so the name is accepted and turns nothing off.
// The set is read once and fixed for the process: no project setting, tool
// argument or preference can change it.
namespace mcp {

// The known names in `value`, split on commas and trimmed. Empty and unknown
// names are ignored.
std::set<std::string> parseCapabilitiesOff(const std::string& value);

// The switched-off capabilities of this process, parsed from
// AGENTIC_CAPABILITIES_OFF on the first call.
const std::set<std::string>& capabilitiesOff();

bool networkOff();

// Removes the tools of every switched-off capability from `tools`. Call it
// after all tools are registered: a removed tool is missing from tools/list
// and a call to it fails as an unknown tool.
void applyCapabilities(ToolRegistry& tools, const std::set<std::string>& off);

namespace testing {
// Replaces the process's set, for tests of code that reads capabilitiesOff().
void setCapabilitiesOff(const std::set<std::string>& off);
}  // namespace testing

}  // namespace mcp
