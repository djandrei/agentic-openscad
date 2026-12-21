#include "mcp/Capabilities.h"

#include <cstdlib>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace mcp {

namespace {

const char *const kNetwork = "network";
const char *const kCode = "code";

// Every tool that downloads, changes registries or updates docs. A new
// downloading tool is added here.
const std::vector<std::string> kNetworkTools = {"library_install", "library_registry_add",
                                                "library_catalog", "docs_update"};

std::string trim(const std::string& s)
{
  const auto begin = s.find_first_not_of(" \t\r\n");
  if (begin == std::string::npos) return "";
  const auto end = s.find_last_not_of(" \t\r\n");
  return s.substr(begin, end - begin + 1);
}

std::optional<std::set<std::string>>& testOverride()
{
  static std::optional<std::set<std::string>> value;
  return value;
}

}  // namespace

std::set<std::string> parseCapabilitiesOff(const std::string& value)
{
  std::set<std::string> off;
  std::stringstream stream(value);
  std::string item;
  while (std::getline(stream, item, ',')) {
    const std::string name = trim(item);
    if (name == kNetwork || name == kCode) off.insert(name);
  }
  return off;
}

const std::set<std::string>& capabilitiesOff()
{
  if (testOverride()) return *testOverride();
  static const std::set<std::string> fromEnvironment = [] {
    const char *value = std::getenv("AGENTIC_CAPABILITIES_OFF");
    return value ? parseCapabilitiesOff(value) : std::set<std::string>{};
  }();
  return fromEnvironment;
}

bool networkOff()
{
  return capabilitiesOff().count(kNetwork) > 0;
}

void applyCapabilities(ToolRegistry& tools, const std::set<std::string>& off)
{
  if (off.count(kNetwork)) {
    for (const auto& name : kNetworkTools) tools.remove(name);
  }
  // kCode: nothing to remove (see Capabilities.h).
}

namespace testing {
void setCapabilitiesOff(const std::set<std::string>& off)
{
  testOverride() = off;
}
}  // namespace testing

}  // namespace mcp
