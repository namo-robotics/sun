/** Tests command selection, syntax validation, and deferred build settings. */
#include <gtest/gtest.h>
#include <gtest/internal/gtest-port.h>
#include <llvm/Support/raw_ostream.h>

#include <string>
#include <variant>
#include <vector>

#include "cli/command_options.h"
#include "cli/command_response.h"
#include "cli/commands/abi_info_command.h"
#include "cli/commands/base_command.h"
#include "cli/commands/bindgen_command.h"
#include "cli/commands/build_command.h"
#include "cli/commands/build_compile_command.h"
#include "cli/commands/dependency_install_command.h"
#include "cli/commands/dependency_path_command.h"
#include "cli/commands/describe_command.h"
#include "cli/commands/fmt_command.h"
#include "cli/commands/help_command.h"
#include "cli/commands/invalid_command.h"
#include "cli/commands/resolve_command.h"
#include "cli/commands/run_command.h"
#include "cli/commands/test_command.h"
#include "cli/commands/version_command.h"
#include "cli/option_parser.h"
#include "cli/sun_command.h"
#include "cli/usage.h"

/** Keeps command fixtures private to this test file. */
namespace {

/** Flushes LLVM output so earlier commands cannot leak into stdout capture. */
void captureStdout() {
  llvm::outs().flush();
  testing::internal::CaptureStdout();
}

/** Parses a command line without executing commands or discovering configs. */
sun::cli::ParsedSunCommand parse(const std::vector<std::string>& args) {
  return sun::cli::parseSunCommand(args);
}

/** Checks one invalid command while allowing diagnostic context to grow. */
void expectError(const std::vector<std::string>& args,
                 const std::string& message, int code = 1) {
  const auto parsed = parse(args);
  const auto* error = std::get_if<sun::cli::commands::InvalidCommand>(&parsed);
  ASSERT_NE(error, nullptr);
  EXPECT_EQ(error->message().exitCode, code);
  EXPECT_EQ(error->message().stream, sun::cli::CommandMessage::Stream::Err);
  EXPECT_NE(error->message().text.find(message), std::string::npos)
      << error->message().text;
}

}  // namespace

/** Every declared command produces its typed request without running it. */
TEST(Tooling_Cli_SunCommand, selects_all_commands) {
  using namespace sun::cli;
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::RunCommand>(
      parse({"app.sun"})));
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::TestCommand>(
      parse({"test", "app.sun"})));
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::FmtCommand>(
      parse({"fmt", "src"})));
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::BuildCommand>(
      parse({"build"})));
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::DescribeCommand>(
      parse({"describe"})));
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::ResolveCommand>(
      parse({"resolve", "--dependency", "lib"})));
  auto install = parse({"dep", "install", "--dry-run", "--yes"});
  ASSERT_TRUE(
      std::holds_alternative<sun::cli::commands::DependencyInstallCommand>(
          install));
  const auto& config =
      std::get<sun::cli::commands::DependencyInstallCommand>(install).options();
  EXPECT_TRUE(config.dryRun);
  EXPECT_TRUE(config.yes);
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::DependencyPathCommand>(
      parse({"dependency-path", "lib"})));
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::BuildCompileCommand>(
      parse({"build-compile"})));
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::BindgenCommand>(
      parse({"bindgen", "file.h", "--target=t", "--module=m", "--allow=X",
             "--output=-"})));
}

/** Only the first process argument can select a named command. */
TEST(Tooling_Cli_SunCommand, preserves_default_command_selection) {
  for (const auto& args : {std::vector<std::string>{"-g", "build"},
                           std::vector<std::string>{"app.sun", "fmt"},
                           std::vector<std::string>{"unknown"}}) {
    auto parsed = parse(args);
    ASSERT_TRUE(std::holds_alternative<sun::cli::commands::RunCommand>(parsed));
    EXPECT_EQ(std::get<sun::cli::commands::RunCommand>(parsed)
                  .options()
                  .inputFiles.back(),
              args.back());
  }
  expectError({}, "No input file specified");
  expectError({"dep", "unknown"}, "unknown dep command");
}

/** Config syntax errors precede discovery and build context access. */
TEST(Tooling_Cli_SunCommand,
     rejects_invalid_config_arguments_before_execution) {
  expectError({"build", "--config"}, "--config requires a value");
  expectError({"build", "--all", "--entrypoint", "main"},
              "--all cannot be combined");
  expectError({"resolve"}, "requires --dependency");
  expectError({"describe", "--field", "missing"}, "--field expects");
  expectError({"dep", "install", "--entrypoint", "main"},
              "selects projects with --package");
  expectError({"build-compile", "--link-arg"}, "--link-arg requires a value");
  expectError({"build-compile", "--id", "x"}, "--id cannot override");
  expectError({"build-compile", "--bogus"}, "Unknown option");
  expectError({"build", "--static", "--dynamic"}, "mutually exclusive");
}

