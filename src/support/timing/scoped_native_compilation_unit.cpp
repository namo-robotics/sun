/** Records native unit identity together with its timing scope. */
#include "support/timing/scoped_native_compilation_unit.h"

#include "support/timing/stage_definitions.h"
#include "support/timing/timing_stage.h"

/** Provides compiler timing collection and scope management. */
namespace sun::support {
ScopedNativeCompilationUnit::ScopedNativeCompilationUnit(
    unsigned compilationUnitId, unsigned workerId)
    : TimingStage(timing_stages::CompileNativeUnit) {
  if (stageId_) {
    prevContext_.currentSession->recordNativeCompilationUnit(
        stageId_, compilationUnitId, workerId);
  }
}
}  // namespace sun::support
