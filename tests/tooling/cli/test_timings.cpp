/** Exercises timing reports through actual compiler processes and artifacts. */
#include <gtest/gtest.h>
#include <stdlib.h>
#include <sys/wait.h>  // IWYU pragma: keep
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "driver/compiler.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"

/** Owns source and report files for one compiler invocation scenario. */
class Tooling_Cli_Timings : public testing::Test {
 protected:
  std::filesystem::path root;

  /** Creates isolated inputs under the workspace temporary directory. */
  void SetUp() override {
    root = std::filesystem::current_path() / "tmp" / "timing-tests" /
           (std::string(
                testing::UnitTest::GetInstance()->current_test_info()->name()) +
            "-" + std::to_string(getpid()));
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    write("main.sun", R"(
      /** Returns a successful status. */
      function main() i32 {
        return 0;
      }
    )");
  }

  /** Removes this test's artifacts. */
  void TearDown() override { std::filesystem::remove_all(root); }

  /** Writes a fixture relative to the test directory. */
  void write(const std::string& path, const std::string& text) {
    std::filesystem::create_directories((root / path).parent_path());
    std::ofstream(root / path) << text;
  }

  /** Reads a complete fixture or captured diagnostic stream. */
  std::string read(const std::string& path) {
    std::ifstream input(root / path);
    std::ostringstream result;
    result << input.rdbuf();
    return result.str();
  }

  /**
   * Runs the compiler on a fixture and captures stdout and stderr separately.
   * For example, execSun("main.sun", "--emit-obj") compiles that fixture.
   * @param source Input filename relative to this test's temporary directory.
   * @param flags Command-line options passed to the compiler.
   * @param timing Whether to write JSON reports to the reports directory.
   * @param human Whether to request human-readable timings with --time.
   * @param defaultDirectory Whether to run from the fixture directory.
   * @return The compiler's exit code, or -1 if it did not exit normally.
   */
  int execSun(const std::string& source, const std::string& flags,
              bool timing = true, bool human = false,
              bool defaultDirectory = false) {
    const auto quote = sun::driver::shellQuote;
    std::string command = "env ";
    if (defaultDirectory) {
      command += "-C " + quote(root.string()) + " ";
    }
    command += "-u SUN_TIMINGS -u SUN_TIMINGS_DIR ";
    if (timing) {
      command += "SUN_TIMINGS_DIR=" +
                 quote(std::filesystem::relative(root / "reports").string()) +
                 " ";
    }
    command += quote((std::filesystem::current_path() / "build/sun").string());
    if (human) {
      command += " --time";
    }
    command += " " + flags + " " + quote((root / source).string());
    if (source != "sun-config.json" && !flags.empty()) {
      command += " -o " + quote((root / "output").string());
    }
    command += " >" + quote((root / "stdout").string()) + " 2>" +
               quote((root / "stderr").string());
    auto status = std::system(command.c_str());
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }

  /** Reads all completed JSON reports, rejecting malformed output. */
  std::vector<llvm::json::Object> reports() {
    std::vector<llvm::json::Object> result;
    for (const auto& file :
         std::filesystem::directory_iterator(root / "reports")) {
      EXPECT_EQ(file.path().extension(), ".json");
      auto parsed =
          llvm::json::parse(read("reports/" + file.path().filename().string()));
      if (!parsed) {
        ADD_FAILURE() << llvm::toString(parsed.takeError());
        continue;
      }
      if (auto* object = parsed->getAsObject()) {
        result.push_back(std::move(*object));
      } else {
        ADD_FAILURE() << "Report is not an object";
      }
    }
    return result;
  }
};

