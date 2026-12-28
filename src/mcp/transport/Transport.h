#pragma once

#include <functional>
#include <memory>
#include <mutex>

namespace mcp {

// Runs a unit of work on the thread that owns the Server and the sessions,
// and returns once it has completed. Transports call every Server method
// through their executor, so the protocol and session layers stay
// single-threaded: an executor given to a transport that serves several clients
// runs one unit at a time. It may return without running the unit when the
// program is stopping.
using Executor = std::function<void(const std::function<void()>&)>;

// For one calling thread (stdio, tests).
inline void directExecutor(const std::function<void()>& fn)
{
  fn();
}

// Runs each unit on the calling thread, one at a time.
inline Executor serialExecutor()
{
  return [mutex = std::make_shared<std::mutex>()](const std::function<void()>& fn) {
    const std::lock_guard<std::mutex> lock(*mutex);
    fn();
  };
}

}  // namespace mcp
