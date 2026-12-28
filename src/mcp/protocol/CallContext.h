#pragma once

#include <atomic>
#include <functional>
#include <memory>

namespace mcp {

// What the running tool call can ask of and tell its client. The server makes
// one current while a tool runs; long operations look it up instead of having
// it passed through every layer. For the thread that runs tools only.
class CallContext
{
public:
  using CancelFlag = std::shared_ptr<const std::atomic<bool>>;

  explicit CallContext(CancelFlag cancelFlag);
  ~CallContext();
  CallContext(const CallContext&) = delete;
  CallContext& operator=(const CallContext&) = delete;

  // Set by the client's notifications/cancelled; null outside a call.
  static const std::atomic<bool> *cancelFlag();
  static bool isCancelled();

private:
  static CallContext *current_;
  CallContext *outer_;
  CancelFlag cancelFlag_;
};

}  // namespace mcp
