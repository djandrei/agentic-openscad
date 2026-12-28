#include "mcp/transport/HttpTransport.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iomanip>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include "mcp/protocol/JsonRpc.h"

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
using tcp = net::ip::tcp;

namespace mcp {

std::string generateToken(size_t bytes)
{
  std::random_device rd;
  std::ostringstream out;
  out << std::hex << std::setfill('0');
  for (size_t i = 0; i < bytes; ++i) {
    out << std::setw(2) << (rd() & 0xffU);
  }
  return out.str();
}

namespace {

std::string toLower(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
  return s;
}

// Host part of an Origin header value ("http://localhost:1234" -> "localhost").
std::string originHost(const std::string& origin)
{
  std::string rest = origin;
  const auto scheme = rest.find("://");
  if (scheme != std::string::npos) rest = rest.substr(scheme + 3);
  if (!rest.empty() && rest[0] == '[') {
    const auto close = rest.find(']');
    return close == std::string::npos ? rest : rest.substr(0, close + 1);
  }
  const auto end = rest.find_first_of(":/");
  return end == std::string::npos ? rest : rest.substr(0, end);
}

bool originAllowed(const std::string& origin)
{
  if (origin.empty() || origin == "null") return true;
  const std::string host = toLower(originHost(origin));
  return host == "localhost" || host == "127.0.0.1" || host == "[::1]";
}

HttpTransport::Response jsonResponse(unsigned status, const std::string& body)
{
  return {status, "application/json", body, {}};
}

HttpTransport::Response errorResponse(unsigned status, const std::string& message)
{
  return jsonResponse(status, nlohmann::json{{"error", message}}.dump());
}

}  // namespace

class HttpTransport::Impl
{
public:
  Impl(Server& server, HttpOptions options, Executor executor)
    : server(server), options(std::move(options)), executor(std::move(executor))
  {
  }

  using Clock = std::chrono::steady_clock;

  // One client connection and the thread that serves it. `mutex` guards the
  // socket against being closed while another thread shuts it down.
  struct Connection {
    explicit Connection(tcp::socket s) : socket(std::move(s)) {}
    tcp::socket socket;
    std::mutex mutex;
    std::optional<Clock::time_point> deadline;  // set while reading or writing
    std::thread thread;
    std::atomic<bool> finished{false};

    void expireAfter(Clock::duration timeout)
    {
      const std::lock_guard<std::mutex> lock(mutex);
      deadline = Clock::now() + timeout;
    }
    void neverExpire()
    {
      const std::lock_guard<std::mutex> lock(mutex);
      deadline.reset();
    }
    // Ends blocking reads and writes of the serving thread.
    void shutdown()
    {
      const std::lock_guard<std::mutex> lock(mutex);
      shutdownLocked();
    }
    void shutdownIfExpired()
    {
      const std::lock_guard<std::mutex> lock(mutex);
      if (deadline && Clock::now() > *deadline) shutdownLocked();
    }
    void close()
    {
      const std::lock_guard<std::mutex> lock(mutex);
      deadline.reset();
      shutdownLocked();
      beast::error_code ec;
      socket.close(ec);
    }

  private:
    void shutdownLocked()
    {
      beast::error_code ec;
      if (socket.is_open()) socket.shutdown(tcp::socket::shutdown_both, ec);
    }
  };

  Server& server;
  HttpOptions options;
  Executor executor;
  net::io_context ioc{1};
  std::optional<tcp::acceptor> acceptor;
  net::steady_timer sweepTimer{ioc};
  std::thread thread;  // accepts connections and disconnects slow clients
  std::atomic<bool> running{false};
  std::atomic<int> calls{0};
  // Touched by the accepting thread, and by stop() once that has ended.
  std::list<std::unique_ptr<Connection>> connections;

  void doAccept(HttpTransport *owner)
  {
    acceptor->async_accept([this, owner](beast::error_code ec, tcp::socket socket) {
      if (!ec && running) startConnection(owner, std::move(socket));
      if (running && acceptor && acceptor->is_open()) doAccept(owner);
    });
  }

  void joinFinished()
  {
    for (auto it = connections.begin(); it != connections.end();) {
      if ((*it)->finished) {
        (*it)->thread.join();
        it = connections.erase(it);
      } else {
        ++it;
      }
    }
  }

  void sweep()
  {
    sweepTimer.expires_after(std::min<Clock::duration>(options.ioTimeout, std::chrono::seconds(1)));
    sweepTimer.async_wait([this](beast::error_code ec) {
      if (ec || !running) return;
      joinFinished();
      for (auto& connection : connections) connection->shutdownIfExpired();
      sweep();
    });
  }

