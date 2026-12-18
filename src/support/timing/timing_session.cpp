/** Collects compilation timing without sharing mutable scope stacks. */
#include "support/timing/timing_session.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/FormatVariadic.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/Process.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "support/terminal.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_binding.h"
#include "support/timing/timing_record.h"

/** Provides compiler diagnostics and instrumentation. */
namespace sun::support {
using timing_stages::Category;
using timing_stages::categoryName;

/** Keeps thread context and output helpers private. */
namespace {
std::atomic<int64_t> nextThread{1};
std::atomic<int64_t> nextSession{1};
thread_local const int64_t threadIdentity = nextThread.fetch_add(1);

/** Returns the override or the default directory when timing is requested.
 * @param timeStages Whether the CLI explicitly requested timing reports.
 * @return The report directory, or empty when timing is disabled. */
std::string reportDirectory(bool timeStages) {
  const char* value = std::getenv("SUN_TIMINGS_DIR");
  if (value && *value) {
    return value;
  }
  return timeStages || value || std::getenv("SUN_TIMINGS") ? ".sun/timings"
                                                           : "";
}
}  // namespace

std::string_view TimingSession::cacheStatusName(CacheStatus status) {
  static constexpr std::array names{
      std::string_view("unknown"), std::string_view("hit"),
      std::string_view("miss"), std::string_view("forced"),
      std::string_view("bypassed")};
  return names.at(static_cast<size_t>(status));
}

std::string_view TimingSession::outputKindName(OutputKind kind) {
  static constexpr std::array names{
      std::string_view("executable"), std::string_view("object"),
      std::string_view("llvm-ir"),    std::string_view("moon"),
      std::string_view("tests"),      std::string_view("entrypoint")};
  return names.at(static_cast<size_t>(kind));
}

std::string_view TimingSession::compilationUnitName(OutputKind kind) {
  return kind == OutputKind::Entrypoint ? ""
         : kind == OutputKind::Tests    ? "test_module"
         : kind == OutputKind::Moon     ? "moon_module"
                                        : "main_module";
}

int64_t timingCoverage(std::vector<TimingInterval> intervals, int64_t start,
                       int64_t end) {
  std::sort(intervals.begin(), intervals.end(),
            /** Orders intervals by their beginning. */
            [](auto a, auto b) { return a.start < b.start; });
  int64_t covered = 0, cursor = start;
  for (auto interval : intervals) {
    auto left = std::max(cursor, interval.start);
    auto right = std::min(end, interval.end);
    if (right > left) {
      covered += right - left;
      cursor = right;
    }
  }
  return covered;
}

TimingSession::TimingSession(bool timeStages)
    : TimingSession(timeStages || std::getenv("SUN_TIMINGS") != nullptr ||
                        std::getenv("SUN_TIMINGS_DIR") != nullptr,
                    timeStages || std::getenv("SUN_TIMINGS") != nullptr,
                    reportDirectory(timeStages)) {}

TimingSession::TimingSession(bool enabled, bool human, std::string directory)
    : enabled_(enabled),
      human_(human),
      directory_(std::move(directory)),
      start_(enabled ? std::chrono::steady_clock::now()
                     : std::chrono::steady_clock::time_point{}),
      binding_({enabled ? this : nullptr, 0}) {
  if (enabled_) {
    sequence_ = nextSession.fetch_add(1);
  }
  if (!directory_.empty()) {
    std::error_code error;
    auto absolute = std::filesystem::absolute(directory_, error);
    if (!error) {
      directory_ = absolute.string();
    }
  }
}

TimingSession::~TimingSession() { finish(1); }

int64_t TimingSession::now() const {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now() - start_)
      .count();
}

int64_t TimingSession::begin(const timing_stages::StageDefinition& stage,
                             TimingContext context) {
  const auto start = now();
  std::lock_guard lock(mutex_);
  TimingRecord record;
  record.stageId = static_cast<int64_t>(records_.size()) + 1;
  record.parentStageId = context.currentStageId;
  record.thread = threadIdentity;
  record.start = start;
  record.end = -1;
  record.stage = &stage;
  records_.push_back(std::move(record));
  return records_.back().stageId;
}

void TimingSession::end(int64_t stageId) {
  const auto end = now();
  std::lock_guard lock(mutex_);
  records_.at(stageId - 1).end = end;
}

void TimingSession::recordJob(int64_t jobId, std::string_view product,
                              OutputKind kind, std::string_view entrypoint,
                              std::string_view target, bool optimize) {
  std::lock_guard lock(mutex_);
  auto& record = records_.at(jobId - 1);
  record.product = product;
  record.outputKind = kind;
  record.entrypoint = entrypoint;
  record.target = llvm::Triple::normalize(
      target.empty() ? llvm::sys::getDefaultTargetTriple()
                     : std::string(target));
  record.optimization = optimize ? "default" : "O0";
}

