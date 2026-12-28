#include "mcp/tools/ViewTools.h"

#include <string>
#include <vector>

#include "mcp/engine/Base64.h"
#include "mcp/engine/ViewEngine.h"
#include "mcp/tools/CoreTools.h"
#include "mcp/tools/Output.h"

namespace mcp {

using nlohmann::json;

namespace {

json cameraSpecProperties()
{
  json presetNames = json::array();
  for (const auto& [name, rot] : view::presets()) presetNames.push_back(name);
  return json{
    {"preset", json{{"type", "string"},
                    {"enum", presetNames},
                    {"description", "Named orientation; fits the whole model into view."}}},
    {"vpt", json{{"type", "array"},
                 {"items", json{{"type", "number"}}},
                 {"minItems", 3},
                 {"maxItems", 3},
                 {"description", "Camera target (as $vpt)."}}},
    {"vpr", json{{"type", "array"},
                 {"items", json{{"type", "number"}}},
                 {"minItems", 3},
                 {"maxItems", 3},
                 {"description", "Rotation in degrees (as $vpr)."}}},
    {"vpd", json{{"type", "number"}, {"minimum", 0.001}, {"description", "Distance (as $vpd)."}}},
    {"fov", json{{"type", "number"},
                 {"minimum", 1},
                 {"maximum", 179},
                 {"description", "Field of view in degrees (as $vpf)."}}},
    {"projection", json{{"type", "string"}, {"enum", json::array({"perspective", "orthogonal"})}}},
    {"viewAll", json{{"type", "boolean"}, {"description", "Fit the whole model into view."}}}};
}

json viewOptionProperties()
{
  return json{
    {"edges", json{{"type", "boolean"}}},
    {"axes", json{{"type", "boolean"}}},
    {"crosshairs", json{{"type", "boolean"}}},
    {"scales", json{{"type", "boolean"}, {"description", "Scale markers on the axes."}}},
    {"colorScheme",
     json{{"type", "string"}, {"description", "One of the names reported by view_options."}}},
    {"mode", json{{"type", "string"}, {"enum", json::array({"preview", "render", "thrownTogether"})}}}};
}

json cameraOutput()
{
  return output::object(json{{"vpt", output::list(output::number())},
                             {"vpr", output::list(output::number())},
                             {"vpd", output::number()},
                             {"fov", output::number()},
                             {"projection", output::string()}});
}

}  // namespace

void registerViewTools(ToolRegistry& tools, SessionManager& sessions)
{
  tools.add(ToolDef{
    "camera_get",
    "Return the current camera: vpt (target), vpr (rotation), vpd (distance), fov, projection. A "
    "fitted camera is reported as fitted to the last previewed or rendered model.",
    json{{"type", "object"},
         {"properties", json{{"project", projectArgSchema()}}},
         {"additionalProperties", false}},
    [&sessions](const json& args) { return ToolResult::data(sessions.resolve(args).cameraGet()); },
    hints::kReads});

  json cameraSetProperties = cameraSpecProperties();
  cameraSetProperties["project"] = projectArgSchema();
  tools.add(ToolDef{
    "camera_set",
    "Change the camera. Any subset of preset, vpt, vpr, vpd, fov, projection and viewAll may be "
    "given; a preset or viewAll fits the model into view, and the view stays fitted until vpt or "
    "vpd is set. Returns the new camera; run preview or render first to get the fitted vpt and vpd.",
    json{{"type", "object"}, {"properties", cameraSetProperties}, {"additionalProperties", false}},
    [&sessions](const json& args) {
      auto& session = sessions.resolve(args);
      json spec = args;
      spec.erase("project");
      return ToolResult::data(session.cameraSet(spec));
    },
    hints::kChangesState});

  json optionProperties = viewOptionProperties();
  optionProperties["project"] = projectArgSchema();
  tools.add(ToolDef{
    "view_options",
    "Get or set view options: edges, axes, crosshairs, scales, colorScheme, and the view mode "
    "(preview = F5 look, render = F6 mesh, thrownTogether). Without arguments it only reports the "
    "current values and the available color schemes.",
    json{{"type", "object"}, {"properties", optionProperties}, {"additionalProperties", false}},
    [&sessions](const json& args) {
      auto& session = sessions.resolve(args);
      json spec = args;
      spec.erase("project");
      if (spec.empty()) return ToolResult::data(session.viewOptionsGet());
      return ToolResult::data(session.viewOptionsSet(spec));
    },
    hints::kChangesState});

  json captureProperties = viewOptionProperties();
  captureProperties.erase("mode");
  json viewItem{
    {"anyOf", json::array({json{{"type", "string"}},
                           json{{"type", "object"}, {"properties", cameraSpecProperties()}}})}};
  json properties{
    {"project", projectArgSchema()},
    {"views", json{{"type", "array"},
                   {"minItems", 1},
                   {"maxItems", 8},
                   {"items", viewItem},
                   {"description",
                    "Views to capture: \"current\", a preset name (top, bottom, left, right, "
                    "front, back, diagonal/iso), or a camera spec object (optionally with a "
                    "name). Default [\"current\"]."}}},
    {"width",
     json{{"type", "integer"}, {"minimum", 64}, {"maximum", 2048}, {"description", "Default 800."}}},
    {"height",
     json{{"type", "integer"}, {"minimum", 64}, {"maximum", 2048}, {"description", "Default 600."}}},
    {"mode", json{{"type", "string"},
                  {"enum", json::array({"preview", "render", "thrownTogether"})},
                  {"description", "What to draw; default is the current view mode."}}},
    {"keep",
     json{{"type", "boolean"}, {"description", "Keep the last captured view's camera afterwards."}}},
    {"path", json{{"type", "string"},
                  {"minLength", 1},
                  {"description",
                   "Also save the image to this .png file, relative to the project root. An existing "
                   "file is replaced. Needs exactly one view."}}},
    {"timeoutSeconds", json{{"type", "number"}, {"minimum", 1}, {"maximum", 3600}}}};
  for (const auto& [key, value] : captureProperties.items()) properties[key] = value;
  tools.add(ToolDef{
    "view_capture",
    "Capture PNG images of the model from one or more views and return them as image content. The "
    "images are always drawn offscreen from the session's last preview or render with the agent's "
    "camera, in viewer and headless mode alike (preview or render look). Use render mode after "
    "`render` to see the final mesh. Edge/axis/color overrides apply to the capture only.",
    json{{"type", "object"}, {"properties", properties}, {"additionalProperties", false}},
    [&sessions](const json& args) {
      auto& session = sessions.resolve(args);
      CaptureRequest request;
      if (args.contains("views")) {
        for (const auto& view : args["views"]) request.views.push_back(view);
      } else {
        request.views.push_back("current");
      }
      request.width = args.value("width", 800);
      request.height = args.value("height", 600);
      request.mode = args.value("mode", std::string());
      request.keep = args.value("keep", false);
      request.path = args.value("path", std::string());
      request.timeoutSeconds = args.value("timeoutSeconds", 120.0);
      request.options = json::object();
      for (const char *key : {"edges", "axes", "crosshairs", "scales", "colorScheme"}) {
        if (args.contains(key)) request.options[key] = args[key];
      }
      const auto images = session.capture(request);
      ToolResult result;
      json views = json::array();
      for (const auto& image : images) {
        result.content.push_back(textContent("view '" + image.name + "' (" +
                                             std::to_string(image.width) + "x" +
                                             std::to_string(image.height) + ")"));
        result.content.push_back(imageContent(base64Encode(image.png), "image/png"));
        json view{{"name", image.name},
                  {"width", image.width},
                  {"height", image.height},
                  {"camera", image.camera},
                  {"bytes", image.png.size()}};
        if (!image.path.empty()) view["path"] = image.path;
        views.push_back(view);
      }
      result.structuredContent = json{{"views", views}};
      return result;
    },
    hints::kReplacesFiles,
    output::object(json{{"views", output::list(output::object(json{{"name", output::string()},
                                                                   {"width", output::integer()},
                                                                   {"height", output::integer()},
                                                                   {"camera", cameraOutput()},
                                                                   {"bytes", output::integer()}},
                                                              json{{"path", output::string()}}))}})});

  tools.add(ToolDef{
    "geometry_info",
    "Statistics of the last rendered geometry (call render first): dimension, bounding box, facet "
    "and vertex counts, manifoldness, volume and surface area (3D) or area and contours (2D).",
    json{{"type", "object"},
         {"properties", json{{"project", projectArgSchema()}}},
         {"additionalProperties", false}},
    [&sessions](const json& args) { return ToolResult::data(sessions.resolve(args).geometryInfo()); },
    hints::kReads,
    output::object(
      json{
        {"dimension", output::integer()}, {"empty", output::boolean()}, {"facets", output::integer()}},
      json{{"boundingBox", output::box()},
           {"backend", output::string()},
           {"manifold", output::boolean()},
           {"vertices", output::integer()},
           {"volume", output::number()},
           {"surfaceArea", output::number()},
           {"area", output::number()},
           {"contours", output::integer()}})});

  tools.add(ToolDef{
    "export",
    "Write the last rendered geometry (call render first) to a file inside the project. Formats: "
    "stl (ascii), binstl, obj, off, wrl, 3mf, pov (3D); svg, dxf, pdf (2D); png (image of the "
    "current camera). Options use OpenSCAD's export settings, e.g. {\"export-pdf/paper-size\": \"a4\"}.",
    json{{"type", "object"},
         {"properties",
          json{{"project", projectArgSchema()},
               {"format", json{{"type", "string"},
                               {"enum", json::array({"stl", "asciistl", "binstl", "obj", "off", "wrl",
                                                     "3mf", "pov", "svg", "dxf", "pdf", "png"})}}},
               {"path",
                json{{"type", "string"}, {"description", "Target path relative to the project root."}}},
               {"options",
                json{{"type", "object"}, {"description", "Export settings as section/key: value."}}}}},
         {"required", json::array({"format", "path"})},
         {"additionalProperties", false}},
    [&sessions](const json& args) {
      auto& session = sessions.resolve(args);
      return ToolResult::data(session.exportGeometry(args["format"].get<std::string>(),
                                                     args["path"].get<std::string>(),
                                                     args.value("options", json::object())));
    },
    hints::kReplacesFiles,
    output::object(
      json{{"format", output::string()}, {"path", output::string()}, {"bytes", output::integer()}})});
}

}  // namespace mcp
