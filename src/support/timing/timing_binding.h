/** Binds timing sessions and parent scopes to the current thread. */
#pragma once

#include <cstdint>

/** Provides compiler timing collection and scope management. */
namespace sun::support {
/** Owns records referenced by borrowed thread contexts. */
class TimingSession;

/** Identifies the active session and stage on a thread without owning either.
 * For example, a nested stage uses currentStageId as its parentStageId.
 * A worker can install a copy, provided the session and parent stage outlive
 * it. The context itself has no identity. */
struct TimingContext {
  /** Collector for new stages; null disables timing on this thread. */
  TimingSession* currentSession = nullptr;
  /** Active stage invocation; new stages become its children. Zero means no
   * active stage. */
  int64_t currentStageId = 0;
};

/** Binds a captured context to this thread and restores the previous binding.
 * For example, bind a parent's context inside a joined worker thread. */
class TimingBinding {
 public:
  /** Borrows a context whose session outlives this binding. */
  explicit TimingBinding(TimingContext context);
  /** Restores the previous thread context. */
  ~TimingBinding();
  /** Bindings cannot be copied. */
  TimingBinding(const TimingBinding&) = delete;
  /** Bindings cannot be assigned. */
  TimingBinding& operator=(const TimingBinding&) = delete;
  /** Captures this thread's active session and stage invocation. */
  static TimingContext current();

 private:
  /** Allows a stage to install and restore its current thread's scope. */
  friend class TimingStage;
  static thread_local TimingContext currentContext_;
  TimingContext prevContext_;
};

}  // namespace sun::support
