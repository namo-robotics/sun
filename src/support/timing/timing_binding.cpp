/** Maintains independent timing contexts for each thread. */
#include "support/timing/timing_binding.h"

/** Provides compiler timing collection and scope management. */
namespace sun::support {
thread_local TimingContext TimingBinding::currentContext_;

TimingBinding::TimingBinding(TimingContext context)
    : prevContext_(currentContext_) {
  currentContext_ = context;
}

TimingBinding::~TimingBinding() { currentContext_ = prevContext_; }

TimingContext TimingBinding::current() { return currentContext_; }

}  // namespace sun::support
