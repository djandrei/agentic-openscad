#pragma once

#include "mcp/protocol/Registry.h"
#include "mcp/session/SessionManager.h"

namespace mcp {

// printability_check
void registerPrintTools(ToolRegistry& tools, SessionManager& sessions);

}  // namespace mcp
