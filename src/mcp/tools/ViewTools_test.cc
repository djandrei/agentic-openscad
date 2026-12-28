#include "mcp/tools/ViewTools.h"

#include <array>
#include <atomic>
#include <catch2/catch_all.hpp>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>

#include "core/Builtins.h"
#include "core/parsersettings.h"
#include "mcp/engine/Base64.h"
#include "mcp/session/EngineSession.h"
#include "mcp/protocol/Registry.h"
#include "mcp/protocol/Server.h"
#include "mcp/session/MessageLog.h"
#include "mcp/session/SessionManager.h"
#include "mcp/testing/OutputCheck.h"
#include "mcp/testing/TempDir.h"
#include "mcp/tools/CompileTools.h"
#include "mcp/tools/CoreTools.h"
#include "mcp/tools/FileTools.h"
#include "platform/PlatformUtils.h"

using nlohmann::json;

namespace {

struct Fixture {
  mcp::testing::TempDir tmp;
  mcp::ToolRegistry tools;
  mcp::ResourceRegistry resources;
  mcp::PromptRegistry prompts;
  mcp::SessionManager sessions{"headless", [](std::shared_ptr<mcp::Project> project) {
                                 return std::make_unique<mcp::EngineSession>(std::move(project));
                               }};
  mcp::Server server{mcp::ServerInfo{"t", "1", ""}, tools, resources, prompts};

  Fixture()
  {
    static bool initialized = false;
    if (!initialized) {
      std::error_code ec;
      auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
      PlatformUtils::registerApplicationPath(
        (ec ? std::filesystem::current_path() : exe.parent_path()).string());
      parser_init();
      Builtins::initialize();
      initialized = true;
    }
    mcp::MessageLog::instance().attach();
    mcp::registerCoreTools(tools, sessions);
    mcp::registerFileTools(tools, sessions);
    mcp::registerCompileTools(tools, sessions);
    mcp::registerViewTools(tools, sessions);
    server.handleMessage(json{{"jsonrpc", "2.0"},
                              {"id", 0},
                              {"method", "initialize"},
                              {"params", json{{"protocolVersion", "2025-06-18"}}}});
    sessions.open(tmp.path);
  }

  json call(const std::string& name, json args = json::object())
  {
    auto response = server.handleMessage(json{{"jsonrpc", "2.0"},
                                              {"id", 1},
                                              {"method", "tools/call"},
                                              {"params", json{{"name", name}, {"arguments", args}}}});
    REQUIRE(response.has_value());
    if (response->contains("error")) return *response;  // JSON-RPC error (schema rejection)
    mcp::testing::checkOutput(tools, name, (*response)["result"]);
    return (*response)["result"];
  }

  json ok(const std::string& name, json args = json::object())
  {
    json result = call(name, args);
    INFO(result.dump());
    REQUIRE(result["isError"] == false);
    return result["structuredContent"];
  }

  void renderCube(double size = 20)
  {
    call("file_write",
         json{{"path", "main.scad"}, {"content", "cube(" + std::to_string(size) + ");\n"}});
    json rendered = ok("render");
    REQUIRE(rendered["ok"] == true);
  }
};

}  // namespace

TEST_CASE("camera tools report and change the virtual camera", "[mcp][view]")
{
  Fixture f;
  json camera = f.ok("camera_get");
  REQUIRE(camera["projection"] == "perspective");
  REQUIRE(camera["vpr"].size() == 3);

  json moved = f.ok("camera_set", json{{"vpt", {1, 2, 3}}, {"vpd", 250}, {"projection", "orthogonal"}});
  REQUIRE(moved["vpt"] == json::array({1, 2, 3}));
  REQUIRE(moved["vpd"] == 250);
  REQUIRE(moved["projection"] == "orthogonal");
  REQUIRE(f.ok("camera_get")["vpd"] == 250);

  json top = f.ok("camera_set", json{{"preset", "top"}});
  REQUIRE(top["vpr"] == json::array({0, 0, 0}));  // GUI's "top" rotation expressed as $vpr
  json bad = f.call("camera_set", json{{"preset", "sideways"}});
  REQUIRE(bad.contains("error"));  // rejected by the schema enum
  json badVpt = f.call("camera_set", json{{"vpt", {1, 2}}});
  REQUIRE(badVpt.contains("error"));
}

