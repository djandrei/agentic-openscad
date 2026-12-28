#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "json/json.hpp"
#include "mcp/protocol/CallTracker.h"
#include "mcp/protocol/JsonRpc.h"
#include "mcp/protocol/Registry.h"

namespace mcp {

struct ServerInfo {
  std::string name;
  std::string version;
  // Free text handed to the client in the initialize result; tells the agent
  // how to use the server.
  std::string instructions;
};

// One parsed message, or batch, whose requests can be cancelled from the
// moment it was received until it is destroyed.
class ReceivedMessage
{
public:
  ReceivedMessage(ReceivedMessage&&) = default;
  ReceivedMessage(const ReceivedMessage&) = delete;
  ReceivedMessage& operator=(const ReceivedMessage&) = delete;
  ReceivedMessage& operator=(ReceivedMessage&&) = delete;
  ~ReceivedMessage();

  // True if a request in it carries a progress token.
  bool wantsProgress() const;

private:
  friend class Server;
  struct Item {
    json message;
    CallTracker::Flag cancelled;  // null when the message cannot be cancelled
  };

  ReceivedMessage(CallTracker& tracker, std::string client)
    : tracker_(tracker), client_(std::move(client))
  {
  }

  CallTracker& tracker_;
  std::string client_;
  std::vector<Item> items_;
  bool batch_ = false;
  std::optional<jsonrpc::Error> error_;  // the text was not a JSON-RPC message
};

// Transport-agnostic MCP server: turns incoming JSON-RPC messages into
// responses. Only receive() is thread-safe; the transport must call the rest
// from one thread at a time (see Executor in transport/Transport.h).
class Server
{
public:
  using NotificationSink = std::function<void(const json&)>;
  // Called after every tools/call with the outcome and the wall time in ms.
  using ToolObserver = std::function<void(const std::string& name, const json& args,
                                          const ToolResult& result, double millis)>;
  // Consulted before running a tool; a returned string blocks the call with
  // that message as a tool error (used by the GUI's pause control).
  using ToolGate = std::function<std::optional<std::string>(const std::string& name)>;

  Server(ServerInfo info, ToolRegistry& tools, ResourceRegistry& resources, PromptRegistry& prompts);

  // Parses a message of `client` (any text that tells clients apart) and
  // carries out a notifications/cancelled in it at once, also while handle()
  // runs on another thread. Returns nullopt when nothing is left to handle.
  std::optional<ReceivedMessage> receive(const std::string& client, const std::string& text);
  // Handles a received message. A request that was cancelled before it started
  // is not carried out. When `answerCancelled` is false, cancelled requests get
  // no response, as MCP asks; HTTP has to answer every request.
  // Notifications about the requests' progress go to `notify`, on the calling
  // thread, for the requests that carry a progress token.
  std::optional<json> handle(const ReceivedMessage& received, bool answerCancelled,
                             const NotificationSink& notify = nullptr);

  // Parses and handles one message. Returns the response to send, or nullopt
  // when nothing must be sent (notifications).
  std::optional<json> handleText(const std::string& text);
  std::optional<json> handleMessage(const json& message);

  bool isInitialized() const { return initialized_; }
  const std::string& protocolVersion() const { return protocolVersion_; }
  static const std::vector<std::string>& supportedProtocolVersions();

  // Server -> client notifications are handed to the transport through the sink.
  void setNotificationSink(NotificationSink sink) { sink_ = std::move(sink); }
  void notify(const std::string& method, json params = json::object());

  void setToolObserver(ToolObserver observer) { observer_ = std::move(observer); }
  void setToolGate(ToolGate gate) { gate_ = std::move(gate); }

  json capabilities() const;

private:
  std::optional<json> handleSingle(const json& message, const CallTracker::Flag& cancelled = nullptr,
                                   bool answerCancelled = true,
                                   const NotificationSink& notify = nullptr);
  json dispatch(const json& id, const std::string& method, const json& params);
  json onInitialize(const json& params);
  json onToolsCall(const json& params);
  json onResourcesRead(const json& params);
  json onPromptsGet(const json& params);

  ServerInfo info_;
  ToolRegistry& tools_;
  ResourceRegistry& resources_;
  PromptRegistry& prompts_;
  NotificationSink sink_;
  ToolObserver observer_;
  ToolGate gate_;
  CallTracker tracker_;
  bool initialized_ = false;
  std::string protocolVersion_;
};

}  // namespace mcp
