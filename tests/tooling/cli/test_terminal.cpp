/** Regression coverage for terminal messages and strict static linking. */
#include <gtest/gtest.h>
#include <gtest/internal/gtest-port.h>
#include <stdlib.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

#include "driver/compiler.h"
#include "driver/exception_runtime.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"
#include "support/display_path.h"
#include "support/error.h"
#include "support/terminal.h"
#include "support/terminal_format.h"

/** Keeps process-environment fixtures local to these tests. */
namespace {

/** Flushes LLVM output before redirecting stdout for an isolated assertion. */
void captureStdout() {
  llvm::outs().flush();
  testing::internal::CaptureStdout();
}

/** Restores an environment variable after a test changes it. */
class ScopedEnvironment {
 public:
  /** Saves the existing value and installs or removes the test value. */
  ScopedEnvironment(const char* name, const char* value) : name_(name) {
    if (const char* old = std::getenv(name)) {
      old_ = old;
    }
    if (value) {
      setenv(name, value, 1);
    } else {
      unsetenv(name);
    }
  }

  /** Restores the value present before the test. */
  ~ScopedEnvironment() {
    if (old_) {
      setenv(name_.c_str(), old_->c_str(), 1);
    } else {
      unsetenv(name_.c_str());
    }
  }

 private:
  std::string name_;
  std::optional<std::string> old_;
};

/** Simulates a color-capable terminal without requiring a real terminal device.
 */
class ColoredStringStream : public llvm::raw_string_ostream {
 public:
  /** Captures output in the supplied string. */
  explicit ColoredStringStream(std::string& output)
      : llvm::raw_string_ostream(output) {}

  /** Enables terminal styling for isolated rendering checks. */
  bool has_colors() const override { return true; }
};

/** Keeps test files isolated and removes them even when an assertion fails. */
class TerminalFileFixture : public testing::Test {
 protected:
  std::filesystem::path directory;

