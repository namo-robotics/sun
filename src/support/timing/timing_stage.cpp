/** Starts and closes stage records while preserving thread-local nesting. */
#include "support/timing/timing_stage.h"

#include "support/timing/stage_definitions.h"
#include "support/timing/timing_binding.h"

/** Provides compiler timing collection and scope management. */
namespace sun::support {
TimingStage::TimingStage(const timing_stages::StageDefinition& stage)
    : prevContext_(TimingBinding::current()) {
  if (!prevContext_.currentSession) {
    return;
  }
  stageId_ = prevContext_.currentSession->begin(stage, prevContext_);
  TimingBinding::currentContext_.currentStageId = stageId_;
}

TimingStage::~TimingStage() { finish(); }

void TimingStage::finish() {
  if (!stageId_) {
    return;
  }
  prevContext_.currentSession->end(stageId_);
  TimingBinding::currentContext_ = prevContext_;
  stageId_ = 0;
}

}  // namespace sun::support
