#include "mcp/session/EngineSession.h"

#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/Tree.h"
#include "core/customizer/ParameterObject.h"
#include "core/progress.h"
#include "geometry/Geometry.h"
#include "mcp/engine/CompileEngine.h"
#include "mcp/engine/EvaluationLimit.h"
#include "mcp/engine/ParamEngine.h"
#include "mcp/engine/ViewEngine.h"
#include "mcp/protocol/CallContext.h"
#include "mcp/protocol/Registry.h"

namespace mcp {

namespace {

// Limit for fitting the camera to a model, which has no timeoutSeconds.
constexpr double kCameraSeconds = 120;

}  // namespace

EngineSession::EngineSession(std::shared_ptr<Project> project) : ProjectSession(std::move(project))
{
  camera_.viewall = true;
  camera_.autocenter = true;
}

nlohmann::json EngineSession::status() const
{
  return nlohmann::json{{"busy", false},
                        {"paused", paused_},
                        {"hasGeometry", last_.geometry != nullptr},
                        {"lastFile", lastFile_}};
}

CompileOutcome EngineSession::compile(const CompileRequest& request)
{
  std::filesystem::path file;
  try {
    file = project().resolve(request.file);
  } catch (const std::invalid_argument& e) {
    throw ToolError(e.what());
  }
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec)) throw ToolError("file not found: " + request.file);

  const auto firstSeq = MessageLog::instance().lastSeq();
  const auto started = std::chrono::steady_clock::now();
  const auto values = parameterValues_.find(project().relative(file));
  EngineResult result = CompileEngine::run(file, request.mode, request.timeoutSeconds, false,
                                           values == parameterValues_.end() ? nullptr : &values->second);

  CompileOutcome outcome;
  outcome.parsed = result.parsed;
  outcome.timedOut = result.timedOut;
  outcome.cancelled = result.cancelled;
  outcome.millis =
    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  if (request.mode == CompileMode::Render) {
    outcome.geometry = CompileEngine::geometrySummary(result.geometry.get());
  }
  const bool evaluated = request.mode == CompileMode::Check ? result.parsed : result.instantiated;
  if (request.mode != CompileMode::Check && result.instantiated) {
    // Keep the geometry of the previous render when this run was a preview.
    if (request.mode == CompileMode::Preview) result.geometry = last_.geometry;
    last_ = std::move(result);
    previewBox_.reset();
    lastFile_ = project().relative(file);
    lastMode_ = request.mode;
  }
  finishOutcome(outcome, firstSeq, evaluated);
  if (observer_) observer_->compileFinished(*this, request, outcome);
  return outcome;
}

void EngineSession::fileWritten(const FileChange& change)
{
  if (!observer_) return;
  observer_->fileWritten(*this, change);
  // With a viewer attached, a write to the main file is previewed right
  // away so the view follows the agent even when it only writes.
  if (project().autoPreview() && change.absolute == project().mainPath()) {
    CompileRequest request;
    request.file = change.path;
    request.mode = CompileMode::Preview;
    try {
      compile(request);
    } catch (const ToolError&) {
      // reported through the messages of the next explicit preview
    }
  }
}

void EngineSession::fileRemoved(const std::string& relativePath)
{
  if (observer_) observer_->fileRemoved(*this, relativePath);
}

void EngineSession::fileRenamed(const std::string& from, const std::string& to)
{
  if (observer_) observer_->fileRenamed(*this, from, to);
}

void EngineSession::librariesChanged()
{
  if (observer_) observer_->librariesChanged(*this);
}

void EngineSession::ensureCompiled(CompileMode mode, double timeoutSeconds)
{
  const bool haveTree = last_.rootNode != nullptr;
  const bool haveGeometry = last_.geometry != nullptr;
  if ((mode == CompileMode::Render && haveGeometry) || (mode == CompileMode::Preview && haveTree))
    return;
  CompileRequest request;
  request.file = lastFile_.empty() ? project().mainFile() : lastFile_;
  request.mode = mode;
  request.timeoutSeconds = timeoutSeconds;
  const CompileOutcome outcome = compile(request);
  if (outcome.timedOut || outcome.cancelled) throw ProgressCancelException();
  if (!outcome.parsed || (mode == CompileMode::Render && !last_.geometry) ||
      (mode == CompileMode::Preview && !last_.rootNode)) {
    throw ToolError("the model does not compile; run preview or render and fix the errors first");
  }
}

nlohmann::json EngineSession::cameraGet() const
{
  return view::cameraToJson(effectiveCamera());
}

Camera EngineSession::effectiveCamera() const
{
  Camera camera = camera_;
  // A model whose evaluation was interrupted is not evaluated again for its box.
  if (!camera.viewall || !last_.rootNode || last_.interrupted()) return camera;
  if (lastMode_ == CompileMode::Render) {
    if (last_.geometry) camera.viewAll(last_.geometry->getBoundingBox());
  } else {
    // last_.geometry belongs to an earlier render here.
    if (!previewBox_) {
      const EvaluationLimit limit(kCameraSeconds);
      const Tree tree(last_.rootNode, last_.documentPath);
      try {
        previewBox_ = view::previewBoundingBox(tree, mode_ == "thrownTogether");
      } catch (const ProgressCancelException&) {
        throw ToolError("fitting the camera to the model took too long; set vpt and vpd instead");
      }
    }
    camera.viewAll(*previewBox_);
  }
  return camera;
}

