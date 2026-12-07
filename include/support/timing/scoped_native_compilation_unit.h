/** Times a native compilation unit and records its scheduling identity. */
#pragma once

#include "support/timing/timing_stage.h"

/** Provides compiler timing collection and scope management. */
namespace sun::support {
/** Times one unit with its unit and worker IDs attached at construction.
 * For example, ScopedNativeCompilationUnit(3, 1) times unit three on worker
 * one.
 */
class ScopedNativeCompilationUnit : public TimingStage {
 public:
  /** Starts a unit scope when this thread has an enabled timing session.
   * @param compilationUnitId Zero-based unit index within the compilation.
   * @param workerId Zero-based worker index within the compilation. */
  ScopedNativeCompilationUnit(unsigned compilationUnitId, unsigned workerId);
};
}  // namespace sun::support
