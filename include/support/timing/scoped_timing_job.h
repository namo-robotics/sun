/** Groups timing stages and metadata for one compilation product. */
#pragma once

#include <optional>

#include "support/timing/timing_stage.h"

/** Provides compiler timing collection and scope management. */
namespace sun::support {
/** Groups a product's stages, defaulting to failed until success is explicit.
 * For example, succeed(TimingSession::CacheStatus::Hit) records successful
 * reuse. */
class ScopedTimingJob : public TimingStage {
 public:
  /** Records product settings only when timing is enabled.
   * For example, a test binary uses OutputKind::Tests and its output path as
   * product.
   * @param product Output path or configured product identity.
   * @param kind Artifact kind or entrypoint discovery.
   * @param entrypoint Main source file.
   * @param target Requested target, empty for the host.
   * @param optimize Whether the default optimization pipeline is enabled. */
  ScopedTimingJob(std::string_view product, TimingSession::OutputKind kind,
                  std::string_view entrypoint, std::string_view target,
                  bool optimize);
  /** Updates the output identity while preserving the original compilation
   * settings. For example, setOutput(path, TimingSession::OutputKind::Tests)
   * identifies a test binary and derives its compilation-unit label.
   * @param product Output path or discovery identity.
   * @param kind Artifact kind or entrypoint discovery. */
  void setOutput(std::string_view product, TimingSession::OutputKind kind);
  /** Marks successful completion; destruction still includes cleanup time.
   * For example, succeed(TimingSession::CacheStatus::Hit) records artifact
   * reuse.
   * @param status Optional cache decision; omission preserves the existing
   * value. */
  void succeed(std::optional<TimingSession::CacheStatus> status = std::nullopt);
  /** Records a cache decision before compilation, retaining it on failure. */
  void recordCacheDecision(TimingSession::CacheStatus status);
};
}  // namespace sun::support
