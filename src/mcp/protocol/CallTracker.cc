#include "mcp/protocol/CallTracker.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

namespace mcp {

CallTracker::Flag CallTracker::add(const std::string& client, const nlohmann::json& id)
{
  auto flag = std::make_shared<std::atomic<bool>>(false);
  const std::lock_guard<std::mutex> lock(mutex_);
  calls_.emplace(Key{client, id.dump()}, flag);
  return flag;
}

void CallTracker::remove(const std::string& client, const nlohmann::json& id, const Flag& flag)
{
  const std::lock_guard<std::mutex> lock(mutex_);
  const auto range = calls_.equal_range(Key{client, id.dump()});
  for (auto it = range.first; it != range.second; ++it) {
    if (it->second == flag) {
      calls_.erase(it);
      return;
    }
  }
}

void CallTracker::cancel(const std::string& client, const nlohmann::json& id)
{
  const std::lock_guard<std::mutex> lock(mutex_);
  const auto range = calls_.equal_range(Key{client, id.dump()});
  for (auto it = range.first; it != range.second; ++it) *it->second = true;
}

}  // namespace mcp
