#pragma once

#include "json/json.hpp"

// Building blocks for the output schemas of the tools. Clients check replies
// against these, error replies with data included: a field is only required
// when every reply has it, and fields that are not listed are allowed.
namespace mcp::output {

using nlohmann::json;

inline json type(const char *name)
{
  return json{{"type", name}};
}

inline json string()
{
  return type("string");
}

inline json integer()
{
  return type("integer");
}

inline json number()
{
  return type("number");
}

inline json boolean()
{
  return type("boolean");
}

inline json anyObject()
{
  return type("object");
}

inline json orNull(json schema)
{
  schema["type"] = json::array({schema["type"], "null"});
  return schema;
}

inline json list(const json& items)
{
  return json{{"type", "array"}, {"items", items}};
}

// Both arguments map field names to schemas.
inline json object(const json& required, const json& optional = json::object())
{
  json schema{{"type", "object"}, {"properties", required}};
  for (const auto& [name, field] : required.items()) schema["required"].push_back(name);
  schema["properties"].update(optional);
  return schema;
}

inline json box()
{
  return object(json{{"min", list(number())}, {"max", list(number())}});
}

}  // namespace mcp::output
