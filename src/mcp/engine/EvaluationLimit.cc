#include "mcp/engine/EvaluationLimit.h"

#include <algorithm>
#include <chrono>
#include <memory>

#include "core/EvaluationTick.h"
#include "core/node.h"
#include "core/progress.h"

namespace mcp {

EvaluationLimit *EvaluationLimit::current_ = nullptr;

EvaluationLimit::EvaluationLimit(double seconds, Clock::time_point start)
  : outer_(current_),
    deadline_(start + std::chrono::milliseconds(static_cast<long long>(seconds * 1000)))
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
}

void EvaluationLimit::check() const
{
  if (Clock::now() > deadline_) throw ProgressCancelException();
}

void EvaluationLimit::onTick()
{
  // Reading the clock costs more than a script's step, so not on every one.
  if (++current_->ticks_ % 256 == 0) current_->check();
}

void EvaluationLimit::onProgress(const std::shared_ptr<const AbstractNode>&, void *userdata, int)
{
  static_cast<const EvaluationLimit *>(userdata)->check();
}

}  // namespace mcp
