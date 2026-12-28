#include "mcp/protocol/CallContext.h"

#include <atomic>
#include <utility>

namespace mcp {

CallContext *CallContext::current_ = nullptr;

CallContext::CallContext(CancelFlag cancelFlag) : outer_(current_), cancelFlag_(std::move(cancelFlag))
{
  current_ = this;
}

CallContext::~CallContext()
{
  current_ = outer_;
}

const std::atomic<bool> *CallContext::cancelFlag()
{
  return current_ ? current_->cancelFlag_.get() : nullptr;
}

bool CallContext::isCancelled()
{
  const auto *flag = cancelFlag();
  return flag && *flag;
}

}  // namespace mcp