void TimingSession::setOutput(int64_t jobId, std::string_view product,
                              OutputKind kind) {
  std::lock_guard lock(mutex_);
  auto& record = records_.at(jobId - 1);
  record.product = product;
  record.outputKind = kind;
}

void TimingSession::succeed(int64_t jobId, std::optional<CacheStatus> status) {
  std::lock_guard lock(mutex_);
  auto& record = records_.at(jobId - 1);
  if (status) {
    record.cache = *status;
  }
  record.outcome = "success";
}

void TimingSession::recordCacheDecision(int64_t jobId, CacheStatus status) {
  std::lock_guard lock(mutex_);
  records_.at(jobId - 1).cache = status;
}

void TimingSession::recordNativeCompilation(int64_t stageId,
                                            unsigned compilationUnitCount,
                                            unsigned workerCount,
                                            int64_t serializedBytes) {
  std::lock_guard lock(mutex_);
  auto& record = records_.at(stageId - 1);
  record.compilationUnitCount = compilationUnitCount;
  record.workerCount = workerCount;
  record.serializedBytes = serializedBytes;
}

void TimingSession::recordNativeCompilationUnit(int64_t stageId,
                                                unsigned compilationUnitId,
                                                unsigned workerId) {
  std::lock_guard lock(mutex_);
  auto& record = records_.at(stageId - 1);
  record.compilationUnitId = compilationUnitId;
  record.workerId = workerId;
}

std::vector<TimingRecord> TimingSession::records() const {
  std::lock_guard lock(mutex_);
  return records_;
}

llvm::json::Object TimingSession::report() const {
  const auto entries = records();
  const auto total = finished_ ? elapsed_ : (enabled_ ? now() : 0);
  std::vector<int64_t> enclosingJobs(entries.size() + 1, 0);
  std::vector<std::vector<TimingInterval>> children(entries.size() + 1);
  std::vector<std::vector<TimingInterval>> jobWork(entries.size() + 1);
  std::vector<TimingInterval> work;
  work.reserve(entries.size());

  // Parents precede children, so each stage inherits its parent's resolved job.
  // Group intervals once instead of searching every record for each stage.
  for (const auto& entry : entries) {
    const auto category = entry.stage->category;
    const auto jobId = category == Category::Job
                           ? entry.stageId
                           : enclosingJobs.at(entry.parentStageId);
    enclosingJobs.at(entry.stageId) = jobId;
    const TimingInterval interval{entry.start,
                                  entry.end < 0 ? total : entry.end};
    if (entry.parentStageId) {
      children.at(entry.parentStageId).push_back(interval);
    }
    if (category != Category::Job && category != Category::Container) {
      work.push_back(interval);
      if (jobId) {
        jobWork.at(jobId).push_back(interval);
      }
    }
  }

  llvm::json::Array stages, jobs;
  stages.reserve(entries.size());
  for (const auto& entry : entries) {
    const auto& definition = *entry.stage;
    const auto end = entry.end < 0 ? total : entry.end;
    const auto inclusive = end - entry.start;
    stages.push_back(llvm::json::Object{
        {"id", entry.stageId},
        {"parent_id", entry.parentStageId},
        {"job_id", enclosingJobs.at(entry.stageId)},
        {"thread_id", entry.thread},
        {"name", llvm::StringRef(definition.name)},
        {"category", llvm::StringRef(categoryName(definition.category))},
        {"description", llvm::StringRef(definition.description)},
        {"start_ns", entry.start},
        {"inclusive_ns", inclusive},
        {"exclusive_ns",
         inclusive - timingCoverage(std::move(children.at(entry.stageId)),
                                    entry.start, end)}});
    if (entry.compilationUnitId >= 0) {
      auto& details = *stages.back().getAsObject();
      details["codegen_unit_id"] = entry.compilationUnitId;
      details["codegen_worker_id"] = entry.workerId;
    }
    if (entry.compilationUnitCount) {
      auto& details = *stages.back().getAsObject();
      details["codegen_units"] = entry.compilationUnitCount;
      details["codegen_workers"] = entry.workerCount;
      details["serialized_bytes"] = entry.serializedBytes;
    }
    if (definition.category == Category::Job) {
      jobs.push_back(llvm::json::Object{
          {"id", entry.stageId},
          {"product", entry.product},
          {"output_kind", llvm::StringRef(outputKindName(entry.outputKind))},
          {"entrypoint", entry.entrypoint},
          {"compilation_unit",
           llvm::StringRef(compilationUnitName(entry.outputKind))},
          {"target", entry.target},
          {"optimization", entry.optimization},
          {"cache_status", llvm::StringRef(cacheStatusName(entry.cache))},
          {"outcome", entry.outcome},
          {"elapsed_ns", inclusive},
          {"unaccounted_ns",
           inclusive - timingCoverage(std::move(jobWork.at(entry.stageId)),
                                      entry.start, end)}});
    }
  }
  return llvm::json::Object{
      {"schema_version", 1},
      {"session_id", std::to_string(llvm::sys::Process::getProcessId()) + "-" +
                         std::to_string(start_.time_since_epoch().count()) +
                         "-" + std::to_string(sequence_)},
      {"process_id", static_cast<int64_t>(llvm::sys::Process::getProcessId())},
      {"exit_code", exitCode_},
      {"outcome", exitCode_ == 0 ? "success" : "failed"},
      {"elapsed_ns", total},
      {"unaccounted_ns", total - timingCoverage(std::move(work), 0, total)},
      {"jobs", std::move(jobs)},
      {"stages", std::move(stages)}};
}