namespace {

// The distance Camera::viewAll picks for a centred box with this diagonal at
// the default field of view (22.5 degrees).
double fittedDistance(double x, double y, double z)
{
  const double pi = std::acos(-1.0);
  return std::sqrt(x * x + y * y + z * z) / 2 / std::sin(22.5 / 2 * pi / 180);
}

void requireCamera(const json& camera, const std::array<double, 3>& vpt, double vpd)
{
  INFO(camera.dump());
  for (int i = 0; i < 3; ++i) {
    REQUIRE(camera["vpt"][i].get<double>() == Catch::Approx(vpt[i]).margin(1e-9));
  }
  REQUIRE(camera["vpd"].get<double>() == Catch::Approx(vpd));
}

const char *const kOffCentreBox = "translate([0, -5, 0]) cube([10, 10, 8]);\n";

}  // namespace

TEST_CASE("camera tools report the camera fitted to the model", "[mcp][view]")
{
  Fixture f;
  const double boxDistance = fittedDistance(10, 10, 8);

  // Nothing compiled yet: there is no model to fit.
  requireCamera(f.ok("camera_set", json{{"preset", "iso"}}), {0, 0, 0}, 140);

  f.call("file_write", json{{"path", "main.scad"}, {"content", kOffCentreBox}});
  f.ok("render");
  requireCamera(f.ok("camera_get"), {5, 0, 4}, boxDistance);
  const json iso = f.ok("camera_set", json{{"preset", "iso"}});
  requireCamera(iso, {5, 0, 4}, boxDistance);
  json captured = f.call("view_capture", json{{"mode", "render"}, {"width", 160}, {"height", 120}});
  if (captured["isError"] == false) {
    REQUIRE(captured["structuredContent"]["views"][0]["camera"] == iso);
  }

  // A preview keeps the geometry of the previous render; the camera must
  // follow the previewed model, not that geometry.
  f.call("file_write", json{{"path", "main.scad"}, {"content", "cube([40, 20, 20]);\n"}});
  f.ok("preview");
  requireCamera(f.ok("camera_get"), {20, 10, 10}, fittedDistance(40, 20, 20));
  captured = f.call("view_capture", json{{"mode", "preview"}, {"width", 160}, {"height", 120}});
  if (captured["isError"] == false) {
    REQUIRE(captured["structuredContent"]["views"][0]["camera"] == f.ok("camera_get"));
  }
}

TEST_CASE("the fitted camera follows the view mode after a preview", "[mcp][view]")
{
  Fixture f;
  f.call("file_write",
         json{{"path", "main.scad"},
              {"content", "difference() { cube(10); translate([5, 0, 0]) cube([25, 10, 10]); }\n"}});
  f.ok("preview");
  requireCamera(f.ok("camera_get"), {5, 5, 5}, fittedDistance(10, 10, 10));
  // Thrown together also draws the subtracted box.
  f.ok("view_options", json{{"mode", "thrownTogether"}});
  requireCamera(f.ok("camera_get"), {15, 5, 5}, fittedDistance(30, 10, 10));
  f.ok("view_options", json{{"mode", "preview"}});
  requireCamera(f.ok("camera_get"), {5, 5, 5}, fittedDistance(10, 10, 10));
}