nlohmann::json EngineSession::cameraSet(const nlohmann::json& spec)
{
  Camera camera = effectiveCamera();
  const bool fit = view::applyCameraSpec(camera, spec);
  camera.viewall = fit;
  camera.autocenter = fit;
  camera_ = camera;
  if (observer_) observer_->cameraChanged(*this);
  return cameraGet();
}

nlohmann::json EngineSession::viewOptionsGet() const
{
  return view::viewOptionsToJson(viewOptions_, colorScheme_, mode_);
}

nlohmann::json EngineSession::viewOptionsSet(const nlohmann::json& spec)
{
  view::applyViewOptionSpec(viewOptions_, colorScheme_, spec);
  if (spec.contains("mode")) {
    const std::string mode = spec["mode"].get<std::string>();
    if (mode != "preview" && mode != "render" && mode != "thrownTogether") {
      throw ToolError("mode must be preview, render or thrownTogether");
    }
    mode_ = mode;
    previewBox_.reset();
  }
  if (observer_) observer_->viewOptionsChanged(*this);
  return viewOptionsGet();
}

std::filesystem::path EngineSession::resolveCaptureTarget(const CaptureRequest& request) const
{
  if (request.views.size() != 1) throw ToolError("path needs exactly one view");
  std::filesystem::path target;
  try {
    target = project().resolve(request.path);
  } catch (const std::invalid_argument& e) {
    throw ToolError(e.what());
  }
  // Checked after links are resolved, so that a link named like an image does
  // not lead to another kind of file.
  if (target.extension() != ".png") throw ToolError("path must be a .png file: " + request.path);
  return target;
}

std::vector<view::CaptureImage> EngineSession::capture(const CaptureRequest& request)
{
  // Drawing a preview evaluates the model again where the caches do not help.
  const EvaluationLimit limit(request.timeoutSeconds);
  try {
    return captureViews(request);
  } catch (const ProgressCancelException&) {
    throw ToolError(CallContext::isCancelled() ? "the capture was cancelled by the client"
                                               : "the capture was cancelled after its timeoutSeconds");
  }
}

std::vector<view::CaptureImage> EngineSession::captureViews(const CaptureRequest& request)
{
  const std::string mode = request.mode.empty() ? mode_ : request.mode;
  if (mode != "preview" && mode != "render" && mode != "thrownTogether") {
    throw ToolError("mode must be preview, render or thrownTogether");
  }
  std::filesystem::path target;
  if (!request.path.empty()) target = resolveCaptureTarget(request);
  ViewOptions options = viewOptions_;
  std::string colorScheme = colorScheme_;
  view::applyViewOptionSpec(options, colorScheme, request.options);
  options.previewer = mode == "thrownTogether" ? Previewer::THROWNTOGETHER : Previewer::OPENCSG;
  ensureCompiled(mode == "render" ? CompileMode::Render : CompileMode::Preview, request.timeoutSeconds);

  std::vector<view::CaptureImage> images;
  Camera lastCamera = camera_;
  for (const auto& spec : request.views) {
    Camera camera = camera_;
    std::string name = "current";
    if (spec.is_string()) {
      name = spec.get<std::string>();
      if (name != "current") {
        const bool fit = view::applyCameraSpec(camera, nlohmann::json{{"preset", name}});
        camera.viewall = fit;
        camera.autocenter = fit;
      }
    } else if (spec.is_object()) {
      name = spec.value("name", std::string("custom"));
      camera = effectiveCamera();
      const bool fit = view::applyCameraSpec(camera, spec);
      camera.viewall = fit;
      camera.autocenter = fit;
    }
    if (mode == "render") {
      images.push_back(view::captureGeometry(last_.geometry, camera, options, colorScheme, request.width,
                                             request.height, name));
    } else {
      Tree tree(last_.rootNode, last_.documentPath);
      images.push_back(
        view::capturePreview(tree, camera, options, colorScheme, request.width, request.height, name));
    }
    lastCamera = camera;
  }
  if (!target.empty()) {
    FileStore::writeAtomically(target, images.front().png);
    images.front().path = project().relative(target);
    if (observer_) observer_->fileExported(*this, images.front().path);
  }
  if (request.keep) {
    camera_ = lastCamera;
    if (observer_) observer_->cameraChanged(*this);
  }
  return images;
}

nlohmann::json EngineSession::geometryInfo()
{
  if (!last_.geometry) throw ToolError("no rendered geometry: call render first");
  return view::geometryInfo(last_.geometry);
}

nlohmann::json EngineSession::printability(const print::Options& options)
{
  if (!last_.geometry) throw ToolError("no rendered geometry: call render first");
  return print::check(last_.geometry, options);
}