  void startConnection(HttpTransport *owner, tcp::socket socket)
  {
    joinFinished();
    if (connections.size() >= kMaxConnections) return;  // closes the socket
    connections.push_back(std::make_unique<Connection>(std::move(socket)));
    Connection *connection = connections.back().get();
    try {
      connection->thread = std::thread([this, owner, connection] {
        try {
          serveRequest(owner, *connection);
        } catch (const std::exception&) {
          // Malformed request or broken connection: drop it.
        }
        connection->close();
        connection->finished = true;
      });
    } catch (const std::system_error&) {
      connections.pop_back();  // no thread available: drop the connection
    }
  }

  // Serves one request, then the connection is closed (Connection: close), so
  // that idle connections do not hold threads.
  void serveRequest(HttpTransport *owner, Connection& connection)
  {
    beast::error_code ec;
    beast::flat_buffer buffer;
    http::request_parser<http::string_body> parser;
    parser.body_limit(64U * 1024U * 1024U);
    connection.expireAfter(options.ioTimeout);
    http::read(connection.socket, buffer, parser, ec);
    connection.neverExpire();
    if (ec) return;
    const auto req = parser.release();

    std::map<std::string, std::string> headers;
    for (const auto& field : req) {
      headers[toLower(std::string(field.name_string()))] = std::string(field.value());
    }
    bool streaming = false;
    EventWriter writeEvent;
    // Older clients do not know the chunks a stream is sent in.
    if (req.version() >= 11) {
      writeEvent = [&](const nlohmann::json& message) {
        connection.expireAfter(options.ioTimeout);
        if (!streaming) {
          streaming = true;
          http::response<http::empty_body> head{http::status::ok, req.version()};
          head.set(http::field::server, "agentic-openscad");
          head.set(http::field::content_type, "text/event-stream");
          head.set(http::field::cache_control, "no-cache");
          head.keep_alive(false);
          head.chunked(true);
          http::response_serializer<http::empty_body> serializer{head};
          http::write_header(connection.socket, serializer, ec);
        }
        const std::string event = "event: message\ndata: " + jsonrpc::serialize(message) + "\n\n";
        // A client that has gone does not end the call.
        if (!ec) net::write(connection.socket, http::make_chunk(net::buffer(event)), ec);
        connection.neverExpire();
      };
    }
    const Response result = owner->handle(std::string(req.method_string()), std::string(req.target()),
                                          headers, req.body(), writeEvent);
    if (streaming) {
      connection.expireAfter(options.ioTimeout);
      if (!ec) net::write(connection.socket, http::make_chunk_last(), ec);
      return;
    }

    http::response<http::string_body> res{static_cast<http::status>(result.status), req.version()};
    res.set(http::field::server, "agentic-openscad");
    res.set(http::field::content_type, result.contentType);
    for (const auto& [name, value] : result.headers) res.set(name, value);
    res.keep_alive(false);
    res.body() = result.body;
    res.prepare_payload();
    connection.expireAfter(options.ioTimeout);
    http::write(connection.socket, res, ec);
  }
};

HttpTransport::HttpTransport(Server& server, HttpOptions options, Executor executor)
  : impl_(std::make_unique<Impl>(server, std::move(options), std::move(executor)))
{
}

HttpTransport::~HttpTransport()
{
  stop();
}

void HttpTransport::start()
{
  if (impl_->running) return;
  beast::error_code ec;
  const auto address = net::ip::make_address(impl_->options.bindAddress, ec);
  if (ec) throw std::runtime_error("MCP HTTP: invalid bind address " + impl_->options.bindAddress);
  const tcp::endpoint endpoint(address, impl_->options.port);

  impl_->ioc.restart();
  impl_->acceptor.emplace(impl_->ioc);
  impl_->acceptor->open(endpoint.protocol(), ec);
  if (!ec) impl_->acceptor->set_option(net::socket_base::reuse_address(true), ec);
  if (!ec) impl_->acceptor->bind(endpoint, ec);
  if (!ec) impl_->acceptor->listen(net::socket_base::max_listen_connections, ec);
  if (ec) {
    impl_->acceptor.reset();
    throw std::runtime_error("MCP HTTP: cannot listen on " + impl_->options.bindAddress + ":" +
                             std::to_string(impl_->options.port) + ": " + ec.message());
  }
  impl_->options.port = impl_->acceptor->local_endpoint().port();
  impl_->running = true;
  impl_->doAccept(this);
  impl_->sweep();
  impl_->thread = std::thread([this] { impl_->ioc.run(); });
}

void HttpTransport::stop()
{
  if (!impl_->running) return;
  impl_->running = false;
  impl_->ioc.stop();
  if (impl_->thread.joinable()) impl_->thread.join();
  impl_->acceptor.reset();
  impl_->sweepTimer.cancel();
  // Runs the handlers of the cancelled operations, so that none is left for
  // the next start.
  impl_->ioc.restart();
  impl_->ioc.poll();
  // A call that runs is waited for; the executor returns at once for the ones
  // still waiting when the program is stopping.
  for (auto& connection : impl_->connections) connection->shutdown();
  for (auto& connection : impl_->connections) connection->thread.join();
  impl_->connections.clear();
}

bool HttpTransport::running() const
{
  return impl_->running;
}

unsigned short HttpTransport::port() const
{
  return impl_->options.port;
}

std::string HttpTransport::url() const
{
  return "http://" + impl_->options.bindAddress + ":" + std::to_string(port()) + impl_->options.path;
}

HttpTransport::Response HttpTransport::handle(const std::string& method, const std::string& target,
                                              const std::map<std::string, std::string>& headers,
                                              const std::string& body, const EventWriter& writeEvent)
{
  const std::string path = target.substr(0, target.find('?'));
  if (path != impl_->options.path) return errorResponse(404, "Not found");

  const auto origin = headers.find("origin");
  if (origin != headers.end() && !originAllowed(origin->second)) {
    return errorResponse(403, "Origin not allowed");
  }

  std::string client;
  if (impl_->options.tokens) {
    const std::string prefix = "Bearer ";
    const auto auth = headers.find("authorization");
    std::optional<int> tokenId;
    if (auth != headers.end() && auth->second.compare(0, prefix.size(), prefix) == 0) {
      tokenId = impl_->options.tokens->authenticate(auth->second.substr(prefix.size()));
    }
    if (tokenId) {
      client = std::to_string(*tokenId);
    } else {
      Response r = errorResponse(401, "Unauthorized: expected Authorization: Bearer <token>");
      r.headers["WWW-Authenticate"] = "Bearer";
      return r;
    }
  } else if (!impl_->options.token.empty()) {
    const auto auth = headers.find("authorization");
    if (auth == headers.end() || auth->second != "Bearer " + impl_->options.token) {
      Response r = errorResponse(401, "Unauthorized: expected Authorization: Bearer <token>");
      r.headers["WWW-Authenticate"] = "Bearer";
      return r;
    }
  }

  if (method != "POST") {
    Response r = errorResponse(405, "Method not allowed: this server accepts JSON-RPC over POST only");
    r.headers["Allow"] = "POST";
    return r;
  }

  const auto received = impl_->server.receive(client, body);
  if (!received) return {202, "application/json", "", {}};

  struct CallCount {
    std::atomic<int>& calls;
    const int position;
    explicit CallCount(std::atomic<int>& c) : calls(c), position(++c) {}
    ~CallCount() { --calls; }
  } const count(impl_->calls);
  if (count.position > kMaxCalls) return errorResponse(503, "Too many calls are waiting");

  std::optional<nlohmann::json> response;
  bool ran = false;
  const auto accept = headers.find("accept");
  if (writeEvent && received->wantsProgress() && accept != headers.end() &&
      accept->second.find("text/event-stream") != std::string::npos) {
    // The call waits on a thread of its own, so that this one can write the
    // events while it runs and a slow client does not hold it up.
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<nlohmann::json> events;
    bool done = false;
    std::thread caller([&] {
      impl_->executor([&] {
        response = impl_->server.handle(*received, true, [&](const nlohmann::json& note) {
          const std::lock_guard<std::mutex> lock(mutex);
          events.push_back(note);
          ready.notify_one();
        });
        ran = true;
      });
      const std::lock_guard<std::mutex> lock(mutex);
      done = true;
      ready.notify_one();
    });
    bool streamed = false;
    std::unique_lock<std::mutex> lock(mutex);
    while (true) {
      ready.wait(lock, [&] { return done || !events.empty(); });
      if (events.empty()) break;
      const nlohmann::json event = std::move(events.front());
      events.pop_front();
      lock.unlock();
      writeEvent(event);
      streamed = true;
      lock.lock();
    }
    lock.unlock();
    caller.join();
    if (streamed) {
      if (response) writeEvent(*response);
      return {200, "text/event-stream", "", {}};
    }
  } else {
    impl_->executor([&] {
      response = impl_->server.handle(*received, true);
      ran = true;
    });
  }
  if (!ran) return errorResponse(503, "The server is stopping");
  if (!response) return {202, "application/json", "", {}};
  return jsonResponse(200, jsonrpc::serialize(*response));
}

}  // namespace mcp