TEST_CASE("changing part of a fitted camera keeps the rest of the fit", "[mcp][view]")
{
  Fixture f;
  f.call("file_write", json{{"path", "main.scad"}, {"content", kOffCentreBox}});
  f.ok("render");
  const double boxDistance = fittedDistance(10, 10, 8);

  f.ok("camera_set", json{{"preset", "iso"}});
  json turned = f.ok("camera_set", json{{"vpr", {60, 0, 30}}});
  REQUIRE(turned["vpr"] == json::array({60, 0, 30}));
  requireCamera(turned, {5, 0, 4}, boxDistance);
  json captured = f.call("view_capture", json{{"mode", "render"}, {"width", 160}, {"height", 120}});
  if (captured["isError"] == false) {
    REQUIRE(captured["structuredContent"]["views"][0]["camera"] == turned);
  }
  // The same holds for a one-off view of a capture.
  const json moved{{"vpt", {1, 2, 3}}};
  captured = f.call("view_capture", json{{"mode", "render"},
                                         {"width", 160},
                                         {"height", 120},
                                         {"views", json::array({json{{"vpr", {10, 0, 0}}}, moved})}});
  if (captured["isError"] == false) {
    requireCamera(captured["structuredContent"]["views"][0]["camera"], {5, 0, 4}, boxDistance);
    requireCamera(captured["structuredContent"]["views"][1]["camera"], {1, 2, 3}, boxDistance);
  }

  // Moving the target ends the fit but starts from the fitted distance.
  requireCamera(f.ok("camera_set", moved), {1, 2, 3}, boxDistance);
  // An explicit camera is left alone, also by a later rotation.
  f.ok("camera_set", json{{"vpt", {7, 8, 9}}, {"vpd", 250}});
  requireCamera(f.ok("camera_set", json{{"vpr", {0, 0, 0}}}), {7, 8, 9}, 250);
}

TEST_CASE("view_options reports and validates options", "[mcp][view]")
{
  Fixture f;
  json options = f.ok("view_options");
  REQUIRE(options["edges"] == false);
  REQUIRE(options["mode"] == "preview");
  REQUIRE(options["colorSchemes"].is_array());
  REQUIRE_FALSE(options["colorSchemes"].empty());

  json changed = f.ok("view_options", json{{"edges", true}, {"axes", true}, {"mode", "render"}});
  REQUIRE(changed["edges"] == true);
  REQUIRE(changed["axes"] == true);
  REQUIRE(changed["mode"] == "render");
  json unknownScheme = f.call("view_options", json{{"colorScheme", "NoSuchScheme"}});
  REQUIRE(unknownScheme["isError"] == true);
  const std::string scheme = options["colorSchemes"][0];
  REQUIRE(f.ok("view_options", json{{"colorScheme", scheme}})["colorScheme"] == scheme);
}

TEST_CASE("geometry_info reports volume, area and bounding box", "[mcp][view]")
{
  Fixture f;
  json none = f.call("geometry_info");
  REQUIRE(none["isError"] == true);

  f.renderCube(20);
  json info = f.ok("geometry_info");
  REQUIRE(info["dimension"] == 3);
  REQUIRE(info["empty"] == false);
  REQUIRE(info["volume"].get<double>() == Catch::Approx(8000.0));
  REQUIRE(info["surfaceArea"].get<double>() == Catch::Approx(2400.0));
  REQUIRE(info["boundingBox"]["max"] == json::array({20, 20, 20}));
  REQUIRE(info["facets"].get<int>() >= 6);
  REQUIRE(info["manifold"] == true);

  f.call("file_write", json{{"path", "main.scad"}, {"content", "square(10);\n"}});
  f.ok("render");
  json flat = f.ok("geometry_info");
  REQUIRE_FALSE(flat.contains("manifold"));
  REQUIRE(flat["dimension"] == 2);
  REQUIRE(flat["area"].get<double>() == Catch::Approx(100.0));
  REQUIRE(flat["contours"] == 1);
}

TEST_CASE("export writes geometry files inside the project", "[mcp][view]")
{
  Fixture f;
  f.renderCube(10);
  json stl = f.ok("export", json{{"format", "binstl"}, {"path", "out/cube.stl"}});
  REQUIRE(stl["path"] == "out/cube.stl");
  REQUIRE(stl["bytes"].get<int>() > 84);
  REQUIRE(std::filesystem::exists(f.tmp.path / "out" / "cube.stl"));

  json ascii = f.ok("export", json{{"format", "stl"}, {"path", "cube-ascii.stl"}});
  REQUIRE(ascii["format"] == "asciistl");
  json off = f.ok("export", json{{"format", "off"}, {"path", "cube.off"}});
  REQUIRE(off["bytes"].get<int>() > 0);

  json outside = f.call("export", json{{"format", "stl"}, {"path", "../escape.stl"}});
  REQUIRE(outside["isError"] == true);
  json wrongDim = f.call("export", json{{"format", "svg"}, {"path", "cube.svg"}});
  REQUIRE(wrongDim["isError"] == true);
  json badFormat = f.call("export", json{{"format", "xyz"}, {"path", "cube.xyz"}});
  REQUIRE(badFormat.contains("error"));  // schema enum
}