nlohmann::json EngineSession::exportGeometry(const std::string& format, const std::string& path,
                                             const nlohmann::json& options)
{
  if (!last_.geometry) throw ToolError("no rendered geometry: call render first");
  std::filesystem::path target;
  try {
    target = project().resolve(path);
  } catch (const std::invalid_argument& e) {
    throw ToolError(e.what());
  }
  nlohmann::json result =
    view::exportGeometry(last_.geometry, format, target, options,
                         (project().root() / lastFile_).string(), camera_, viewOptions_, colorScheme_);
  result["path"] = project().relative(target);
  if (observer_) observer_->fileExported(*this, result["path"].get<std::string>());
  return result;
}

std::filesystem::path EngineSession::resolveFile(const std::string& file) const
{
  std::filesystem::path path;
  try {
    path = project().resolve(file);
  } catch (const std::invalid_argument& e) {
    throw ToolError(e.what());
  }
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) throw ToolError("file not found: " + file);
  return path;
}

nlohmann::json EngineSession::paramsGet(const std::string& file)
{
  const auto path = resolveFile(file);
  const EngineResult parsed = CompileEngine::run(path, CompileMode::Check, 30);
  if (!parsed.sourceFile) throw ToolError("the file does not parse; fix the syntax errors first");
  return describeParameters(path, parsed.sourceFile.get());
}

nlohmann::json EngineSession::describeParameters(const std::filesystem::path& path,
                                                 const SourceFile *sourceFile) const
{
  const auto relative = project().relative(path);
  const auto values = parameterValues_.find(relative);
  return nlohmann::json{
    {"file", relative},
    {"parameters",
     param::describe(sourceFile, values == parameterValues_.end() ? nullptr : &values->second)},
    {"overrides",
     values == parameterValues_.end() ? nlohmann::json::object() : param::toJson(values->second)},
    {"presets", param::presetNames(path)}};
}

nlohmann::json EngineSession::paramsSet(const std::string& file, const nlohmann::json& values,
                                        const std::string& preset, bool reset, bool full)
{
  const auto path = resolveFile(file);
  const auto relative = project().relative(path);
  const auto existing = parameterValues_.find(relative);
  const ParameterSet before = existing == parameterValues_.end() ? ParameterSet() : existing->second;
  if (reset) parameterValues_.erase(relative);
  if (!preset.empty()) {
    bool found = false;
    for (const auto& set : param::readPresets(path)) {
      if (set.name() == preset) {
        parameterValues_[relative] = set;
        found = true;
      }
    }
    if (!found) throw ToolError("unknown preset: " + preset);
  }
  if (values.is_object() && !values.empty()) {
    auto& current = parameterValues_[relative];
    for (const auto& [name, value] : param::fromJson(values)) current[name] = value;
  }
  if (observer_) observer_->paramsChanged(*this, relative);

  const EngineResult parsed = CompileEngine::run(path, CompileMode::Check, 30);
  if (!parsed.sourceFile) throw ToolError("the file does not parse; fix the syntax errors first");
  nlohmann::json reply = describeParameters(path, parsed.sourceFile.get());
  if (full) return reply;
  // Both descriptions list the file's parameters in the same order.
  const nlohmann::json previous = param::describe(parsed.sourceFile.get(), &before);
  nlohmann::json listed = nlohmann::json::array();
  for (size_t i = 0; i < previous.size(); ++i) {
    const auto& parameter = reply["parameters"][i];
    if (values.contains(parameter["name"].get<std::string>()) ||
        parameter["value"] != previous[i]["value"]) {
      listed.push_back(parameter);
    }
  }
  reply["parameters"] = listed;
  return reply;
}

nlohmann::json EngineSession::parameterSummary() const
{
  if (!last_.sourceFile) return nlohmann::json::array();
  const auto values = parameterValues_.find(lastFile_);
  return param::describe(last_.sourceFile.get(),
                         values == parameterValues_.end() ? nullptr : &values->second);
}

nlohmann::json EngineSession::presetsList(const std::string& file)
{
  const auto path = resolveFile(file);
  nlohmann::json list = nlohmann::json::array();
  for (const auto& set : param::readPresets(path)) {
    list.push_back(nlohmann::json{{"name", set.name()}, {"values", param::toJson(set)}});
  }
  return nlohmann::json{{"file", project().relative(path)},
                        {"presetFile", project().relative(param::presetFile(path))},
                        {"presets", list}};
}

nlohmann::json EngineSession::presetSave(const std::string& file, const std::string& name)
{
  if (name.empty()) throw ToolError("preset name must not be empty");
  const auto path = resolveFile(file);
  const auto relative = project().relative(path);
  const EngineResult parsed = CompileEngine::run(path, CompileMode::Check, 30);
  if (!parsed.sourceFile) throw ToolError("the file does not parse; fix the syntax errors first");
  ParameterObjects objects = ParameterObjects::fromSourceFile(parsed.sourceFile.get());
  const auto values = parameterValues_.find(relative);
  if (values != parameterValues_.end()) objects.importValues(values->second);
  param::writePreset(path, objects.exportValues(name));
  if (observer_) observer_->paramsChanged(*this, relative);
  return presetsList(file);
}

}  // namespace mcp