/** A clean executable reports backend work without contaminating stdout. */
TEST_F(Tooling_Cli_Timings, executable_backend) {
  ASSERT_EQ(execSun("main.sun", "-c --no-test -O0 --dynamic"), 0)
      << read("stderr");
  auto documents = reports();
  ASSERT_EQ(documents.size(), 1u);
  auto& report = documents.front();
  EXPECT_EQ(report.getInteger("schema_version"), 1);
  EXPECT_EQ(report.getString("outcome"), "success");
  EXPECT_EQ(read("stdout").find("schema_version"), std::string::npos);
  EXPECT_EQ(read("stdout").find("Stage timings"), std::string::npos);
  std::set<std::string> names;
  std::set<int64_t> units;
  int64_t effectiveUnits = 0;
  for (const auto& value : *report.getArray("stages")) {
    auto& stage = *value.getAsObject();
    names.insert(stage.getString("name")->str());
    if (auto count = stage.getInteger("codegen_units")) {
      effectiveUnits = *count;
      EXPECT_GT(effectiveUnits, 0);
      EXPECT_GT(*stage.getInteger("codegen_workers"), 0);
      EXPECT_LE(*stage.getInteger("codegen_workers"), effectiveUnits);
      EXPECT_GT(*stage.getInteger("serialized_bytes"), 0);
    }
    if (auto unit = stage.getInteger("codegen_unit_id")) {
      units.insert(*unit);
      EXPECT_GE(*stage.getInteger("codegen_worker_id"), 0);
    }
    EXPECT_GE(*stage.getInteger("exclusive_ns"), 0);
  }
  EXPECT_GT(effectiveUnits, 0);
  EXPECT_EQ(units.size(), effectiveUnits);
  for (const auto* name :
       {"machine code generation", "object file flush", "object file reading",
        "exception source indexing", "object file rewriting",
        "native linker execution", "compiler cleanup", "semantic analysis",
        "semantic import Moon libraries", "semantic register declarations",
        "semantic bind using statements", "semantic merge partial classes",
        "semantic collect declarations", "semantic evaluate constants",
        "semantic check library assertions", "semantic analyze bodies",
        "semantic analyze specialization bodies",
        "semantic evaluate global initializers", "semantic publish program"}) {
    EXPECT_TRUE(names.contains(name)) << name;
  }
}

/** Profiling settings do not invalidate cached output or rewrite its contents.
 */
TEST_F(Tooling_Cli_Timings, cache_reuse_across_settings) {
  ASSERT_EQ(execSun("main.sun", "--emit-obj", false), 0) << read("stderr");
  auto before = read("output");
  auto modified = std::filesystem::last_write_time(root / "output");
  ASSERT_EQ(execSun("main.sun", "--emit-obj"), 0) << read("stderr");
  auto documents = reports();
  ASSERT_EQ(documents.size(), 1u);
  auto& job = *documents.front().getArray("jobs")->front().getAsObject();
  EXPECT_EQ(job.getString("cache_status"), "hit");
  EXPECT_EQ(read("output"), before);
  EXPECT_EQ(std::filesystem::last_write_time(root / "output"), modified);
  ASSERT_EQ(execSun("main.sun", "--emit-obj", false), 0) << read("stderr");
  EXPECT_EQ(std::filesystem::last_write_time(root / "output"), modified);
}

/** Forced clean outputs match with timing enabled and disabled. */
TEST_F(Tooling_Cli_Timings, object_content_unchanged) {
  ASSERT_EQ(execSun("main.sun", "--emit-obj --force-rebuild", false), 0)
      << read("stderr");
  auto before = read("output");
  ASSERT_EQ(execSun("main.sun", "--emit-obj --force-rebuild"), 0)
      << read("stderr");
  EXPECT_EQ(read("output"), before);
  auto documents = reports();
  EXPECT_EQ(
      documents.front().getArray("jobs")->front().getAsObject()->getString(
          "cache_status"),
      "forced");
}

/** Libraries have their own job identity and can reuse a previous bundle. */
TEST_F(Tooling_Cli_Timings, moon_output) {
  write("main.sun", R"(
    /** Exports a fixture. */
    public module fixture {
      /** Returns a value. */
      public function value() i32 {
        return 7;
      }
    }
  )");
  ASSERT_EQ(execSun("main.sun", "--emit-moon"), 0) << read("stderr");
  ASSERT_EQ(execSun("main.sun", "--emit-moon"), 0) << read("stderr");
  auto documents = reports();
  ASSERT_EQ(documents.size(), 2u);
  std::set<std::string> states;
  for (auto& report : documents) {
    auto& job = *report.getArray("jobs")->front().getAsObject();
    EXPECT_EQ(job.getString("compilation_unit"), "moon_module");
    states.insert(job.getString("cache_status")->str());
  }
  EXPECT_EQ(states, (std::set<std::string>{"miss", "hit"}));
}

