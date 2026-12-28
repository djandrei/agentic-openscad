#include "mcp/transport/StdioTransport.h"

#include <condition_variable>
#include <deque>
#include <istream>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <thread>
#include <utility>

#include "mcp/protocol/JsonRpc.h"

namespace mcp {

StdioTransport::StdioTransport(Server& server, std::istream& in, std::ostream& out, Executor executor)
  : server_(server), in_(in), out_(out), executor_(std::move(executor))
{
}

void StdioTransport::send(const nlohmann::json& message)
{
  const std::lock_guard<std::mutex> lock(writeMutex_);
  out_ << jsonrpc::serialize(message) << '\n';
  out_.flush();
}

int StdioTransport::run()
{
  server_.setNotificationSink([this](const nlohmann::json& message) { send(message); });

  std::mutex mutex;
  std::condition_variable ready;
  std::deque<ReceivedMessage> messages;
  bool ended = false;
  std::thread reader([&] {
    std::string line;
    while (std::getline(in_, line)) {
      if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
      auto message = server_.receive("", line);
      if (!message) continue;
      const std::lock_guard<std::mutex> lock(mutex);
      messages.push_back(std::move(*message));
      ready.notify_one();
    }
    const std::lock_guard<std::mutex> lock(mutex);
    ended = true;
    ready.notify_one();
  });

  while (true) {
    std::unique_lock<std::mutex> lock(mutex);
    ready.wait(lock, [&] { return ended || !messages.empty(); });
    if (messages.empty()) break;
    const ReceivedMessage message = std::move(messages.front());
    messages.pop_front();
    lock.unlock();
    std::optional<nlohmann::json> response;
    executor_([&] {
      response = server_.handle(message, false, [this](const nlohmann::json& note) { send(note); });
    });
    if (response) send(*response);
  }
  reader.join();

  server_.setNotificationSink(nullptr);
  return 0;
}

}  // namespace mcp
