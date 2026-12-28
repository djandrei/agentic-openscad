#include "mcp/viewer/ViewerBridge.h"

#include <QMetaObject>
#include <QOpenGLContext>
#include <QThread>

#include <chrono>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <string>

#ifdef ENABLE_EGL
#include "glad/egl.h"
#endif
#include "gui/QSettingsCached.h"
#include "mcp/BuildInfo.h"
#include "mcp/Capabilities.h"
#include "mcp/session/EngineSession.h"
#include "mcp/session/MessageLog.h"
#include "mcp/tools/CompileTools.h"
#include "mcp/tools/CoreTools.h"
#include "mcp/tools/DocsTools.h"
#include "mcp/tools/FileTools.h"
#include "mcp/tools/LibraryTools.h"
#include "mcp/tools/ParamTools.h"
#include "mcp/tools/PrintTools.h"
#include "mcp/tools/ViewTools.h"
#include "mcp/transport/TokenFile.h"
#include "mcp/viewer/TokenDialog.h"
#include "mcp/viewer/ViewerWindow.h"
#include "version.h"

namespace mcp {

namespace {

QString summarizeArgs(const nlohmann::json& args)
{
  if (!args.is_object() || args.empty()) return QString();
  nlohmann::json shortened = nlohmann::json::object();
  for (const auto& [key, value] : args.items()) {
    if (value.is_string() && value.get<std::string>().size() > 60) {
      shortened[key] = value.get<std::string>().substr(0, 57) + "...";
    } else if (value.is_array() || value.is_object()) {
      shortened[key] = value.is_array() ? "[" + std::to_string(value.size()) + " items]" : "{...}";
    } else {
      shortened[key] = value;
    }
  }
  return QString::fromStdString(
    shortened.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

}  // namespace

ViewerBridge::ViewerBridge(Options options, ViewerWindow *window)
  : QObject(window),
    options_(std::move(options)),
    window_(window),
    sessions_("viewer", [](std::shared_ptr<Project> project) {
      return std::make_unique<EngineSession>(std::move(project));
    })
{
  MessageLog::instance().attach();
  registerCoreTools(tools_, sessions_);
  registerFileTools(tools_, sessions_);
  registerCompileTools(tools_, sessions_);
  registerViewTools(tools_, sessions_);
  registerPrintTools(tools_, sessions_);
  registerParamTools(tools_, sessions_);
  registerLibraryTools(tools_, sessions_);
  registerDocsTools(tools_, sessions_);
  applyCapabilities(tools_, capabilitiesOff());
  registerDocsResources(resources_, prompts_, sessions_);
  server_ =
    std::make_unique<Server>(ServerInfo{serverName(), openscad_versionnumber, serverInstructions()},
                             tools_, resources_, prompts_);
  server_->setToolObserver([this](const std::string& name, const nlohmann::json& args,
                                  const ToolResult& result, double millis) {
    emit toolCalled(QString::fromStdString(name), summarizeArgs(args), !result.isError, millis);
  });
  server_->setToolGate([this](const std::string& name) -> std::optional<std::string> {
    if (paused_ && name != "status" && name != "version") {
      return std::string(
        "paused: the user paused the agent in the viewer. Wait and retry; status "
        "reports paused=false once resumed.");
    }
    return std::nullopt;
  });
  startupToken_ = options_.token.empty() ? generateToken() : options_.token;
  tokens_->addValue(startupToken_, "startup");
  sessions_.setCurrentChanged(
    [this](ProjectSession *session) { window_->showSession(dynamic_cast<EngineSession *>(session)); });
  connect(this, &ViewerBridge::stateChanged, this, [this] {
    QString status = tr("server stopped");
    if (running()) {
      status =
        tokens_->list().empty() ? tr("MCP %1 — no access tokens").arg(url()) : tr("MCP %1").arg(url());
    }
    window_->setServerStatus(status);
    window_->setTokensEnabled(running());
    window_->setPausedIndicator(paused_);
  });
  connect(this, &ViewerBridge::toolCalled, window_, &ViewerWindow::appendToolCall);
  connect(window_, &ViewerWindow::pauseToggled, this, &ViewerBridge::setPaused);
  connect(window_, &ViewerWindow::tokensRequested, this, [this] {
    if (!tokenDialog_) tokenDialog_ = new TokenDialog(*this, window_);
    tokenDialog_->show();
    tokenDialog_->raise();
    tokenDialog_->activateWindow();
  });
}

ViewerBridge::~ViewerBridge()
{
  stop();
}

bool ViewerBridge::start(std::string *error)
{
  if (running()) return true;
  HttpOptions httpOptions;
  const int port = options_.port > 0
                     ? options_.port
                     : QSettingsCached().value("agent/port", Options::kDefaultPort).toInt();
  httpOptions.port = static_cast<unsigned short>(port);
  httpOptions.tokens = tokens_;
  stopping_ = false;
  transport_ = std::make_unique<HttpTransport>(*server_, httpOptions,
                                               [this](const std::function<void()>& fn) { execute(fn); });
  try {
    transport_->start();
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    transport_.reset();
    return false;
  }
  if (!options_.tokenFile.empty()) {
    std::string tokenFileError;
    if (!writeTokenFile(options_.tokenFile, startupToken_, &tokenFileError)) {
      if (error) *error = "cannot write token file: " + tokenFileError;
      transport_->stop();
      transport_.reset();
      return false;
    }
  }
  std::cerr << "agentic-openscad: MCP server listening on " << transport_->url() << "\n";
  if (options_.tokenFile.empty()) {
    std::cerr << "agentic-openscad: bearer token " << startupToken_ << "\n";
    std::cerr << "agentic-openscad: " << claudeCodeCommand().toStdString() << "\n";
  } else {
    // The token stays out of stderr, which often ends up in shared logs.
    std::cerr << "agentic-openscad: bearer token written to " << options_.tokenFile << "\n";
    std::cerr << "agentic-openscad: "
              << claudeCommandWithTokenFile(transport_->url(), options_.tokenFile) << "\n";
  }
  emit stateChanged();
  return true;
}

void ViewerBridge::stop()
{
  if (!transport_) return;
  stopping_ = true;
  transport_->stop();
  transport_.reset();
  if (!options_.tokenFile.empty()) removeTokenFile(options_.tokenFile);
  emit stateChanged();
}

bool ViewerBridge::running() const
{
  return transport_ && transport_->running();
}

QString ViewerBridge::url() const
{
  return transport_ ? QString::fromStdString(transport_->url()) : QString();
}

QString ViewerBridge::claudeCodeCommand() const
{
  return claudeCodeCommand(QString::fromStdString(startupToken_));
}

QString ViewerBridge::claudeCodeCommand(const QString& token) const
{
  if (!running()) return QString();
  return QStringLiteral(
           "claude mcp add --transport http openscad %1 --header \"Authorization: Bearer %2\"")
    .arg(url(), token);
}

TokenEntry ViewerBridge::addToken(const QString& label)
{
  TokenEntry entry = tokens_->add(label.trimmed().toStdString());
  emit stateChanged();
  return entry;
}

void ViewerBridge::removeToken(int id)
{
  tokens_->remove(id);
  emit stateChanged();
}

void ViewerBridge::setPaused(bool paused)
{
  if (paused_ == paused) return;
  paused_ = paused;
  for (auto *session : sessions_.sessions()) {
    if (auto *engine = dynamic_cast<EngineSession *>(session)) engine->setPaused(paused);
  }
  emit stateChanged();
}

// Tools run on the GUI thread, where the viewer's widget context is usually
// current. A capture creates its own offscreen EGL context, and with Mesa a
// thread cannot hold a GLX context and an EGL context at once: eglMakeCurrent
// fails while the widget's context is current, and once the capture's context
// is destroyed Qt cannot make the widget's current again. So the widget's
// context is released before a tool runs and the thread's EGL binding after
// it; Qt binds its context again on the next paint.
void ViewerBridge::runTool(const std::function<void()>& fn)
{
  if (auto *current = QOpenGLContext::currentContext()) current->doneCurrent();
  fn();
#ifdef ENABLE_EGL
  // The EGL entry points are glad pointers, loaded when an offscreen context was first created.
  if (eglGetCurrentContext && eglReleaseThread && eglGetCurrentContext() != EGL_NO_CONTEXT) {
    eglReleaseThread();
  }
#endif
}

void ViewerBridge::execute(const std::function<void()>& fn)
{
  if (QThread::currentThread() == thread()) {
    runTool(fn);
    return;
  }
  auto task = std::make_shared<Task>();
  task->fn = fn;
  auto future = task->done.get_future();
  {
    const std::lock_guard<std::mutex> lock(tasksMutex_);
    tasks_.push_back(task);
  }
  QMetaObject::invokeMethod(this, [this] { pump(); }, Qt::QueuedConnection);
  while (future.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
    if (!stopping_) continue;
    const std::lock_guard<std::mutex> lock(tasksMutex_);
    if (!task->running) {
      task->abandoned = true;
      return;
    }
  }
}

void ViewerBridge::pump()
{
  std::shared_ptr<Task> task;
  {
    const std::lock_guard<std::mutex> lock(tasksMutex_);
    while (!tasks_.empty() && tasks_.front()->abandoned) tasks_.pop_front();
    if (tasks_.empty()) return;
    task = tasks_.front();
    tasks_.pop_front();
    task->running = true;
  }
  runTool(task->fn);
  task->done.set_value();
  const std::lock_guard<std::mutex> lock(tasksMutex_);
  if (!tasks_.empty()) QMetaObject::invokeMethod(this, [this] { pump(); }, Qt::QueuedConnection);
}

}  // namespace mcp