/** Failed semantic analysis emits a completed report with a failed job. */
TEST_F(Tooling_Cli_Timings, failed_compilation) {
  write("main.sun", R"(
    /** References a missing value. */
    function main() i32 {
      return missing;
    }
  )");
  EXPECT_NE(execSun("main.sun", "-c --no-test"), 0);
  auto documents = reports();
  ASSERT_EQ(documents.size(), 1u);
  EXPECT_EQ(documents.front().getString("outcome"), "failed");
  EXPECT_EQ(
      documents.front().getArray("jobs")->front().getAsObject()->getString(
          "outcome"),
      "failed");
}

/** Native-link errors retain backend and child-wait timing information. */
TEST_F(Tooling_Cli_Timings, failed_link) {
  write("main.sun", R"(
    /** Declares an unavailable native function. */
    extern "C" function missing() i32;

    /** Calls the unavailable function. */
    function main() i32 {
      return unsafe { missing(); };
    }
  )");
  EXPECT_NE(execSun("main.sun", "-c --no-test --dynamic"), 0);
  auto documents = reports();
  ASSERT_EQ(documents.size(), 1u);
  EXPECT_EQ(documents.front().getString("outcome"), "failed");
  bool waited = false;
  for (const auto& value : *documents.front().getArray("stages")) {
    waited |=
        value.getAsObject()->getString("name") == "native linker execution";
  }
  EXPECT_TRUE(waited);
}

/** Output failures warn but do not change successful compilation. */
TEST_F(Tooling_Cli_Timings, report_failure_is_nonfatal) {
  write("reports", "not a directory");
  ASSERT_EQ(execSun("main.sun", "--emit-obj"), 0) << read("stderr");
  EXPECT_NE(read("stderr").find("could not report compiler timings"),
            std::string::npos);
}

/** Production and test outputs receive separate successful job records. */
TEST_F(Tooling_Cli_Timings, production_and_tests) {
  write("main.sun", R"(
    using std;

    /** Returns success. */
    function main() i32 {
      return 0;
    }

    /** Checks a fixture value. */
    test_function value() {
      std.test.assert_eq(1, 1);
    }
  )");
  ASSERT_EQ(execSun("main.sun", "-c --dynamic -O0 --moon build/stdlib.moon"), 0)
      << read("stderr");
  auto documents = reports();
  ASSERT_EQ(documents.size(), 1u);
  auto& jobs = *documents.front().getArray("jobs");
  ASSERT_EQ(jobs.size(), 2u);
  EXPECT_EQ(jobs[0].getAsObject()->getString("output_kind"), "executable");
  EXPECT_EQ(jobs[1].getAsObject()->getString("output_kind"), "tests");
  for (const auto& job : jobs) {
    EXPECT_EQ(job.getAsObject()->getString("outcome"), "success");
  }
}

/** Custom build children write distinct reports into the inherited directory.
 */
TEST_F(Tooling_Cli_Timings, custom_build_children) {
  write("sun-config.json", R"({
    "root": true,
    "package_id": "timing/fixture",
    "entrypoints": [{
      "name": "fixture",
      "path": "main.sun",
      "export": true,
      "build": ["scripts/compile.sh"]
    }]
  })");
  write("scripts/compile.sh", R"(#!/bin/sh
# Compiles the prepared custom build context.
set -eu
"$SUN_EXECUTABLE" build-compile --dynamic
)");
  std::filesystem::permissions(root / "scripts/compile.sh",
                               std::filesystem::perms::owner_all);
  ASSERT_EQ(execSun("sun-config.json", "build --no-test --config", true, true),
            0)
      << read("stderr");
  auto documents = reports();
  ASSERT_GE(documents.size(), 2u);
  bool childJob = false, scriptWait = false;
  for (const auto& report : documents) {
    EXPECT_EQ(report.getString("outcome"), "success");
    childJob |= !report.getArray("jobs")->empty();
    for (const auto& stage : *report.getArray("stages")) {
      scriptWait |=
          stage.getAsObject()->getString("name") == "custom build script";
    }
  }
  EXPECT_TRUE(childJob);
  EXPECT_TRUE(scriptWait);
}

