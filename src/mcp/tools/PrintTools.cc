#include "mcp/tools/PrintTools.h"

#include "mcp/engine/PrintEngine.h"
#include "mcp/tools/CoreTools.h"

namespace mcp {

using nlohmann::json;

void registerPrintTools(ToolRegistry& tools, SessionManager& sessions)
{
  tools.add(ToolDef{
    "printability_check",
    "Measure what matters for 3D printing in the last rendered geometry (call render first), built "
    "upwards along Z with its lowest point on the bed: the area touching the bed and the overhangs, "
    "surfaces that lean out from the vertical by more than overhangAngle, with their position. "
    "Bridges between two supports are reported as overhangs too. Lengths in mm, areas in mm2.",
    json{{"type", "object"},
         {"properties",
          json{{"project", projectArgSchema()},
               {"overhangAngle",
                json{{"type", "number"},
                     {"minimum", 0},
                     {"maximum", 90},
                     {"description",
                      "Degrees a surface may lean out from the vertical (0 = wall, 90 = flat ceiling) "
                      "before it is reported. Default 45."}}}}},
         {"additionalProperties", false}},
    [&sessions](const json& args) {
      print::Options options;
      options.overhangAngle = args.value("overhangAngle", options.overhangAngle);
      return ToolResult::data(sessions.resolve(args).printability(options));
    },
    hints::kReads});
}

}  // namespace mcp
