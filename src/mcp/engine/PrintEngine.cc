#include "mcp/engine/PrintEngine.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <map>
#include <memory>
#include <numeric>
#include <utility>
#include <vector>

#include "geometry/Geometry.h"
#include "geometry/GeometryUtils.h"
#include "geometry/linalg.h"
#include "mcp/engine/ViewEngine.h"
#include "mcp/protocol/CallContext.h"
#include "mcp/protocol/Registry.h"
#ifdef ENABLE_MANIFOLD
#include "geometry/manifold/ManifoldGeometry.h"
#include "geometry/manifold/manifoldutils.h"
#endif

namespace mcp::print {

using nlohmann::json;

#ifdef ENABLE_MANIFOLD

namespace {

// Surfaces this close to the lowest point (mm) lie on the bed.
constexpr double kBedTolerance = 0.01;
// Keeps a surface at exactly the limit from being reported through rounding.
constexpr double kAngleTolerance = 0.01;
constexpr size_t kMaxRegions = 20;
// Points on the surface at which the wall is measured.
constexpr size_t kWallSamples = 20000;
// A wall has two sides that face away from each other within this many
// degrees; without this, every edge would count as a thin wall.
constexpr double kOppositeAngle = 30;
// Round walls are made of flat facets, which are slightly closer together than
// the circles they stand for.
constexpr double kWallTolerance = 0.01;

struct Triangle {
  std::array<size_t, 3> corners;  // equal positions have equal numbers
  Vector3d normal;
  double area;
};

struct Mesh {
  std::vector<Vector3d> vertices;
  std::vector<Triangle> triangles;
};

Mesh toMesh(const manifold::Manifold& solid)
{
  const auto source = solid.GetMeshGL64();
  Mesh mesh;
  std::map<std::array<double, 3>, size_t> positions;
  std::vector<size_t> numbers;
  for (size_t i = 0; i < source.NumVert(); ++i) {
    const double *p = &source.vertProperties[i * source.numProp];
    const auto [it, added] =
      positions.try_emplace(std::array<double, 3>{p[0], p[1], p[2]}, mesh.vertices.size());
    if (added) mesh.vertices.emplace_back(p[0], p[1], p[2]);
    numbers.push_back(it->second);
  }
  for (size_t i = 0; i < source.NumTri(); ++i) {
    Triangle triangle;
    for (size_t k = 0; k < 3; ++k) triangle.corners[k] = numbers[source.triVerts[i * 3 + k]];
    const Vector3d& a = mesh.vertices[triangle.corners[0]];
    const Vector3d cross =
      (mesh.vertices[triangle.corners[1]] - a).cross(mesh.vertices[triangle.corners[2]] - a);
    if (cross.norm() == 0) continue;
    triangle.area = cross.norm() / 2;
    triangle.normal = cross.normalized();
    mesh.triangles.push_back(triangle);
  }
  return mesh;
}

// Groups the given triangles into regions connected through shared edges.
// Regions are in the order of their first triangle.
std::vector<std::vector<size_t>> connectedRegions(const Mesh& mesh, const std::vector<size_t>& chosen)
{
  std::vector<size_t> parent(chosen.size());
  std::iota(parent.begin(), parent.end(), 0);
  const auto find = [&parent](size_t i) {
    while (parent[i] != i) i = parent[i] = parent[parent[i]];
    return i;
  };
  std::map<std::pair<size_t, size_t>, size_t> edges;
  for (size_t i = 0; i < chosen.size(); ++i) {
    const auto& corners = mesh.triangles[chosen[i]].corners;
    for (size_t k = 0; k < 3; ++k) {
      const auto edge = std::minmax(corners[k], corners[(k + 1) % 3]);
      const auto [it, added] = edges.try_emplace({edge.first, edge.second}, i);
      if (!added) parent[std::max(find(i), find(it->second))] = std::min(find(i), find(it->second));
    }
  }
  std::map<size_t, std::vector<size_t>> groups;
  for (size_t i = 0; i < chosen.size(); ++i) groups[find(i)].push_back(chosen[i]);
  std::vector<std::vector<size_t>> regions;
  for (auto& [root, triangles] : groups) regions.push_back(std::move(triangles));
  return regions;
}

json boxJson(const BoundingBox& box)
{
  return json{{"min", {box.min().x(), box.min().y(), box.min().z()}},
              {"max", {box.max().x(), box.max().y(), box.max().z()}}};
}

double leanAngle(const Triangle& triangle)
{
  return std::asin(std::clamp(-triangle.normal.z(), -1.0, 1.0)) * 180 / M_PI;
}

json overhangs(const Mesh& mesh, double bed, double limit, double& bedContactArea)
{
  std::vector<size_t> leaning;
  for (size_t i = 0; i < mesh.triangles.size(); ++i) {
    const auto& triangle = mesh.triangles[i];
    if (triangle.normal.z() >= 0) continue;
    const bool onBed = std::all_of(triangle.corners.begin(), triangle.corners.end(), [&](size_t corner) {
      return mesh.vertices[corner].z() <= bed + kBedTolerance;
    });
    if (onBed) {
      bedContactArea += triangle.area;
    } else if (leanAngle(triangle) > limit + kAngleTolerance) {
      leaning.push_back(i);
    }
  }

  struct Region {
    double area = 0;
    double steepest = 0;
    BoundingBox box;
  };
  std::vector<Region> regions;
  double total = 0;
  for (const auto& triangles : connectedRegions(mesh, leaning)) {
    Region region;
    for (const size_t i : triangles) {
      region.area += mesh.triangles[i].area;
      region.steepest = std::max(region.steepest, leanAngle(mesh.triangles[i]));
      for (const size_t corner : mesh.triangles[i].corners) region.box.extend(mesh.vertices[corner]);
    }
    total += region.area;
    regions.push_back(region);
  }
  std::stable_sort(regions.begin(), regions.end(),
                   [](const Region& a, const Region& b) { return a.area > b.area; });
  json largest = json::array();
  for (size_t i = 0; i < std::min(regions.size(), kMaxRegions); ++i) {
    largest.push_back(json{{"area", regions[i].area},
                           {"steepestAngle", regions[i].steepest},
                           {"boundingBox", boxJson(regions[i].box)}});
  }
  return json{{"area", total}, {"regions", regions.size()}, {"largest", largest}};
}

struct WallSample {
  size_t triangle;
  Vector3d position;
  double thickness;
};

// Throws ToolError once the time is up or the client cancels the call.
void checkTime(std::chrono::steady_clock::time_point deadline)
{
  if (CallContext::isCancelled()) throw ToolError("the check was cancelled by the client");
  if (std::chrono::steady_clock::now() > deadline) {
    throw ToolError("the check ran longer than its timeoutSeconds");
  }
}

// Measures the wall below points spread evenly over the surface: from each one
// straight inwards to the other side. The points are the same on every run.
std::vector<WallSample> measureWalls(const manifold::Manifold& solid, const Mesh& mesh,
                                     double surfaceArea, double diagonal,
                                     std::chrono::steady_clock::time_point deadline)
{
  const double inset = diagonal * 1e-7;  // so that the ray does not hit where it starts
  const double opposite = std::cos(kOppositeAngle * M_PI / 180);
  const double step = surfaceArea / kWallSamples;
  std::vector<WallSample> samples;
  double covered = 0;
  size_t next = 0;
  for (size_t t = 0; t < mesh.triangles.size(); ++t) {
    const Triangle& triangle = mesh.triangles[t];
    covered += triangle.area;
    for (; next < kWallSamples && (next + 0.5) * step < covered; ++next) {
      if (next % 64 == 0) checkTime(deadline);
      // An evenly spread sequence (R2), folded into the triangle.
      double u = std::fmod(0.5 + (next + 1) * 0.7548776662466927, 1.0);
      double v = std::fmod(0.5 + (next + 1) * 0.5698402909980532, 1.0);
      if (u + v > 1) {
        u = 1 - u;
        v = 1 - v;
      }
      const Vector3d& a = mesh.vertices[triangle.corners[0]];
      const Vector3d position =
        a + u * (mesh.vertices[triangle.corners[1]] - a) + v * (mesh.vertices[triangle.corners[2]] - a);
      const Vector3d start = position - inset * triangle.normal;
      // RayCast tests every triangle in the box around the ray, which is slow for
      // a long one, so the way is searched in short pieces.
      std::vector<manifold::RayHit> hits;
      const Vector3d piece = -diagonal / 64 * triangle.normal;
      for (int i = 0; hits.empty() && i <= 64; ++i) {
        const Vector3d from = start + i * piece;
        const Vector3d to = from + piece;
        hits = solid.RayCast({from.x(), from.y(), from.z()}, {to.x(), to.y(), to.z()});
      }
      if (hits.empty()) continue;
      const auto nearest = hits.begin();  // sorted by distance
      const Vector3d otherSide(nearest->normal.x, nearest->normal.y, nearest->normal.z);
      if (-otherSide.dot(triangle.normal) < opposite) continue;
      const Vector3d hit(nearest->position.x, nearest->position.y, nearest->position.z);
      samples.push_back({t, position, (hit - position).norm()});
    }
  }
  return samples;
}

json walls(const manifold::Manifold& solid, const Mesh& mesh, double diagonal, double minWall,
           std::chrono::steady_clock::time_point deadline)
{
  const double surfaceArea =
    std::accumulate(mesh.triangles.begin(), mesh.triangles.end(), 0.0,
                    [](double sum, const Triangle& triangle) { return sum + triangle.area; });
  const auto samples = measureWalls(solid, mesh, surfaceArea, diagonal, deadline);

  const auto thinner = [](const WallSample& a, const WallSample& b) {
    return a.thickness < b.thickness;
  };
  const auto sampleJson = [](const WallSample& sample) {
    return json{{"thickness", sample.thickness},
                {"position", {sample.position.x(), sample.position.y(), sample.position.z()}}};
  };
  std::map<size_t, std::vector<const WallSample *>> thin;  // by triangle
  for (const auto& sample : samples) {
    if (sample.thickness < minWall * (1 - kWallTolerance)) thin[sample.triangle].push_back(&sample);
  }
  std::vector<size_t> thinTriangles;
  for (const auto& [triangle, found] : thin) thinTriangles.push_back(triangle);

  struct Region {
    size_t count = 0;
    const WallSample *thinnest = nullptr;
    BoundingBox box;
  };
  std::vector<Region> regions;
  size_t total = 0;
  for (const auto& triangles : connectedRegions(mesh, thinTriangles)) {
    Region region;
    for (const size_t triangle : triangles) {
      for (const WallSample *sample : thin[triangle]) {
        ++region.count;
        region.box.extend(sample->position);
        if (!region.thinnest || thinner(*sample, *region.thinnest)) region.thinnest = sample;
      }
    }
    total += region.count;
    regions.push_back(region);
  }
  std::stable_sort(regions.begin(), regions.end(),
                   [](const Region& a, const Region& b) { return a.count > b.count; });
  const double areaPerSample = surfaceArea / kWallSamples;
  json largest = json::array();
  for (size_t i = 0; i < std::min(regions.size(), kMaxRegions); ++i) {
    json entry = sampleJson(*regions[i].thinnest);
    entry["area"] = regions[i].count * areaPerSample;
    entry["boundingBox"] = boxJson(regions[i].box);
    largest.push_back(entry);
  }
  const auto thinnest = std::min_element(samples.begin(), samples.end(), thinner);
  return json{{"minWall", minWall},
              {"areaPerSample", areaPerSample},
              {"thinnest", thinnest == samples.end() ? json(nullptr) : sampleJson(*thinnest)},
              {"thinArea", total * areaPerSample},
              {"regions", regions.size()},
              {"largest", largest}};
}

}  // namespace

json check(const std::shared_ptr<const Geometry>& geometry, const Options& options)
{
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(static_cast<long long>(options.timeoutSeconds * 1000));
  if (!geometry || geometry->isEmpty()) throw ToolError("the rendered geometry is empty");
  if (geometry->getDimension() != 3) throw ToolError("printability needs a 3D model");
  if (std::dynamic_pointer_cast<const GeometryList>(geometry)) {
    throw ToolError("the model is a list of separate objects; put them in one union()");
  }
  // Converting would repair an open mesh and measure something else.
  if (!view::geometryInfo(geometry).value("manifold", false)) {
    throw ToolError("the mesh is not closed (geometry_info reports manifold: false); repair it first");
  }
  const auto solid = ManifoldUtils::createManifoldFromGeometry(geometry);
  if (!solid || !solid->isValid() || solid->isEmpty()) {
    throw ToolError("the mesh cannot be measured: it is not a valid solid");
  }
  const Mesh mesh = toMesh(solid->getManifold());
  const BoundingBox box = geometry->getBoundingBox();
  double bedContactArea = 0;
  const json leaning = overhangs(mesh, box.min().z(), options.overhangAngle, bedContactArea);
  return json{
    {"overhangAngle", options.overhangAngle},
    {"bedContactArea", bedContactArea},
    {"overhangs", leaning},
    {"walls", walls(solid->getManifold(), mesh, box.sizes().norm(), options.minWall, deadline)}};
}

#else

json check(const std::shared_ptr<const Geometry>&, const Options&)
{
  throw ToolError("this build has no Manifold library, which the printability check needs");
}

#endif

}  // namespace mcp::print