TEST_CASE("export replaces the target in one step and keeps it on failure", "[mcp][view]")
{
  namespace fs = std::filesystem;
  Fixture f;
  f.renderCube(10);
  const fs::path out = f.tmp.path / "out";
  f.ok("export", json{{"format", "binstl"}, {"path", "out/cube.stl"}});
  // A hard link keeps the old content only if the export writes a new file
  // and renames it into place; an in-place rewrite would change both.
  fs::create_hard_link(out / "cube.stl", f.tmp.path / "before.stl");
  f.renderCube(20);
  json second = f.ok("export", json{{"format", "binstl"}, {"path", "out/cube.stl"}});
  REQUIRE(second["path"] == "out/cube.stl");
  REQUIRE(fs::file_size(out / "cube.stl") == second["bytes"].get<uintmax_t>());
  REQUIRE_FALSE(fs::equivalent(out / "cube.stl", f.tmp.path / "before.stl"));

  // The rename onto a non-empty folder fails: the folder is untouched and
  // no temporary file is left behind.
  fs::create_directories(out / "taken");
  {
    std::ofstream keep(out / "taken" / "keep.txt");
    keep << "keep";
  }
  json failed = f.call("export", json{{"format", "binstl"}, {"path", "out/taken"}});
  REQUIRE(failed["isError"] == true);
  REQUIRE(fs::exists(out / "taken" / "keep.txt"));
  size_t entries = 0;
  for ([[maybe_unused]] const auto& entry : fs::directory_iterator(out)) ++entries;
  REQUIRE(entries == 2);  // cube.stl and taken/
}

TEST_CASE("geometry_info reports manifoldness of plain meshes", "[mcp][view]")
{
  Fixture f;
  // A tetrahedron as polyhedron() source; `faces` lists its triangles.
  const auto infoOf = [&f](const std::string& points, const std::string& faces) {
    f.call("file_write",
           json{{"path", "main.scad"},
                {"content", "polyhedron(points=[" + points + "], faces=[" + faces + "]);\n"}});
    f.ok("render");
    json info = f.ok("geometry_info");
    INFO(info.dump());
    REQUIRE(info["backend"] == "polyset");
    REQUIRE(info.contains("manifold"));
    return info["manifold"].get<bool>();
  };
  const std::string points = "[0,0,0],[10,0,0],[0,10,0],[0,0,10]";
  REQUIRE(infoOf(points, "[0,1,2],[0,3,1],[1,3,2],[0,2,3]"));
  REQUIRE_FALSE(infoOf(points, "[0,1,2],[0,3,1],[1,3,2]"));          // open
  REQUIRE_FALSE(infoOf(points, "[0,1,2],[0,3,1],[1,3,2],[0,3,2]"));  // one face flipped
  // The first point given twice: the faces still meet along every edge.
  REQUIRE(infoOf(points + ",[0,0,0]", "[0,1,2],[4,3,1],[1,3,2],[4,2,3]"));
}

TEST_CASE("geometry_info reports manifoldness of an imported STL", "[mcp][view]")
{
  Fixture f;
  f.renderCube(20);
  f.ok("export", json{{"format", "stl"}, {"path", "cube.stl"}});
  const std::string stl = f.ok("file_read", json{{"path", "cube.stl"}})["content"];
  const auto infoOf = [&f](const std::string& file) {
    f.call("file_write", json{{"path", "main.scad"}, {"content", "import(\"" + file + "\");\n"}});
    f.ok("render");
    return f.ok("geometry_info");
  };
  REQUIRE(infoOf("cube.stl")["manifold"] == true);

  const auto facet = stl.find("facet normal");
  const std::string end = "endfacet";
  const auto facetEnd = stl.find(end, facet) + end.size();
  REQUIRE(facetEnd > facet);
  f.call("file_write",
         json{{"path", "open.stl"}, {"content", stl.substr(0, facet) + stl.substr(facetEnd)}});
  json open = infoOf("open.stl");
  REQUIRE(open["facets"] == 11);
  REQUIRE(open["manifold"] == false);
}

