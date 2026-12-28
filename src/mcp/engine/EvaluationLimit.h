#pragma once

#include <atomic>
#include <chrono>
#include <memory>

class AbstractNode;

namespace mcp {

// Limits how long OpenSCAD may evaluate while this object exists: past the
// limit, or when the client cancels the call (CallContext), the next
// evaluation step throws ProgressCancelException. Steps are
// the script's calls and loop iterations and the nodes of the geometry tree,
// so a single long operation (a mesh conversion, one minkowski()) still runs
// to its end. Limits nest: an inner one never outlasts the outer one. For the
// thread that evaluates only.
class EvaluationLimit
{
public:
  using Clock = std::chrono::steady_clock;

  explicit EvaluationLimit(double seconds, Clock::time_point start = Clock::now());
  ~EvaluationLimit();
  EvaluationLimit(const EvaluationLimit&) = delete;
  EvaluationLimit& operator=(const EvaluationLimit&) = delete;

  // Numbers the nodes of a new tree before its geometry is evaluated.
  void prepare(const std::shared_ptr<AbstractNode>& root);

private:
  static void onTick();
  static void onProgress(const std::shared_ptr<const AbstractNode>&, void *userdata, int mark);
  void install();
  void check() const;

  static EvaluationLimit *current_;
  EvaluationLimit *outer_;
  Clock::time_point deadline_;
  const std::atomic<bool> *cancelled_;
  unsigned ticks_ = 0;
  int nodes_ = 0;  // of the prepared tree
};

}  // namespace mcp