/** Human reporting remains on stderr and LLVM output remains unchanged. */
TEST_F(Tooling_Cli_Timings, human_and_llvm_output) {
  ASSERT_EQ(execSun("main.sun", "--emit-llvm --force-rebuild", false), 0)
      << read("stderr");
  auto before = read("output");
  auto stdoutBefore = read("stdout");
  ASSERT_EQ(execSun("main.sun", "--emit-llvm --force-rebuild", true, true), 0)
      << read("stderr");
  EXPECT_EQ(read("output"), before);
  EXPECT_EQ(read("stdout"), stdoutBefore);
  EXPECT_NE(read("stderr").find("Stage timings"), std::string::npos);
}

/** A test-only source is identified as discovery followed by a test product. */
TEST_F(Tooling_Cli_Timings, test_only_output) {
  write("main.sun", R"(
    using std;

    /** Checks a fixture value. */
    test_function value() {
      std.test.assert_eq(1, 1);
    }
  )");
  ASSERT_EQ(execSun("main.sun", "-c --dynamic -O0 --moon build/stdlib.moon"), 0)
      << read("stderr");
  auto documents = reports();
  ASSERT_EQ(documents.size(), 1u);
  auto& jobs = *documents.front().getArray("jobs");
  ASSERT_EQ(jobs.size(), 2u);
  EXPECT_EQ(jobs[0].getAsObject()->getString("output_kind"), "entrypoint");
  EXPECT_EQ(jobs[1].getAsObject()->getString("output_kind"), "tests");
}

/** Existing JIT compilation stages remain visible in the command report. */
TEST_F(Tooling_Cli_Timings, jit_stage_compatibility) {
  ASSERT_EQ(execSun("main.sun", "", true, true), 0) << read("stderr");
  EXPECT_NE(read("stderr").find("just-in-time compilation"), std::string::npos);
}

/** Timing remains opt-in and writes to the default directory when requested. */
TEST_F(Tooling_Cli_Timings, default_report_directory) {
  ASSERT_EQ(execSun("main.sun", "--emit-obj", false, false, true), 0)
      << read("stderr");
  EXPECT_FALSE(std::filesystem::exists(root / ".sun/timings"));
  ASSERT_EQ(execSun("main.sun", "--emit-obj", false, true, true), 0)
      << read("stderr");
  ASSERT_TRUE(std::filesystem::is_directory(root / ".sun/timings"));
  size_t count = 0;
  for (const auto& file :
       std::filesystem::directory_iterator(root / ".sun/timings")) {
    EXPECT_EQ(file.path().extension(), ".json");
    ++count;
  }
  EXPECT_EQ(count, 1u);
}

/** Human durations use decimal seconds and descending inclusive time. */
TEST_F(Tooling_Cli_Timings, human_seconds_sorted_by_duration) {
  ASSERT_EQ(execSun("main.sun", "--emit-llvm", true, true), 0)
      << read("stderr");
  std::istringstream output(read("stderr"));
  const std::regex stageLine(
      R"(^  (.+): ([0-9]+\.[0-9]{6}) / ([0-9]+\.[0-9]{6}) s$)");
  const std::regex totalLine(R"(^  total *: ([0-9]+\.[0-9]{6}) s$)");
  double previous = std::numeric_limits<double>::infinity();
  size_t stageCount = 0;
  bool foundTotal = false;
  const auto documents = reports();
  ASSERT_EQ(documents.size(), 1u);
  for (std::string line; std::getline(output, line);) {
    std::smatch match;
    if (std::regex_match(line, match, stageLine)) {
      const auto inclusive = std::stod(match[2]);
      EXPECT_LE(inclusive, previous);
      previous = inclusive;
      ++stageCount;
    } else if (std::regex_match(line, match, totalLine)) {
      foundTotal = true;
      EXPECT_NEAR(std::stod(match[1]),
                  *documents.front().getInteger("elapsed_ns") / 1e9,
                  0.00000051);
    }
  }
  EXPECT_GT(stageCount, 0u);
  EXPECT_TRUE(foundTotal);
}
