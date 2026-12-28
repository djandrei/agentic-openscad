#pragma once

#include <memory>

#include "json/json.hpp"

class Geometry;

// Measurements that tell whether a model can be printed layer by layer. They
// describe the mesh; what a printer can do is up to the caller's limits.
namespace mcp::print {

struct Options {
  // Degrees a surface may lean out from the vertical: 0 is a wall, 90 a flat
  // ceiling.
  double overhangAngle = 45;
  // Walls thinner than this (mm) are reported.
  double minWall = 0.8;
  double timeoutSeconds = 60;
};

// Checks a closed 3D geometry, built upwards along Z with its lowest point on
// the bed. Throws ToolError for anything else.
nlohmann::json check(const std::shared_ptr<const Geometry>& geometry, const Options& options);

}  // namespace mcp::print