/** Help needs neither a config file nor an inherited build context. */
TEST(Tooling_Cli_SunCommand, help_returns_before_execution) {
  for (const auto& command : {"build", "resolve", "describe", "build-compile",
                              "bindgen", "fmt", "dep"}) {
    auto parsed = parse({command, "--help"});
    ASSERT_TRUE(
        std::holds_alternative<sun::cli::commands::HelpCommand>(parsed));
    const auto& response =
        std::get<sun::cli::commands::HelpCommand>(parsed).message();
    EXPECT_EQ(response.exitCode, 0) << command;
    EXPECT_NE(response.text.find("Usage:") == std::string::npos
                  ? response.text.find("usage:")
                  : 0,
              std::string::npos);
  }
}

/** Binding values support equals syntax, repetition, and opaque Clang flags. */
TEST(Tooling_Cli_SunCommand, binds_values_and_forwards_clang_arguments) {
  auto parsed =
      parse({"bindgen", "file.h", "--target=t", "--module", "m", "--allow=X",
             "--allow", "Y", "--output", "-", "--", "--help", "-DM=1"});
  ASSERT_TRUE(
      std::holds_alternative<sun::cli::commands::BindgenCommand>(parsed));
  const auto& options =
      std::get<sun::cli::commands::BindgenCommand>(parsed).options();
  EXPECT_EQ(options.allow, (std::vector<std::string>{"X", "Y"}));
  EXPECT_EQ(options.clangArgs, (std::vector<std::string>{"--help", "-DM=1"}));
  EXPECT_EQ(options.output, "-");
  expectError({"bindgen", "--target", "--module=m"}, "requires a value", 2);
  expectError({"bindgen", "--target="}, "requires a value", 2);
  expectError({"bindgen", "one.h", "two.h"}, "unexpected argument", 2);
}

/** The dependency helper retains its required argument and host placement. */
TEST(Tooling_Cli_SunCommand, validates_dependency_path_shape) {
  auto parsed = parse({"dependency-path", "--host", "tool"});
  ASSERT_TRUE(std::holds_alternative<sun::cli::commands::DependencyPathCommand>(
      parsed));
  EXPECT_TRUE(std::get<sun::cli::commands::DependencyPathCommand>(parsed)
                  .options()
                  .host);
  EXPECT_EQ(std::get<sun::cli::commands::DependencyPathCommand>(parsed)
                .options()
                .package,
            "tool");
  expectError({"dependency-path"}, "usage:");
  expectError({"dependency-path", "tool", "--host"}, "usage:");
  expectError({"dependency-path", "a", "b"}, "usage:");
}

/** Typed overrides preserve inherited settings, append order, and last values.
 */
TEST(Tooling_Cli_SunCommand, applies_custom_build_overrides_in_order) {
  using namespace sun::cli;
  std::vector<CompilerAssignment> inherited;
  ASSERT_FALSE(parseCompilerAssignments({"-Lbase", "-lbase", "-o", "old", "-g"},
                                        inherited));
  auto parsed = parse({"build-compile", "-Llocal", "-lfirst", "-lsecond", "-o",
                       "one", "-o", "two", "--link-arg", "-Wl,flag"});
  ASSERT_TRUE(
      std::holds_alternative<sun::cli::commands::BuildCompileCommand>(parsed));
  const auto& request =
      std::get<sun::cli::commands::BuildCompileCommand>(parsed).options();
  BuildRunOptions options;
  ASSERT_FALSE(applyCompilerAssignments(inherited, options));
  ASSERT_FALSE(applyCompilerAssignments(request.compiler, options));
  EXPECT_EQ(options.outputFile, "two");
  EXPECT_TRUE(options.shared.debugInfo);
  EXPECT_EQ(options.linkOptions.libraries,
            (std::vector<std::string>{"base", "first", "second"}));
  EXPECT_EQ(options.linkOptions.searchPaths,
            (std::vector<std::string>{"base", "local"}));
  EXPECT_EQ(request.linkArgs, (std::vector<std::string>{"-Wl,flag"}));
}

/** Mode conflicts survive the boundary between inherited and explicit settings.
 */