void TimingSession::finish(int exitCode) noexcept {
  if (finished_) {
    return;
  }
  elapsed_ = enabled_ ? now() : 0;
  exitCode_ = exitCode;
  finished_ = true;
  if (!enabled_) {
    return;
  }
  try {
    auto document = report();
    if (human_) {
      std::map<std::string, std::pair<int64_t, int64_t>> totals;
      for (const auto& value : *document.getArray("stages")) {
        const auto& stage = *value.getAsObject();
        if (stage.getString("category") ==
                llvm::StringRef(categoryName(Category::Job)) ||
            stage.getString("category") ==
                llvm::StringRef(categoryName(Category::Container))) {
          continue;
        }
        auto& sum = totals[stage.getString("name")->str()];
        sum.first += *stage.getInteger("inclusive_ns");
        sum.second += *stage.getInteger("exclusive_ns");
      }
      std::vector<std::pair<std::string, std::pair<int64_t, int64_t>>> ranked(
          totals.begin(), totals.end());
      std::sort(
          ranked.begin(), ranked.end(),
          /** Lists the slowest inclusive times first, breaking ties by name. */
          [](const auto& left, const auto& right) {
            return left.second.first != right.second.first
                       ? left.second.first > right.second.first
                       : left.first < right.first;
          });
      size_t nameWidth = std::string_view("unaccounted").size();
      for (const auto& [name, durations] : ranked) {
        nameWidth = std::max(nameWidth, name.size());
      }
      llvm::errs() << messagePrefix("info", llvm::errs())
                   << "Stage timings (inclusive / exclusive, seconds)\n";
      for (const auto& [name, durations] : ranked) {
        llvm::errs() << "  " << name
                     << std::string(nameWidth - name.size(), ' ')
                     << llvm::formatv(": {0:F6} / {1:F6} s\n",
                                      durations.first / 1e9,
                                      durations.second / 1e9);
      }
      llvm::errs() << "  total" << std::string(nameWidth - 5, ' ')
                   << llvm::formatv(": {0:F6} s\n", elapsed_ / 1e9)
                   << "  unaccounted" << std::string(nameWidth - 11, ' ')
                   << llvm::formatv(
                          ": {0:F6} s\n",
                          *document.getInteger("unaccounted_ns") / 1e9);
    }
    if (!directory_.empty()) {
      std::filesystem::create_directories(directory_);
      llvm::SmallString<256> path;
      int fd;
      auto error = llvm::sys::fs::createUniqueFile(
          directory_ + "/sun-timings-" +
              document.getString("session_id")->str() + "-%%%%%%.tmp",
          fd, path);
      if (error) {
        throw std::system_error(error);
      }
      llvm::raw_fd_ostream output(fd, true);
      output << llvm::formatv("{0:2}\n",
                              llvm::json::Value(std::move(document)));
      output.close();
      if (output.has_error()) {
        auto failure = output.error();
        output.clear_error();
        llvm::sys::fs::remove(path);
        throw std::system_error(failure);
      }
      auto destination = std::filesystem::path(path.str().str());
      destination.replace_extension("json");
      error = llvm::sys::fs::rename(path, destination.string());
      if (error) {
        llvm::sys::fs::remove(path);
        throw std::system_error(error);
      }
    }
  } catch (const std::exception& error) {
    llvm::errs() << "warning: could not report compiler timings: "
                 << error.what() << '\n';
  } catch (...) {
    llvm::errs() << "warning: could not report compiler timings\n";
  }
}

}  // namespace sun::support
