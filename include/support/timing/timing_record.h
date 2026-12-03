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
  int64_t thread = 0;
  int64_t start = 0, end = 0;
  const timing_stages::StageDefinition* stage = &timing_stages::CompilationJob;
  TimingSession::OutputKind outputKind = TimingSession::OutputKind::Executable;
  std::string product, entrypoint, target, optimization;
  TimingSession::CacheStatus cache = TimingSession::CacheStatus::Unknown;
  std::string outcome = "failed";
};

}  // namespace sun::support