TEST_CASE("view_capture returns PNG images when offscreen GL is available", "[mcp][view]")
{
  Fixture f;
  f.renderCube(10);
  json result = f.call(
    "view_capture",
    json{
      {"views", json::array({"diagonal", "top"})}, {"width", 160}, {"height", 120}, {"mode", "render"}});
  if (result["isError"] == true) {
    WARN("view_capture unavailable here: " + result["content"][0]["text"].get<std::string>());
    return;
  }
  REQUIRE(result["structuredContent"]["views"].size() == 2);
  REQUIRE(result["structuredContent"]["views"][0]["name"] == "diagonal");
  REQUIRE(result["structuredContent"]["views"][0]["width"] == 160);
  int images = 0;
  for (const auto& item : result["content"]) {
    if (item["type"] == "image") {
      ++images;
      REQUIRE(item["mimeType"] == "image/png");
      const std::string data = item["data"];
      REQUIRE(data.size() > 100);
      REQUIRE(data.substr(0, 5) == "iVBOR");  // base64 of the PNG signature
    }
  }
  REQUIRE(images == 2);

  json preview = f.call("view_capture", json{{"views", json::array({"front"})}, {"mode", "preview"}});
  REQUIRE(preview["isError"] == false);
  REQUIRE(preview["structuredContent"]["views"][0]["camera"]["vpr"] == json::array({90, 0, 0}));
}

TEST_CASE("view_capture saves its image to a project file", "[mcp][view]")
{
  Fixture f;
  f.renderCube(10);
  const json args{{"path", "shots/iso.png"}, {"views", json::array({"iso"})}, {"mode", "render"}};
  json result = f.call("view_capture", args);
  if (result["isError"] == true) {
    SKIP("view_capture unavailable here: " + result["content"][0]["text"].get<std::string>());
  }
  REQUIRE(result["structuredContent"]["views"][0]["path"] == "shots/iso.png");
  const auto saved = [&f] {
    std::ifstream in(f.tmp.path / "shots" / "iso.png", std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  // The image is still returned, and the file holds the same one.
  REQUIRE(result["content"][1]["type"] == "image");
  REQUIRE(result["content"][1]["data"] == mcp::base64Encode(saved()));
  REQUIRE(result["structuredContent"]["views"][0]["bytes"] == saved().size());

  // An existing image is replaced, and no temporary file is left.
  const std::string first = saved();
  f.renderCube(30);
  f.ok("camera_set", json{{"vpt", {0, 0, 0}}, {"vpd", 200}});
  f.ok("view_capture", json{{"path", "shots/iso.png"}, {"mode", "render"}});
  REQUIRE(saved() != first);
  size_t entries = 0;
  for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator(f.tmp.path / "shots")) {
    ++entries;
  }
  REQUIRE(entries == 1);

  json plain = f.ok("view_capture", json{{"mode", "render"}});
  REQUIRE_FALSE(plain["views"][0].contains("path"));
}

TEST_CASE("view_capture rejects a bad path before drawing", "[mcp][view]")
{
  namespace fs = std::filesystem;
  Fixture f;
  mcp::testing::TempDir outside;
  // The model does not compile, so an error about the path shows that the
  // path was checked before the model.
  const std::string source = "cube(;\n";
  f.call("file_write", json{{"path", "main.scad"}, {"content", source}});
  fs::create_symlink(outside.path, f.tmp.path / "link");
  fs::create_symlink(f.tmp.path / "main.scad", f.tmp.path / "alias.png");

  const auto errorOf = [&f](const json& args) {
    json result = f.call("view_capture", args);
    INFO(result.dump());
    REQUIRE(result["isError"] == true);
    return result["content"][0]["text"].get<std::string>();
  };
  using Catch::Matchers::ContainsSubstring;
  REQUIRE_THAT(errorOf(json{{"path", "../x.png"}}), ContainsSubstring("outside the project"));
  REQUIRE_THAT(errorOf(json{{"path", (outside.path / "x.png").string()}}),
               ContainsSubstring("outside the project"));
  REQUIRE_THAT(errorOf(json{{"path", "link/x.png"}}), ContainsSubstring("outside the project"));
  REQUIRE_THAT(errorOf(json{{"path", "main.scad"}}), ContainsSubstring(".png"));
  // A link named like an image that leads to another kind of file.
  REQUIRE_THAT(errorOf(json{{"path", "alias.png"}}), ContainsSubstring(".png"));
  REQUIRE_THAT(errorOf(json{{"path", "x.png"}, {"views", json::array({"top", "front"})}}),
               ContainsSubstring("one view"));

  REQUIRE(fs::is_empty(outside.path));
  REQUIRE_FALSE(fs::exists(f.tmp.path / "x.png"));
  REQUIRE(f.ok("file_read", json{{"path", "main.scad"}})["content"] == source);
}

#if defined(ENABLE_GLX) && !defined(__APPLE__)
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

// Opens and closes connections to the local X server as fast as it can, as
// another client on the same display might. Each connection sends the X
// connection setup request and waits for the server's answer before closing.
struct XConnectionChurn {
  std::string socketPath;
  std::atomic<bool> stop{false};
  std::atomic<int> cycles{0};
  std::thread thread;

  explicit XConnectionChurn(std::string path) : socketPath(std::move(path))
  {
    thread = std::thread([this] {
      // Byte order 'l', protocol 11.0, no authorization.
      const char setup[12] = {'l', 0, 11, 0, 0, 0, 0, 0, 0, 0, 0, 0};
      while (!stop) {
        const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) continue;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        socketPath.copy(addr.sun_path, sizeof(addr.sun_path) - 1);
        if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0 &&
            write(fd, setup, sizeof(setup)) == sizeof(setup)) {
          char reply[8];
          [[maybe_unused]] const auto n = read(fd, reply, sizeof(reply));
          ++cycles;
        }
        close(fd);
      }
    });
  }
  ~XConnectionChurn()
  {
    stop = true;
    thread.join();
  }
};

}  // namespace

