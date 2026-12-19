/** Records compilation product identity, cache status, and completion. */
#include "support/timing/scoped_timing_job.h"

#include <optional>
#include <string_view>

#include "support/timing/stage_definitions.h"
#include "support/timing/timing_session.h"
#include "support/timing/timing_stage.h"

/** Short name for the centrally defined timing stages. */
namespace TimingStages = sun::support::timing_stages;

/** Provides compiler timing collection and scope management. */
namespace sun::support {
ScopedTimingJob::ScopedTimingJob(std::string_view product,
                                 TimingSession::OutputKind kind,
                                 std::string_view entrypoint,
                                 std::string_view target, bool optimize)
    : TimingStage(TimingStages::CompilationJob) {
  if (stageId_) {
    prevContext_.currentSession->recordJob(stageId_, product, kind, entrypoint,
                                           target, optimize);
  }
}

void ScopedTimingJob::setOutput(std::string_view product,
                                TimingSession::OutputKind kind) {
  if (stageId_) {
    prevContext_.currentSession->setOutput(stageId_, product, kind);
  }
}

void ScopedTimingJob::succeed(
    std::optional<TimingSession::CacheStatus> status) {
  if (stageId_) {
    prevContext_.currentSession->succeed(stageId_, status);
  }
}

void ScopedTimingJob::recordCacheDecision(TimingSession::CacheStatus status) {
  if (stageId_) {
    prevContext_.currentSession->recordCacheDecision(stageId_, status);
  }
}
}  // namespace sun::support