TEST(Tooling_Cli_SunCommand, rejects_conflicts_across_build_layers) {
  using namespace sun::cli;
  std::vector<CompilerAssignment> inherited, explicitSettings;
  ASSERT_FALSE(parseCompilerAssignments({"--emit-obj"}, inherited));
  ASSERT_FALSE(parseCompilerAssignments({"--emit-llvm"}, explicitSettings));
  BuildRunOptions options;
  ASSERT_FALSE(applyCompilerAssignments(inherited, options));
  auto error = applyCompilerAssignments(explicitSettings, options);
  ASSERT_TRUE(error);
  EXPECT_NE(sun::cli::commandMessage(*error).text.find("mutually exclusive"),
            std::string::npos);
}

/** Command selection and option scanning leave forwarded values opaque. */
TEST(Tooling_Cli_SunCommand, preserves_program_forwarding_and_value_forms) {
  auto parsed = parse({"app.sun", "--", "fmt", "--help", ""});
  ASSERT_TRUE(std::holds_alternative<sun::cli::commands::RunCommand>(parsed));
  EXPECT_EQ(
      std::get<sun::cli::commands::RunCommand>(parsed).options().programArgs,
      (std::vector<std::string>{"fmt", "--help", ""}));
  expectError({"app.sun", "--target=x"}, "Unknown option");
  expectError({"fmt", "--", "app.sun"}, "Unknown fmt option", 2);
  expectError({"app.sun", "--exception-trace-depth=999999999999999999999999"},
              "must be an integer");
  expectError({"--emit-obj", "--emit-llvm", "--help"}, "mutually exclusive");
}

/** Help includes accepted declarations without advertising unsupported
 * assembly. */
TEST(Tooling_Cli_SunCommand, help_matches_declared_options) {
  const auto help = sun::cli::renderUsage();
  EXPECT_EQ(help.find("  -S "), std::string::npos);
  EXPECT_NE(help.find("--exception-trace-depth"), std::string::npos);
  EXPECT_NE(sun::cli::kTestUsageFull.find("--path-var"), std::string::npos);
  EXPECT_NE(sun::cli::kFmtUsage.find("--no-ignore"), std::string::npos);
  expectError({"app.sun", "-S"}, "Unknown option");
}

/** Version requests are executable informational commands, not errors. */
TEST(Tooling_Cli_SunCommand, version_is_a_command) {
  auto parsed = parse({"--version"});
  ASSERT_TRUE(
      std::holds_alternative<sun::cli::commands::VersionCommand>(parsed));
  const sun::cli::commands::BaseCommand& command =
      std::get<sun::cli::commands::VersionCommand>(parsed);
  // Reproduce output left buffered by an earlier test in the same CI shard.
  llvm::outs() << "output before version capture\n";
  captureStdout();
  const int status = command.run();
  const auto output = testing::internal::GetCapturedStdout();
  EXPECT_EQ(status, 0);
  EXPECT_EQ(output, sun::cli::renderVersionLine());
}

/** Invalid commands report errors through the same dispatcher as valid
 * commands. */
TEST(Tooling_Cli_SunCommand, invalid_command_reports_error_when_run) {
  const auto parsed = parse({"--unknown"});
  ASSERT_TRUE(
      std::holds_alternative<sun::cli::commands::InvalidCommand>(parsed));
  testing::internal::CaptureStderr();
  const int status = sun::cli::dispatchSunCommand(parsed);
  const auto output = testing::internal::GetCapturedStderr();
  EXPECT_EQ(status, 1);
  EXPECT_NE(output.find("Unknown option: --unknown"), std::string::npos);
}

/** Help uses the command interface and retains its command-specific output
 * stream. */
TEST(Tooling_Cli_SunCommand, help_runs_through_dispatch) {
  const auto parsed = parse({"bindgen", "--help"});
  ASSERT_TRUE(std::holds_alternative<sun::cli::commands::HelpCommand>(parsed));
  captureStdout();
  const int status = sun::cli::dispatchSunCommand(parsed);
  const auto output = testing::internal::GetCapturedStdout();
  EXPECT_EQ(status, 0);
  EXPECT_NE(output.find("usage: sun bindgen"), std::string::npos);
}

/** ABI information and invalid dependency syntax select distinct command types.
 */
TEST(Tooling_Cli_SunCommand, informational_and_invalid_commands_are_distinct) {
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::AbiInfoCommand>(
      parse({"--abi-info"})));
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::InvalidCommand>(
      parse({"dep"})));
  EXPECT_TRUE(std::holds_alternative<sun::cli::commands::HelpCommand>(
      parse({"dep", "--help"})));
}
