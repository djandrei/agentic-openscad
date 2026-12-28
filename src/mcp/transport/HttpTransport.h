#pragma once

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "mcp/protocol/Server.h"
#include "mcp/transport/TokenStore.h"
#include "mcp/transport/Transport.h"

namespace mcp {

struct HttpOptions {
  std::string bindAddress = "127.0.0.1";
  unsigned short port = 0;  // 0 = pick a free port; see HttpTransport::port()
  std::string token;        // empty = no authentication (tests only); ignored when `tokens` is set
  // When set, requests must carry one of the store's tokens (an empty store
  // rejects every request). The viewer uses this to add and revoke tokens.
  std::shared_ptr<TokenStore> tokens;
  std::string path = "/mcp";
  // A client that takes longer to send its request or to read the response is
  // disconnected. Does not limit how long a call may run.
  std::chrono::milliseconds ioTimeout{30000};
};

// Random bearer token, `bytes` random bytes rendered as hex.
std::string generateToken(size_t bytes = 16);

// MCP Streamable HTTP transport (POST only; no server-initiated SSE stream).
// A call whose client asked for progress and accepts text/event-stream is
// answered with a stream once there is progress to report, all others with
// one JSON body.
// Binds to the loopback address, validates the Origin header against
// localhost to block DNS-rebinding, and requires `Authorization: Bearer
// <token>`. Every connection has its own thread, so a request is received and
// checked while another one runs; Server calls go through the executor, one at
// a time.
class HttpTransport
{
public:
  struct Response {
    unsigned status;
    std::string contentType;
    std::string body;
    std::map<std::string, std::string> headers;
  };

  // Sends one JSON-RPC message as an event of a streamed response.
  using EventWriter = std::function<void(const nlohmann::json& message)>;

  HttpTransport(Server& server, HttpOptions options, Executor executor = serialExecutor());
  ~HttpTransport();

  HttpTransport(const HttpTransport&) = delete;
  HttpTransport& operator=(const HttpTransport&) = delete;

  // Binds and starts the serving thread. Throws std::runtime_error when the
  // address cannot be bound.
  void start();
  void stop();
  bool running() const;
  unsigned short port() const;
  std::string url() const;  // http://<bind>:<port><path>

  // Handles one HTTP request without a socket. Header names must be lowercase.
  // Public so the protocol-level behaviour is unit-testable. Thread-safe.
  // With `writeEvent` the response may be streamed: when it was called, the
  // whole response went through it and the returned one is to be ignored.
  Response handle(const std::string& method, const std::string& target,
                  const std::map<std::string, std::string>& headers, const std::string& body,
                  const EventWriter& writeEvent = nullptr);

private:
  // More calls than this waiting or running are refused with 503, and more
  // connections than kMaxConnections are closed at once.
  static constexpr int kMaxCalls = 16;
  static constexpr size_t kMaxConnections = 64;

  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace mcp
