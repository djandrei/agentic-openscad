#include "mcp/tools/PrintTools.h"

#include "mcp/engine/PrintEngine.h"
#include "mcp/tools/CoreTools.h"
#include "mcp/tools/Output.h"

namespace mcp {

using nlohmann::json;

namespace {

json wallSpot()
{
  return output::object(
    json{{"thickness", output::number()}, {"position", output::list(output::number())}});
}

}  // namespace

void registerPrintTools(ToolRegistry& tools, SessionManager& sessions)
{
  tools.add(ToolDef{
    "printability_check",
    "Measure what matters for 3D printing in the last rendered geometry (call render first), built "
    "upwards along Z with its lowest point on the bed: the area touching the bed and the overhangs, "
    "surfaces that lean out from the vertical by more than overhangAngle (bridges between two "
    "supports included), and walls thinner than minWall. Walls are measured at 20000 points spread "
    "over the surface, so a small thin spot can be missed. Lengths in mm, areas in mm2.",
    json{
      {"type", "object"},
      {"properties",
       json{
         {"project", projectArgSchema()},
         {"overhangAngle",
          json{{"type", "number"},
               {"minimum", 0},
               {"maximum", 90},
               {"description",
                "Degrees a surface may lean out from the vertical (0 = wall, 90 = flat ceiling) "
                "before it is reported. Default 45."}}},
         {"minWall", json{{"type", "number"},
                          {"minimum", 0.01},
                          {"description", "Report walls thinner than this. Default 0.8."}}},
         {"timeoutSeconds",
          json{{"type", "number"}, {"minimum", 1}, {"maximum", 3600}, {"description", "Default 60."}}}}},
      {"additionalProperties", false}},
    [&sessions](const json& args) {
      print::Options options;
      options.overhangAngle = args.value("overhangAngle", options.overhangAngle);
      options.minWall = args.value("minWall", options.minWall);
      options.timeoutSeconds = args.value("timeoutSeconds", options.timeoutSeconds);
      return ToolResult::data(sessions.resolve(args).printability(options));
    },
    hints::kReads,
    output::object(json{
      {"overhangAngle", output::number()},
      {"bedContactArea", output::number()},
      {"overhangs", output::object(json{
                      {"area", output::number()},
                      {"regions", output::integer()},
                      {"largest", output::list(output::object(json{{"area", output::number()},
                                                                   {"steepestAngle", output::number()},
                                                                   {"boundingBox", output::box()}}))}})},
      {"walls", output::object(json{{"minWall", output::number()},
                                    {"areaPerSample", output::number()},
                                    {"thinnest", output::orNull(wallSpot())},
                                    {"thinArea", output::number()},
                                    {"regions", output::integer()},
                                    {"largest", output::list(output::object(
                                                  json{{"thickness", output::number()},
                                                       {"position", output::list(output::number())},
                                                       {"area", output::number()},
                                                       {"boundingBox", output::box()}}))}})}})});
}

}  // namespace mcp
