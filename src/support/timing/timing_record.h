/** Defines a recorded timing invocation and its compilation metadata. */
#pragma once

#include <cstdint>
#include <string>

#include "support/timing/timing_session.h"

/** Provides compiler timing collection and scope management. */
namespace sun::support {
/** A completed or active scope, with offsets relative to its session clock.
 * For example, two parse calls have separate records even with the same name.
 */
struct TimingRecord {
  /** Identity of this stage invocation, unique within its session. */
  int64_t stageId = 0;
  /** Immediate enclosing stage invocation; zero means no parent. */
  int64_t parentStageId = 0;
  /** Process-local timing identifier of the thread that began this stage. */
  int64_t thread = 0;
  /** Start time in nanoseconds since the session began. */
  int64_t start = 0;
  /** End time in nanoseconds since the session began; -1 while active. */
  int64_t end = 0;
  /** Shared definition supplying this stage's name, category, and description.
   */
  const timing_stages::StageDefinition* stage = &timing_stages::CompilationJob;
  /** Kind of artifact produced by a job record, such as an executable or Moon
   * library. */
  TimingSession::OutputKind outputKind = TimingSession::OutputKind::Executable;
  /** Job output path or configured product identity; empty until recorded. */
  std::string product;
  /** Job's main source file; empty until recorded. */
  std::string entrypoint;
  /** Normalized LLVM target triple for the job; empty until recorded. */
  std::string target;
  /** Job optimization profile: "default" or "O0"; empty until recorded. */
  std::string optimization;
  /** Job's artifact-cache decision; Unknown until recorded. */
  TimingSession::CacheStatus cache = TimingSession::CacheStatus::Unknown;
  /** Job result; remains "failed" until successful completion is recorded. */
  std::string outcome = "failed";
  /** Number of units in a native compilation stage; zero when not recorded. */
  unsigned compilationUnitCount = 0;
  /** Number of workers scheduled for those units; zero when not recorded. */
  unsigned workerCount = 0;
  /** Total serialized unit-input bytes used for scheduling; zero when not
   * recorded. */
  int64_t serializedBytes = 0;
  /** Zero-based unit index within its native compilation; -1 when not recorded.
   */
  int64_t compilationUnitId = -1;
  /** Zero-based worker index within its native compilation; -1 when not
   * recorded. */
  int64_t workerId = -1;
};

}  // namespace sun::support
