#pragma once

#include <catch2/catch_all.hpp>
#include <string>

#include "mcp/protocol/Registry.h"
#include "mcp/protocol/Schema.h"

namespace mcp::testing {

// Checks a tools/call result the way a strict client does: whatever structured
// content it has, also in an error, must match the tool's output schema.
inline void checkOutput(const ToolRegistry& tools, const std::string& name, const json& result)
{
  if (!result.contains("structuredContent")) return;
  const ToolDef *tool = tools.find(name);
  REQUIRE(tool != nullptr);
  if (tool->outputSchema.is_null()) return;
  INFO(name << " replied " << result["structuredContent"].dump());
  REQUIRE(schema::validate(tool->outputSchema, result["structuredContent"], name).value_or("") == "");
}

}  // namespace mcp::testing
