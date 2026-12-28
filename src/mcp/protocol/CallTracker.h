#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "json/json.hpp"

namespace mcp {

// The requests that were received and not answered yet, so that a client can
// cancel them. Clients choose their request ids themselves, so an id counts
// only together with the client it came from. Thread-safe.
class CallTracker
{
public:
  using Flag = std::shared_ptr<std::atomic<bool>>;

  // Returns the flag that cancel() sets for this request.
  Flag add(const std::string& client, const nlohmann::json& id);
  void remove(const std::string& client, const nlohmann::json& id, const Flag& flag);
  // Ignores requests it does not know: they may have been answered already.
  void cancel(const std::string& client, const nlohmann::json& id);

private:
  using Key = std::pair<std::string, std::string>;  // client, id as JSON text
  std::mutex mutex_;
  std::multimap<Key, Flag> calls_;
};

}  // namespace mcp
