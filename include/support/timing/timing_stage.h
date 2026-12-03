/** Records a registered timing stage for the lifetime of a scope. */
#pragma once

#include "support/timing/timing_session.h"

/** Provides compiler timing collection and scope management. */
namespace sun::support {
/** Times concrete work, or an explicitly marked organizational container.
 * For example, TimingStage
 * parseTiming(timing_stages::Parse) records until scope exit.
 */
class TimingStage {
 public:
  /** Starts a scope only when this thread has an enabled timing session.
   * For example, TimingStage(timing_stages::Parse)
   * measures until destruction or finish().
   * @param stage Operation whose metadata is defined by TimingSession.
   */
  explicit TimingStage(const timing_stages::StageDefinition& stage);
  /** Closes the record and restores its parent, including during unwinding. */
  ~TimingStage();
  /** Stops early; repeated calls are harmless. */
  void finish();
  /** Scopes cannot be copied. */
  TimingStage(const TimingStage&) = delete;
  /** Scopes cannot be assigned. */
  TimingStage& operator=(const TimingStage&) = delete;

 protected:
  TimingContext prevContext_;
  /** Active invocation record; zero means inactive or already finished. */
  int64_t stageId_ = 0;
};

}  // namespace sun::support