  /** Creates a scratch directory under the workspace temporary directory. */
  void SetUp() override {
    directory = std::filesystem::current_path() / "tmp" /
                (std::string("terminal_format_") +
                 testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::create_directories(directory);
  }

  /** Removes this fixture's scratch files. */
  void TearDown() override { std::filesystem::remove_all(directory); }
};

/** Trees preserve ancestor guides, details, and sibling order without escapes.
 */
TEST(Tooling_Cli_Terminal, tree_layout_supports_nested_details) {
  std::string output;
  llvm::raw_string_ostream stream(output);
  const sun::support::TerminalTreeNode root{
      "main.sun",
      {},
      {{"reader.moon", {}, {{"shapes", {"artifact: old", "ABI: same"}, {}}}},
       {"shapes", {"artifact: new"}, {}}}};
  EXPECT_EQ(sun::support::terminalTree(root, stream, "warning", "  "),
            "  main.sun\n"
            "  ├── reader.moon\n"
            "  │   └── shapes\n"
            "  │       artifact: old\n"
            "  │       ABI: same\n"
            "  └── shapes\n"
            "      artifact: new");
  EXPECT_EQ(sun::support::terminalTree({"alone", {}, {}}, stream), "alone");
}

/** Tree colors match severity prefixes while labels retain their own style. */
TEST(Tooling_Cli_Terminal, tree_colors_only_connectors) {
  ScopedEnvironment term("TERM", "xterm");
  ScopedEnvironment noColor("NO_COLOR", nullptr);
  std::string output;
  ColoredStringStream stream(output);
  const sun::support::TerminalTreeNode root{"root", {}, {{"leaf", {}, {}}}};
  EXPECT_EQ(sun::support::terminalTree(root, stream),
            "root\n\033[1;33m└── \033[0mleaf");
  EXPECT_EQ(sun::support::terminalTree(root, stream, "error"),
            "root\n\033[1;31m└── \033[0mleaf");
  {
    ScopedEnvironment disabled("NO_COLOR", "1");
    EXPECT_EQ(sun::support::terminalTree(root, stream), "root\n└── leaf");
  }
  ScopedEnvironment dumb("TERM", "dumb");
  EXPECT_EQ(sun::support::terminalTree(root, stream), "root\n└── leaf");
}

/** File links keep short labels in every terminal and encode target paths. */
TEST_F(TerminalFileFixture, links_preserve_paths_and_terminal_preferences) {
  ScopedEnvironment term("TERM", "xterm");
  ScopedEnvironment noColor("NO_COLOR", nullptr);
  ScopedEnvironment program("TERM_PROGRAM", "other");
  const auto file = directory / "source #%.sun";
  std::ofstream(file) << "test";
  std::string output;
  ColoredStringStream stream(output);
  llvm::raw_string_ostream plain(output);
  const auto link = sun::support::terminalFileLabel(file, stream);
  EXPECT_NE(link.find("source%20%23%25.sun"), std::string::npos);
  EXPECT_NE(link.find("\033[4:1;58;5;3msource #%.sun\033[24;59m"),
            std::string::npos);
  EXPECT_NE(link.find("\033]8;;file://"), std::string::npos);
  EXPECT_TRUE(link.ends_with("\033]8;;\033\\"));
  EXPECT_EQ(sun::support::terminalFileLabel(file, plain), "source #%.sun");
  const auto identified =
      sun::support::terminalFileLabel(file, stream, "example/ui/app");
  EXPECT_NE(identified.find("example/ui/app"), std::string::npos);
  EXPECT_NE(identified.find("source%20%23%25.sun"), std::string::npos);
  EXPECT_EQ(sun::support::terminalFileLabel(file, plain, "example/ui/app"),
            "example/ui/app");
  EXPECT_EQ(sun::support::terminalFileLabel(directory / "missing.sun", stream),
            "missing.sun");
  EXPECT_EQ(sun::support::terminalFileLabel(directory, stream),
            directory.filename().string());
  {
    ScopedEnvironment vscode("TERM_PROGRAM", "vscode");
    EXPECT_EQ(sun::support::terminalFileLabel(file, stream), link);
  }
  {
    ScopedEnvironment disabled("NO_COLOR", "1");
    EXPECT_EQ(sun::support::terminalFileLabel(file, stream), "source #%.sun");
  }
  ScopedEnvironment dumb("TERM", "dumb");
  EXPECT_EQ(sun::support::terminalFileLabel(file, stream), "source #%.sun");
}

/** Checks that captured diagnostics remain plain text with severity labels. */
TEST(Tooling_Cli_Terminal, redirected_messages_have_plain_prefixes) {
  std::string text;
  llvm::raw_string_ostream stream(text);
  EXPECT_EQ(sun::support::messagePrefix("warning", stream), "[sun][warning]: ");
  ScopedEnvironment noColor("NO_COLOR", "1");
  sun::support::SunError error(sun::support::SunError::Kind::Type, "bad type");
  EXPECT_EQ(std::string(error.what()), "[sun][error]: Type Error: bad type");
}

/** Checks all lines in a multiline message receive a prefix. */
TEST(Tooling_Cli_Terminal, multiline_warnings_are_prefixed) {
  ScopedEnvironment noColor("NO_COLOR", "1");
  testing::internal::CaptureStderr();
  sun::support::logMessage("warning", "first\nsecond\n");
  llvm::errs().flush();
  EXPECT_EQ(testing::internal::GetCapturedStderr(),
            "[sun][warning]: first\n[sun][warning]: second\n");
}

/** Build progress stays short while debug messages retain both absolute paths.
 */
TEST(Tooling_Cli_Terminal, build_progress_keeps_paths_in_debug_output) {
  ScopedEnvironment level("SUN_LOG_LEVEL", "debug");
  ScopedEnvironment noColor("NO_COLOR", "1");
  const auto source = std::filesystem::absolute("src/main.sun");
  const auto output = std::filesystem::absolute("build/cache/app");
  captureStdout();
  testing::internal::CaptureStderr();
  sun::support::logBuildProgress("Building ", output, source);
  EXPECT_EQ(testing::internal::GetCapturedStdout(),
            "[sun][info]: Building app\n");
  EXPECT_EQ(testing::internal::GetCapturedStderr(),
            "[sun][debug]: Building " + source.string() + " -> " +
                output.string() + "\n");
}

/** Configured labels distinguish tests and restore the caller after nested
 * builds. */
TEST(Tooling_Cli_Terminal, configured_build_progress_restores_identity) {
  ScopedEnvironment level("SUN_LOG_LEVEL", "info");
  ScopedEnvironment noColor("NO_COLOR", "1");
  const auto output = std::filesystem::absolute("build/app");
  const auto tests = std::filesystem::absolute("build/checks");
  captureStdout();
  {
    sun::support::BuildProgressScope outer("example/ui/app", output, tests);
    sun::support::logBuildProgress("Building ", output);
    sun::support::logBuildProgress("Building tests: ", tests);
    {
      sun::support::BuildProgressScope inner("example/dependency/app", output,
                                             {});
      sun::support::logBuildProgress("Up to date: ", output);
      sun::support::logBuildProgress("Built ", tests);
    }
    sun::support::logBuildProgress("Built ", output);
    sun::support::logBuildProgress("Built ", tests);
  }
  sun::support::logBuildProgress("Built ", output);
  EXPECT_EQ(testing::internal::GetCapturedStdout(),
            "[sun][info]: Building example/ui/app\n"
            "[sun][info]: Building tests: example/ui/app (tests)\n"
            "[sun][info]: Up to date: example/dependency/app\n"
            "[sun][info]: Built checks\n"
            "[sun][info]: Built example/ui/app\n"
            "[sun][info]: Built example/ui/app (tests)\n"
            "[sun][info]: Built app\n");
}

/** Default logging shows build progress and compiler diagnostics. */
TEST(Tooling_Cli_Terminal, default_level_is_info) {
  ScopedEnvironment level("SUN_LOG_LEVEL", nullptr);
  ScopedEnvironment noColor("NO_COLOR", "1");
  // Earlier tests can leave messages in LLVM's buffer when stdout is
  // redirected.
  llvm::outs() << "output before capture\n";
  captureStdout();
  testing::internal::CaptureStderr();
  sun::support::logMessage("debug", "details");
  sun::support::logMessage("info", "progress");
  sun::support::logMessage("warning", "warning");
  sun::support::logMessage("error", "failure");
  llvm::outs().flush();
  llvm::errs().flush();
  EXPECT_EQ(testing::internal::GetCapturedStdout(), "[sun][info]: progress\n");
  EXPECT_EQ(testing::internal::GetCapturedStderr(),
            "[sun][warning]: warning\n[sun][error]: failure\n");
}

/** Debug details are visible when explicitly requested. */
TEST(Tooling_Cli_Terminal, debug_level_shows_details) {
  ScopedEnvironment level("SUN_LOG_LEVEL", "debug");
  ScopedEnvironment noColor("NO_COLOR", "1");
  testing::internal::CaptureStderr();
  sun::support::logMessage("debug", "details");
  llvm::errs().flush();
  EXPECT_EQ(testing::internal::GetCapturedStderr(), "[sun][debug]: details\n");
  EXPECT_TRUE(sun::support::messageEnabled("info"));
}

/** Explicit info logging restores progress messages on stdout. */
TEST(Tooling_Cli_Terminal, info_level_restores_progress) {
  ScopedEnvironment level("SUN_LOG_LEVEL", "info");
  ScopedEnvironment noColor("NO_COLOR", "1");
  captureStdout();
  sun::support::logMessage("info", "progress");
  llvm::outs().flush();
  EXPECT_EQ(testing::internal::GetCapturedStdout(), "[sun][info]: progress\n");
}

/** Explicit warning logging suppresses build progress. */
TEST(Tooling_Cli_Terminal, warn_level_filters_progress) {
  ScopedEnvironment level("SUN_LOG_LEVEL", "warn");
  EXPECT_FALSE(sun::support::messageEnabled("debug"));
  EXPECT_FALSE(sun::support::messageEnabled("info"));
  EXPECT_TRUE(sun::support::messageEnabled("warning"));
  EXPECT_TRUE(sun::support::messageEnabled("error"));
}

/** Error-only logging suppresses warnings without suppressing errors. */
TEST(Tooling_Cli_Terminal, error_level_filters_warnings) {
  ScopedEnvironment level("SUN_LOG_LEVEL", "error");
  EXPECT_FALSE(sun::support::messageEnabled("debug"));
  EXPECT_FALSE(sun::support::messageEnabled("info"));
  EXPECT_FALSE(sun::support::messageEnabled("warning"));
  EXPECT_TRUE(sun::support::messageEnabled("error"));
}

/** Unknown settings fall back to the default info threshold. */
TEST(Tooling_Cli_Terminal, unknown_level_uses_info) {
  ScopedEnvironment level("SUN_LOG_LEVEL", "invalid");
  EXPECT_FALSE(sun::support::messageEnabled("debug"));
  EXPECT_TRUE(sun::support::messageEnabled("info"));
  EXPECT_TRUE(sun::support::messageEnabled("warning"));
}

/** Checks that missing musl cannot silently choose a host or cross compiler. */
TEST(Tooling_Cli_Terminal, missing_musl_requires_explicit_link_choice) {
  ScopedEnvironment path("PATH", "");
  ScopedEnvironment cc("SUN_CC", nullptr);
  EXPECT_EQ(sun::driver::linkerCommandFor("x86_64-linux-gnu", true), "");
  EXPECT_EQ(sun::driver::linkerCommandFor("aarch64-linux-gnu", true), "");
  EXPECT_EQ(sun::driver::linkerCommandFor("", false), "cc");
  sun::driver::LinkOptions options;
  options.targetTriple = "x86_64-linux-gnu";
  options.staticLink = true;
  std::string error;
  EXPECT_FALSE(
      sun::driver::linkExecutable({"unused.o"}, "unused", error, options));
  EXPECT_NE(error.find("x86_64-linux-musl-gcc"), std::string::npos);
  EXPECT_NE(error.find("--dynamic"), std::string::npos);
}

/** Checks that an explicit toolchain override remains supported. */
TEST(Tooling_Cli_Terminal, explicit_driver_is_respected) {
  ScopedEnvironment path("PATH", "");
  ScopedEnvironment cc("SUN_CC", "custom-driver");
  EXPECT_EQ(sun::driver::linkerCommandFor("x86_64-linux-gnu", true),
            "custom-driver");
}

/** Custom toolchains and sysroots must compile against their own headers,
 * even if the compiler contains an archive for the same architecture. */
TEST(Tooling_Cli_Terminal, custom_linux_toolchains_use_runtime_source) {
  const llvm::Triple target("x86_64-linux-gnu");
  sun::driver::LinkOptions options;
  const std::string driver = "echo x86_64-linux-gnu && true";
  {
    ScopedEnvironment cc("SUN_CC", "custom-driver");
    EXPECT_TRUE(
        sun::driver::selectExceptionRuntime(options, target, driver).empty());
  }
  ScopedEnvironment cc("SUN_CC", nullptr);
  options.sysroot = "/target";
  EXPECT_TRUE(
      sun::driver::selectExceptionRuntime(options, target, driver).empty());
  options.sysroot.clear();
  options.arguments = {"-mabi=custom"};
  EXPECT_TRUE(
      sun::driver::selectExceptionRuntime(options, target, driver).empty());
}

/** Unknown or mismatched driver ABIs must not select an LP64 GNU archive. */
TEST(Tooling_Cli_Terminal, unfamiliar_linux_drivers_use_runtime_source) {
  ScopedEnvironment cc("SUN_CC", nullptr);
  const llvm::Triple target("x86_64-linux-gnu");
  for (const char* driver : {"false", "echo x86_64-linux-gnux32 && true",
                             "echo aarch64-linux-gnu && true"}) {
    EXPECT_TRUE(
        sun::driver::selectExceptionRuntime({}, target, driver).empty());
  }
  EXPECT_TRUE(sun::driver::selectExceptionRuntime(
                  {}, llvm::Triple("x86_64-linux-gnux32"),
                  "echo x86_64-linux-gnu && true")
                  .empty());
}

/** Checks external diagnostics and decoded failure status use Sun formatting.
 */
TEST(Tooling_Cli_Terminal, linker_output_preserves_severity_and_exit_status) {
  ScopedEnvironment noColor("NO_COLOR", "1");
  ScopedEnvironment cc(
      "SUN_CC",
      "sh -c 'echo warning: test-warning; echo error: test-error; exit 7' --");
  testing::internal::CaptureStderr();
  std::string error;
  EXPECT_FALSE(sun::driver::linkExecutable({"unused.o"}, "unused", error));
  llvm::errs().flush();
  EXPECT_EQ(testing::internal::GetCapturedStderr(),
            "[sun][warning]: warning: test-warning\n"
            "[sun][error]: error: test-error\n");
  EXPECT_EQ(error, "Linker failed with exit code: 7");
}

/** Compiles the embedded cross-runtime source without the source tree's
 * headers. */
TEST_F(TerminalFileFixture, embedded_runtime_source_is_self_contained) {
  const auto source = directory / "runtime source.cpp";
  const auto binary = directory / "runtime probe";
  const auto storage = directory / "runtime storage.o";
  llvm::InitializeNativeTarget();
  llvm::InitializeNativeTargetAsmPrinter();
  llvm::LLVMContext context;
  llvm::Module module("runtime_storage", context);
  std::string error;
  ASSERT_TRUE(sun::driver::defineExceptionRuntimeStorage(module, error))
      << error;
  ASSERT_TRUE(sun::driver::emitObjectFile(module, storage.string(), error))
      << error;
  {
    std::ofstream output(source);
    output << sun::driver::embeddedExceptionRuntimeSource().str();
    output << "\n/** Initializes the standalone runtime. */\n"
              "int main() { sun_eh_initialize(); return 0; }\n";
  }
  const auto command =
      "cc -std=c++20 -O2 -fno-exceptions -fno-rtti -funwind-tables -pthread " +
      sun::driver::shellQuote(source.string()) + " " +
      sun::driver::shellQuote(storage.string()) + " -o " +
      sun::driver::shellQuote(binary.string());
  ASSERT_EQ(std::system(command.c_str()), 0);
  EXPECT_EQ(std::system(sun::driver::shellQuote(binary.string()).c_str()), 0);
}

}  // namespace
