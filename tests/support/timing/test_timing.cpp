/** Verifies timing accounting, isolation, and concurrent context propagation.
 */
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"
#include "support/timing/scoped_native_compilation_unit.h"
#include "support/timing/scoped_timing_job.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_binding.h"
#include "support/timing/timing_record.h"
#include "support/timing/timing_session.h"
#include "support/timing/timing_stage.h"

/** Short name for the centrally defined timing stages. */
namespace TimingStages = sun::support::timing_stages;

/** Keeps timing fixtures local to this translation unit. */
namespace {
using sun::support::ScopedNativeCompilationUnit;
using sun::support::ScopedTimingJob;
using sun::support::TimingBinding;
using sun::support::TimingSession;
using sun::support::TimingStage;

/** Definitions have unique labels and cannot be constructed or copied by
 * callers. */
TEST(Support_Timing, stage_registry_is_complete) {
  using Definition = TimingStages::StageDefinition;
  static_assert(
      !std::is_constructible_v<Definition, std::string_view,
                               TimingStages::Category, std::string_view>);
  static_assert(!std::is_copy_constructible_v<Definition>);
  static_assert(!std::is_move_constructible_v<Definition>);
  const auto definitions = TimingStages::stageDefinitions();
  ASSERT_FALSE(definitions.empty());
  std::set<std::string_view> names;
  std::set<const Definition*> identities;
  for (const auto* definition : definitions) {
    ASSERT_NE(definition, nullptr);
    EXPECT_FALSE(definition->name.empty());
    EXPECT_FALSE(definition->description.empty());
    EXPECT_TRUE(names.insert(definition->name).second);
    EXPECT_TRUE(identities.insert(definition).second);
    EXPECT_FALSE(TimingStages::categoryName(definition->category).empty());
  }
  EXPECT_TRUE(identities.contains(&TimingStages::Parse));
}

/** Overlapping intervals cover wall time once and are clipped to the parent. */
TEST(Support_Timing, interval_union) {
  EXPECT_EQ(
      sun::support::timingCoverage({{-5, 3}, {2, 7}, {4, 8}, {12, 20}}, 0, 15),
      11);
  EXPECT_EQ(sun::support::timingCoverage({}, 0, 15), 0);
}

/** Disabled sessions never establish a collector or create stage records. */
TEST(Support_Timing, disabled_collection) {
  TimingSession session(false, false);
  EXPECT_EQ(TimingBinding::current().currentSession, nullptr);
  {
    TimingStage stage(TimingStages::Parse);
    ScopedNativeCompilationUnit unit(0, 0);
  }
  EXPECT_TRUE(session.records().empty());
}

/** Unit construction records scheduling identity and preserves scope nesting.
 */
TEST(Support_Timing, native_unit_scope_records_identity) {
  TimingSession session(true, false);
  {
    TimingStage parent(TimingStages::ParallelNativeCompilation);
    const auto parentId = TimingBinding::current().currentStageId;
    {
      ScopedNativeCompilationUnit unit(3, 1);
      const auto records = session.records();
      ASSERT_EQ(records.size(), 2u);
      EXPECT_EQ(records.back().stage, &TimingStages::CompileNativeUnit);
      EXPECT_EQ(records.back().parentStageId, parentId);
      EXPECT_EQ(records.back().compilationUnitId, 3);
      EXPECT_EQ(records.back().workerId, 1);
      EXPECT_EQ(records.back().end, -1);
    }
    EXPECT_EQ(TimingBinding::current().currentStageId, parentId);
    EXPECT_GE(session.records().back().end, 0);
  }
  session.finish(0);
}

/** Repeated names retain distinct identities and explicit nesting. */
TEST(Support_Timing, nested_repeated_stages) {
  TimingSession session(true, false);
  {
    TimingStage parent(TimingStages::Parse);
    {
      TimingStage child(TimingStages::Parse);
    }
    {
      TimingStage child(TimingStages::Parse);
    }
  }
  session.finish(0);
  auto records = session.records();
  ASSERT_EQ(records.size(), 3u);
  for (const auto& record : records) {
    EXPECT_EQ(record.stage, &TimingStages::Parse);
  }
  EXPECT_EQ(records[1].parentStageId, records[0].stageId);
  EXPECT_EQ(records[2].parentStageId, records[0].stageId);
  auto report = session.report();
  auto& stages = *report.getArray("stages");
  auto& parent = *stages[0].getAsObject();
  EXPECT_EQ(*parent.getInteger("exclusive_ns"),
            *parent.getInteger("inclusive_ns") -
                *stages[1].getAsObject()->getInteger("inclusive_ns") -
                *stages[2].getAsObject()->getInteger("inclusive_ns"));
}

/** Organizational scopes do not make missing work appear accounted for. */
TEST(Support_Timing, empty_job_is_unaccounted) {
  TimingSession session(true, false);
  {
    ScopedTimingJob job("app",
                        sun::support::TimingSession::OutputKind::Executable,
                        "main.sun", "", false);
    job.succeed();
  }
  session.finish(0);
  auto report = session.report();
  EXPECT_EQ(report.getInteger("unaccounted_ns"),
            report.getInteger("elapsed_ns"));
  auto& job = *report.getArray("jobs")->front().getAsObject();
  EXPECT_EQ(job.getInteger("unaccounted_ns"), job.getInteger("elapsed_ns"));
}

/** Independent products retain their own cache and completion states. */
TEST(Support_Timing, independent_jobs) {
  TimingSession session(true, false);
  {
    ScopedTimingJob job("app",
                        sun::support::TimingSession::OutputKind::Executable,
                        "main.sun", "", true);
    job.recordCacheDecision(TimingSession::CacheStatus::Miss);
    job.succeed(TimingSession::CacheStatus::Hit);
  }
  {
    ScopedTimingJob job("tests", sun::support::TimingSession::OutputKind::Tests,
                        "main.sun", "", false);
  }
  session.finish(1);
  auto report = session.report();
  const auto& jobs = *report.getArray("jobs");
  ASSERT_EQ(jobs.size(), 2u);
  EXPECT_EQ(jobs[0].getAsObject()->getString("outcome"), "success");
  EXPECT_EQ(jobs[0].getAsObject()->getString("cache_status"), "hit");
  EXPECT_EQ(jobs[1].getAsObject()->getString("outcome"), "failed");
  EXPECT_EQ(jobs[1].getAsObject()->getString("optimization"), "O0");
}

/** Changing the output preserves job settings, timing identity, and completion
 * state. */
TEST(Support_Timing, set_output_preserves_job_metadata) {
  TimingSession session(true, false);
  {
    ScopedTimingJob job("app", TimingSession::OutputKind::Executable,
                        "main.sun", "aarch64-linux-gnu", false);
    job.succeed(TimingSession::CacheStatus::Hit);
    const auto before = session.records().front();
    job.setOutput("app_test", TimingSession::OutputKind::Tests);
    const auto after = session.records().front();
    EXPECT_EQ(after.product, "app_test");
    EXPECT_EQ(after.outputKind, TimingSession::OutputKind::Tests);
    EXPECT_EQ(after.entrypoint, before.entrypoint);
    EXPECT_EQ(after.target, before.target);
    EXPECT_EQ(after.optimization, before.optimization);
    EXPECT_EQ(after.cache, before.cache);
    EXPECT_EQ(after.outcome, before.outcome);
    EXPECT_EQ(after.stageId, before.stageId);
    EXPECT_EQ(after.start, before.start);
    EXPECT_EQ(after.end, before.end);
  }
  session.finish(0);
  auto report = session.report();
  const auto& jobs = *report.getArray("jobs");
  ASSERT_EQ(jobs.size(), 1u);
  EXPECT_EQ(jobs.front().getAsObject()->getString("output_kind"), "tests");
  EXPECT_EQ(jobs.front().getAsObject()->getString("compilation_unit"),
            "test_module");
}

/** Success without an explicit decision preserves the previously recorded cache
 * status. */
TEST(Support_Timing, success_preserves_cache_status) {
  TimingSession session(true, false);
  const TimingSession::CacheStatus statuses[] = {
      TimingSession::CacheStatus::Unknown, TimingSession::CacheStatus::Miss,
      TimingSession::CacheStatus::Forced, TimingSession::CacheStatus::Bypassed};
  for (const auto status : statuses) {
    ScopedTimingJob job("app",
                        sun::support::TimingSession::OutputKind::Executable,
                        "main.sun", "", false);
    job.recordCacheDecision(status);
    job.succeed();
  }
  session.finish(0);
  const auto records = session.records();
  ASSERT_EQ(records.size(), std::size(statuses));
  for (size_t index = 0; index < std::size(statuses); ++index) {
    EXPECT_EQ(records[index].cache, statuses[index]);
    EXPECT_EQ(records[index].outcome, "success");
  }
}

/** Every cache decision retains its established JSON spelling. */
TEST(Support_Timing, cache_status_serialization) {
  TimingSession session(true, false);
  const std::pair<TimingSession::CacheStatus, const char*> cases[] = {
      {TimingSession::CacheStatus::Unknown, "unknown"},
      {TimingSession::CacheStatus::Hit, "hit"},
      {TimingSession::CacheStatus::Miss, "miss"},
      {TimingSession::CacheStatus::Forced, "forced"},
      {TimingSession::CacheStatus::Bypassed, "bypassed"},
  };
  for (const auto& [status, label] : cases) {
    ScopedTimingJob job("app",
                        sun::support::TimingSession::OutputKind::Executable,
                        "main.sun", "", false);
    if (status != TimingSession::CacheStatus::Unknown) {
      job.recordCacheDecision(status);
    }
  }
  session.finish(0);
  const auto records = session.records();
  auto report = session.report();
  const auto& jobs = *report.getArray("jobs");
  ASSERT_EQ(jobs.size(), std::size(cases));
  ASSERT_EQ(records.size(), std::size(cases));
  for (size_t index = 0; index < std::size(cases); ++index) {
    EXPECT_EQ(records[index].cache, cases[index].first);
    EXPECT_EQ(jobs[index].getAsObject()->getString("cache_status"),
              cases[index].second);
  }
}

/** Unwinding closes stages and restores context without claiming success. */
TEST(Support_Timing, failed_job_unwinds) {
  TimingSession session(true, false);
  try {
    ScopedTimingJob job("app", sun::support::TimingSession::OutputKind::Object,
                        "main.sun", "", false);
    TimingStage stage(TimingStages::Parse);
    throw std::runtime_error("test failure");
  } catch (const std::runtime_error&) {
  }
  EXPECT_EQ(TimingBinding::current().currentStageId, 0);
  session.finish(1);
  EXPECT_EQ(session.report().getString("outcome"), "failed");
  for (const auto& record : session.records()) {
    EXPECT_GE(record.end, record.start);
  }
}

/** Nested sessions restore the outer session without sharing its records. */
TEST(Support_Timing, session_isolation) {
  TimingSession outer(true, false);
  {
    TimingSession inner(true, false);
    TimingStage stage(TimingStages::Parse);
  }
  {
    TimingStage stage(TimingStages::Lowering);
  }
  ASSERT_EQ(outer.records().size(), 1u);
  EXPECT_EQ(outer.records()[0].stage, &TimingStages::Lowering);
}

/** Workers explicitly inherit their job and parent while maintaining local
 * stacks. */
TEST(Support_Timing, concurrent_collection) {
  TimingSession session(true, false);
  {
    ScopedTimingJob job("app",
                        sun::support::TimingSession::OutputKind::Executable,
                        "main.sun", "", true);
    auto context = TimingBinding::current();
    std::vector<std::thread> workers;
    for (int i = 0; i < 4; ++i) {
      workers.emplace_back(
          /** Records nested work under the captured product. */
          [context] {
            TimingBinding binding(context);
            for (int j = 0; j < 20; ++j) {
              TimingStage parent(TimingStages::CompileInputs);
              TimingStage child(TimingStages::Parse);
            }
          });
    }
    for (auto& worker : workers) {
      worker.join();
    }
    job.succeed();
  }
  session.finish(0);
  auto records = session.records();
  ASSERT_EQ(records.size(), 161u);
  auto jobReport = session.report();
  for (const auto& stage : *jobReport.getArray("stages")) {
    EXPECT_EQ(stage.getAsObject()->getInteger("job_id"),
              records.front().stageId);
  }
  for (const auto& record : records) {
    EXPECT_GE(record.end, record.start);
  }
  auto report = session.report();
  EXPECT_GE(*report.getInteger("unaccounted_ns"), 0);
  EXPECT_LE(*report.getInteger("unaccounted_ns"),
            *report.getInteger("elapsed_ns"));
}

/** Schema version and metadata survive JSON serialization without timing
 * assumptions. */
TEST(Support_Timing, json_schema) {
  TimingSession session(true, false);
  {
    ScopedTimingJob job("quoted\"app",
                        sun::support::TimingSession::OutputKind::Moon,
                        "main.sun", "x86_64-linux-gnu", true);
    TimingStage stage(TimingStages::NativeLinkDriver);
    job.succeed();
  }
  session.finish(0);
  std::string text;
  llvm::raw_string_ostream(text) << llvm::json::Value(session.report());
  auto parsed = llvm::json::parse(text);
  ASSERT_TRUE(static_cast<bool>(parsed));
  auto& report = *parsed->getAsObject();
  EXPECT_EQ(report.getInteger("schema_version"), 1);
  const auto& definition = TimingStages::NativeLinkDriver;
  const auto& stage = *report.getArray("stages")->back().getAsObject();
  EXPECT_EQ(stage.getString("name"), definition.name.data());
  EXPECT_EQ(stage.getString("description"), definition.description.data());
  auto& job = *report.getArray("jobs")->front().getAsObject();
  EXPECT_EQ(job.getString("product"), "quoted\"app");
  EXPECT_EQ(job.getString("compilation_unit"), "moon_module");
  EXPECT_EQ(
      report.getArray("stages")->back().getAsObject()->getString("category"),
      "child_wait");
}

/** Job membership follows the nearest job ancestor and restores outer
 * membership. */
TEST(Support_Timing, derives_nearest_job_from_parents) {
  TimingSession session(true, false);
  TimingStage setup(TimingStages::CommandSetup);
  setup.finish();
  ScopedTimingJob outer("outer", TimingSession::OutputKind::Executable,
                        "main.sun", "", false);
  TimingStage compileStage(TimingStages::CompileInputs);
  ScopedTimingJob inner("inner", TimingSession::OutputKind::Object, "inner.sun",
                        "", false);
  TimingStage parseStage(TimingStages::Parse);
  parseStage.finish();
  inner.finish();
  TimingStage optimizeStage(TimingStages::Optimize);
  optimizeStage.finish();
  compileStage.finish();
  outer.finish();
  session.finish(0);
  auto report = session.report();
  const auto& stages = *report.getArray("stages");
  ASSERT_EQ(stages.size(), 6u);
  const std::vector<int64_t> expectedJobs{0, 2, 2, 4, 4, 2};
  for (size_t i = 0; i < expectedJobs.size(); ++i) {
    EXPECT_EQ(stages[i].getAsObject()->getInteger("job_id"), expectedJobs[i]);
  }
}

/** Overlapping sibling stages contribute their union to parent and job
 * coverage. */
TEST(Support_Timing, overlapping_siblings_report_wall_coverage) {
  TimingSession session(true, false);
  const auto jobId = session.begin(TimingStages::CompilationJob, {&session, 0});
  const auto parentId =
      session.begin(TimingStages::ObjectEmission, {&session, jobId});
  const auto firstId = session.begin(TimingStages::Parse, {&session, parentId});
  const auto secondId =
      session.begin(TimingStages::Lowering, {&session, parentId});
  session.end(firstId);
  session.end(secondId);
  session.end(parentId);
  session.end(jobId);
  session.finish(0);

  const auto records = session.records();
  const auto& first = records.at(firstId - 1);
  const auto& second = records.at(secondId - 1);
  const auto covered = second.end - first.start;
  const auto& parent = records.at(parentId - 1);
  const auto& job = records.at(jobId - 1);
  const auto report = session.report();
  const auto& stages = *report.getArray("stages");
  EXPECT_EQ(stages[parentId - 1].getAsObject()->getInteger("exclusive_ns"),
            parent.end - parent.start - covered);
  EXPECT_EQ(report.getArray("jobs")->front().getAsObject()->getInteger(
                "unaccounted_ns"),
            job.end - job.start - covered);
  EXPECT_EQ(report.getInteger("unaccounted_ns"),
            *report.getInteger("elapsed_ns") - covered);
}

}  // namespace
