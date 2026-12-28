#include "mcp/engine/EvaluationLimit.h"

#include <algorithm>
#include <chrono>
#include <memory>

#include "core/EvaluationTick.h"
#include "core/node.h"
#include "core/progress.h"
#include "mcp/protocol/CallContext.h"

namespace mcp {

EvaluationLimit *EvaluationLimit::current_ = nullptr;

EvaluationLimit::EvaluationLimit(double seconds, Clock::time_point start)
  : outer_(current_),
    deadline_(start + std::chrono::milliseconds(static_cast<long long>(seconds * 1000))),
    cancelled_(CallContext::cancelFlag())
{
  if (outer_) deadline_ = std::min(deadline_, outer_->deadline_);
  install();
}

EvaluationLimit::~EvaluationLimit()
{
  if (outer_) {
    outer_->install();
    return;
  }
  current_ = nullptr;
  evaluation_tick_handler = nullptr;
  progress_report_fin();
}

void EvaluationLimit::install()
{
  current_ = this;
  evaluation_tick_handler = &onTick;
  progress_report_f = &onProgress;
  progress_report_userdata = this;
}

void EvaluationLimit::prepare(const std::shared_ptr<AbstractNode>& root)
{
  progress_report_prep(root, &onProgress, this);
  nodes_ = progress_report_count;
}

void EvaluationLimit::check() const
{
  if ((cancelled_ && *cancelled_) || Clock::now() > deadline_) throw ProgressCancelException();
}

void EvaluationLimit::onTick()
{
  // Reading the clock costs more than a script's step, so not on every one.
  const auto *cancelled = current_->cancelled_;
  if (++current_->ticks_ % 256 == 0 || (cancelled && cancelled->load(std::memory_order_relaxed))) {
    current_->check();
  }
}

void EvaluationLimit::onProgress(const std::shared_ptr<const AbstractNode>&, void *userdata, int mark)
{
  const auto *limit = static_cast<const EvaluationLimit *>(userdata);
  limit->check();
  // CGAL's unions count their own steps, which can go past the last node.
  if (limit->nodes_ > 0) CallContext::reportProgress(std::min(mark, limit->nodes_), limit->nodes_);
}

}  // namespace mcp
