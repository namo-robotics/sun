/** Owns timing records, accounting, and report output. */
#pragma once

#include <llvm/Support/JSON.h>

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "support/timing/stage_definitions.h"
#include "support/timing/timing_binding.h"

/** Provides compiler timing collection and scope management. */
namespace sun::support {
/** Stores an individual timing invocation and its product metadata. */
struct TimingRecord;

/** A half-open interval of monotonic nanoseconds. */
struct TimingInterval {
  int64_t start, end;
};

/** Returns the total duration covered by the intervals, clipped to [start,
 * end). Overlapping intervals [0, 4) and [2, 6) cover six units, counting
 * overlap once. Disjoint intervals [0, 2) and [4, 6) cover four units; the gap
 * is not counted. These examples assume the clipping boundaries include both
 * intervals.
 * @param intervals Intervals to merge, copied for sorting.
 * @param start Inclusive clipping boundary.
 * @param end Exclusive clipping boundary.
 * @return Covered duration in nanoseconds. */
int64_t timingCoverage(std::vector<TimingInterval> intervals, int64_t start,
                       int64_t end);

/** Owns one command's records; workers must finish before
 * reporting/destruction. For example, create a session at main entry and call
 * finish(exitCode). */
class TimingSession {
 public:
  /** Identifies the artifact produced by a job, or discovery without an
   * artifact. For example, Tests identifies a test binary rather than a
   * production executable. */
  enum class OutputKind { Executable, Object, LLVMIR, Moon, Tests, Entrypoint };

  /** Returns the stable JSON label for an output kind. */
  static std::string_view outputKindName(OutputKind kind);

  /** Describes whether and why a product reused an existing artifact.
   * For example, Hit means the recorded inputs matched the requested build. */
  enum class CacheStatus { Unknown, Hit, Miss, Forced, Bypassed };

  /** Returns the stable JSON label for a cache decision. */
  static std::string_view cacheStatusName(CacheStatus status);

  /** Reads timing environment settings and binds this thread.
   * @param timeStages Enables human and JSON reports from the CLI flag. */
  explicit TimingSession(bool timeStages = false);
  /** Creates an explicitly configured session, also usable without output.
   * @param enabled Whether scopes should collect records.
   * @param human Whether finish prints a human-readable report.
   * @param directory Optional JSON output directory. */
  TimingSession(bool enabled, bool human, std::string directory = {});
  /** Finishes an unfinished session as failed and restores the prior binding.
   */
  ~TimingSession();
  /** Sessions cannot be copied. */
  TimingSession(const TimingSession&) = delete;
  /** Sessions cannot be assigned. */
  TimingSession& operator=(const TimingSession&) = delete;
  /** Stops the command clock and writes reports once; output errors only warn.
   * For example, finish(0) reports a successful command after scopes close.
   * @param exitCode The completed command's exit status. */
  void finish(int exitCode) noexcept;

  /** Returns the absolute JSON directory for child-process inheritance. */
  const std::string& directory() const { return directory_; }

  /** Returns a consistent copy of collected records. */
  std::vector<TimingRecord> records() const;
  /** Produces schema version 1 without writing a file.
   * For example, tests can inspect job outcomes before serializing the object.
   * @return A snapshot containing jobs, stages, and independent wall totals. */
  llvm::json::Object report() const;
  /** Returns nanoseconds since command entry. */
  int64_t now() const;
  /** Starts a record beneath an explicit parent context.
   * For example, a worker can record parsing under its captured product.
   * @param stage Registered operation to measure.
   * @param context Borrowed session and current stage ID for this
   * invocation.
   * @return The new record's session-local identity. */
  int64_t begin(const timing_stages::StageDefinition& stage,
                TimingContext context);
  /** Closes a record. */
  void end(int64_t stageId);
  /** Sets product metadata on a job record.
   * For example, a test binary uses the tests kind and test_module unit.
   * @param jobId Identity of the existing job record.
   * @param product Output path or configured product identity.
   * @param kind Output kind, including entrypoint discovery.
   * @param entrypoint Main source file.
   * @param target Requested target, empty for the host.
   * @param optimize Whether the default optimization pipeline is enabled. */
  void recordJob(int64_t jobId, std::string_view product, OutputKind kind,
                 std::string_view entrypoint, std::string_view target,
                 bool optimize);
  /** Changes only the output identity of an existing job.
   * For example, an entrypoint may resolve to a cached test binary.
   * @param jobId Identity of the existing job record.
   * @param product Output path or discovery identity.
   * @param kind Output kind used to derive the compilation-unit label. */
  void setOutput(int64_t jobId, std::string_view product, OutputKind kind);
  /** Records successful completion and an optional cache decision together.
   * For example, succeed(jobId, CacheStatus::Hit) records successful
   * artifact reuse.
   * @param jobId Identity of the existing job record.
   * @param status Optional cache decision; omission preserves the existing
   * value. */
  void succeed(int64_t jobId, std::optional<CacheStatus> status = std::nullopt);
  /** Records a typed cache decision without closing the job.
   * For example, recordCacheDecision(jobId, CacheStatus::Miss) records the need
   * to rebuild.
   * @param jobId Identity of the existing job record.
   * @param status Cache decision for this product. */
  void recordCacheDecision(int64_t jobId, CacheStatus status);

  /** Records effective parallel backend settings on its container stage.
   * For example, four units can run on two workers.
   * @param stageId Existing container stage identity.
   * @param compilationUnitCount Number of emitted units.
   * @param workerCount Effective worker count after resource limits.
   * @param serializedBytes Total serialized bitcode bytes. */
  void recordNativeCompilation(int64_t stageId, unsigned compilationUnitCount,
                               unsigned workerCount, int64_t serializedBytes);

  /** Labels a unit container with its deterministic unit and scheduling worker.
   * @param stageId Existing unit container stage.
   * @param compilationUnitId Zero-based unit index.
   * @param workerId Zero-based worker index. */
  void recordNativeCompilationUnit(int64_t stageId, unsigned compilationUnitId,
                                   unsigned workerId);

 private:
  /** Returns the compilation-unit label associated with an output kind. */
  static std::string_view compilationUnitName(OutputKind kind);

  bool enabled_, human_, finished_ = false;
  std::string directory_;
  std::chrono::steady_clock::time_point start_;
  int64_t elapsed_ = 0;
  int64_t sequence_ = 0;
  int exitCode_ = 1;
  TimingBinding binding_;
  mutable std::mutex mutex_;
  std::vector<TimingRecord> records_;
};

}  // namespace sun::support