TEST_CASE("view_capture keeps working while other X clients connect and disconnect", "[mcp][view][x11]")
{
  // Only a local display (":N" or ":N.S") has a socket the churn can reach.
  const char *display = std::getenv("DISPLAY");
  if (!display || display[0] != ':') SKIP("no local X display");
  std::string number = display + 1;
  number = number.substr(0, number.find('.'));
  const std::string socketPath = "/tmp/.X11-unix/X" + number;
  if (!std::filesystem::exists(socketPath)) SKIP("no X socket at " + socketPath);

  Fixture f;
  f.renderCube(10);
  const json args =
    json{{"views", json::array({"diagonal", "top"})}, {"width", 64}, {"height", 64}, {"mode", "render"}};
  json first = f.call("view_capture", args);
  if (first["isError"] == true) {
    SKIP("view_capture unavailable here: " + first["content"][0]["text"].get<std::string>());
  }

  XConnectionChurn churn(socketPath);
  int failures = 0;
  std::string lastError;
  for (int i = 0; i < 50; ++i) {
    json result = f.call("view_capture", args);
    if (result["isError"] == true) {
      ++failures;
      lastError = result["content"][0]["text"].get<std::string>();
    } else {
      INFO(result.dump().substr(0, 600));
      REQUIRE(result["structuredContent"]["views"].size() == 2);
    }
  }
  INFO("last error: " << lastError);
  INFO("X connections opened and closed meanwhile: " << churn.cycles.load());
  REQUIRE(churn.cycles > 0);
  REQUIRE(failures == 0);
}
#endif

// Drawing evaluates the model again, also when its compile timed out. Fails
// before an OpenGL context is needed.
TEST_CASE("view_capture keeps to its timeoutSeconds after a timed out preview", "[mcp][view]")
{
  Fixture f;
  f.ok("file_write", json{{"path", "main.scad"},
                          {"content", "for (i = [0:1999]) sphere(10 + i / 1000, $fn = 400);\n"}});
  REQUIRE(f.ok("preview", json{{"timeoutSeconds", 1}})["timedOut"] == true);

  const auto started = std::chrono::steady_clock::now();
  const json captured = f.call("view_capture", json{{"timeoutSeconds", 1}});
  const std::chrono::duration<double> took = std::chrono::steady_clock::now() - started;
  REQUIRE(captured["isError"] == true);
  REQUIRE(captured["content"][0]["text"].get<std::string>().find("timeoutSeconds") != std::string::npos);
  REQUIRE(took.count() < 3);
  REQUIRE(f.call("camera_get")["isError"] == false);
}
