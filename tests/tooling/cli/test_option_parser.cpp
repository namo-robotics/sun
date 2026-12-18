// Command-line parsing for the sun executable: which flags each command
// accepts, what they set, and which combinations are turned away. The parser
// prints nothing, so the message and exit code of a rejected command line are
// read straight from the CommandResponse it returns.

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "cli/command_message.h"
#include "cli/command_response.h"
#include "cli/option_parser.h"
#include "cli/options.h"
#include "cli/usage.h"

using sun::cli::BuildRunOptions;
using sun::cli::CommandMessage;
using sun::cli::commandMessage;
using sun::cli::CommandResponse;
using sun::cli::FmtOptions;
using sun::cli::TestOptions;

/** Keeps test fixtures and helpers local to this source file. */
namespace {

/** Command-line argument strings supplied to parser fixtures. */
using Args = std::vector<std::string>;

/** Holds parsed build/run options and an optional response command. */
struct ParsedBuildRun {
  BuildRunOptions options;
  std::optional<CommandResponse> response;
};

/** Holds parsed test-command options and an optional response command. */
struct ParsedTest {
  TestOptions options;
  std::optional<CommandResponse> response;
};

/** Holds parsed formatter options and an optional response command. */
struct ParsedFmt {
  FmtOptions options;
  std::optional<CommandResponse> response;
};

/** Parses fixture arguments using the build/run command parser. */
ParsedBuildRun parseBuildRun(const Args& args) {
  ParsedBuildRun parsed;
  parsed.response = sun::cli::parseBuildRunArguments(args, parsed.options);
  return parsed;
}

/** Parses fixture arguments using the test-command parser. */
ParsedTest parseTest(const Args& args) {
  ParsedTest parsed;
  parsed.response = sun::cli::parseTestArguments(args, parsed.options);
  return parsed;
}

/** Parses fixture arguments using the formatter-command parser. */
ParsedFmt parseFmt(const Args& args) {
  ParsedFmt parsed;
  parsed.response = sun::cli::parseFmtArguments(args, parsed.options);
  return parsed;
}

/**
 * The command line was turned away on stderr with exactly this message.
 */
void expectRejected(const std::optional<CommandResponse>& response,
                    const std::string& message, int exitCode = 1) {
  ASSERT_TRUE(response.has_value());
  EXPECT_EQ(commandMessage(*response).exitCode, exitCode);
  EXPECT_EQ(commandMessage(*response).stream, CommandMessage::Stream::Err);
  EXPECT_EQ(commandMessage(*response).text, message);
}

/** Global timing flags can precede or follow the command name. */
TEST(Tooling_Cli_OptionParser, extracts_stage_timing_flags) {
  Args args{"--time", "build", "--time"};
  EXPECT_TRUE(sun::cli::extractStageTimingOption(args));
  EXPECT_EQ(args, (Args{"build"}));
}

/** Program arguments after the separator must not enable compiler timing. */
TEST(Tooling_Cli_OptionParser, stage_timing_preserves_forwarded_arguments) {
  Args args{"main.sun", "--", "--time"};
  const auto original = args;
  EXPECT_FALSE(sun::cli::extractStageTimingOption(args));
  EXPECT_EQ(args, original);
}

/** Values named like the flag remain values, including output paths. */
TEST(Tooling_Cli_OptionParser, stage_timing_preserves_option_values) {
  Args args{"-o", "--time", "--id=--time", "main.sun"};
  const auto original = args;
  EXPECT_FALSE(sun::cli::extractStageTimingOption(args));
  EXPECT_EQ(args, original);
}

/** Reports whether text begins with the expected prefix. */
bool startsWith(const std::string& text, const std::string& prefix) {
  return text.rfind(prefix, 0) == 0;
}

}  // namespace

// ============================================================================
// Default command: what the flags set
// ============================================================================

TEST(Tooling_Cli_OptionParser, plain_script_runs_with_the_jit) {
  auto parsed = parseBuildRun({"app.sun"});
  ASSERT_FALSE(parsed.response.has_value());
  EXPECT_EQ(parsed.options.inputFiles, Args({"app.sun"}));
  EXPECT_FALSE(parsed.options.compileMode);
  EXPECT_FALSE(parsed.options.emitMoon);
  EXPECT_FALSE(parsed.options.configInput);
  EXPECT_TRUE(parsed.options.shared.optimize);
  EXPECT_FALSE(parsed.options.shared.debugInfo);
  EXPECT_TRUE(parsed.options.programArgs.empty());
}

TEST(Tooling_Cli_OptionParser, compile_flags_set_their_fields) {
  auto parsed = parseBuildRun({"-c", "-o", "out", "app.sun", "-g", "-O0",
                               "--debug", "--emit-ir", "--no-test",
                               "--dump-proto-sun", "--force-rebuild"});
  ASSERT_FALSE(parsed.response.has_value());
  EXPECT_TRUE(parsed.options.compileMode);
  EXPECT_FALSE(parsed.options.emitObjOnly);
  EXPECT_EQ(parsed.options.outputFile, "out");
  EXPECT_TRUE(parsed.options.shared.debugInfo);
  EXPECT_FALSE(parsed.options.shared.optimize);
  EXPECT_TRUE(parsed.options.shared.debugMode);
  EXPECT_TRUE(parsed.options.shared.emitIR);
  EXPECT_TRUE(parsed.options.noTest);
  EXPECT_TRUE(parsed.options.dumpProtoSun);
  EXPECT_TRUE(parsed.options.forceRebuild);
}

TEST(Tooling_Cli_OptionParser, emit_obj_implies_compile_mode) {
  auto parsed = parseBuildRun({"--emit-obj", "app.sun"});
  ASSERT_FALSE(parsed.response.has_value());
  EXPECT_TRUE(parsed.options.compileMode);
  EXPECT_TRUE(parsed.options.emitObjOnly);
}

/** Full LLVM output is a compile-only artifact and retains the optimization
 * selection. */
TEST(Tooling_Cli_OptionParser, emit_llvm_implies_compile_only_mode) {
  auto parsed =
      parseBuildRun({"--emit-llvm", "-O0", "-o", "app.ll", "app.sun"});
  ASSERT_FALSE(parsed.response.has_value());
  EXPECT_TRUE(parsed.options.compileMode);
  EXPECT_TRUE(parsed.options.emitObjOnly);
  EXPECT_TRUE(parsed.options.emitLLVMOnly);
  EXPECT_FALSE(parsed.options.shared.optimize);
  EXPECT_EQ(parsed.options.outputFile, "app.ll");
}

/** LLVM artifact selection must not silently replace another output format. */
TEST(Tooling_Cli_OptionParser, emit_llvm_rejects_conflicting_formats) {
  for (const Args& args : {Args{"--emit-llvm", "--emit-obj", "app.sun"},
                           Args{"--emit-obj", "--emit-llvm", "app.sun"}}) {
    expectRejected(
        parseBuildRun(args).response,
        "Error: --emit-obj and --emit-llvm are mutually exclusive\n");
  }
  expectRejected(
      parseBuildRun({"--emit-llvm", "--emit-moon", "app.sun"}).response,
      "Error: --emit-moon and --emit-llvm are mutually exclusive\n");
}

TEST(Tooling_Cli_OptionParser, native_library_flags_take_both_spellings) {
  auto parsed = parseBuildRun({"-lm", "-l", "ssl", "-Lvendor", "-L", "/opt/lib",
                               "--sysroot", "/sysroot", "app.sun"});
  ASSERT_FALSE(parsed.response.has_value());
  EXPECT_EQ(parsed.options.linkOptions.libraries, Args({"m", "ssl"}));
  EXPECT_EQ(parsed.options.linkOptions.searchPaths,
            Args({"vendor", "/opt/lib"}));
  EXPECT_EQ(parsed.options.linkOptions.sysroot, "/sysroot");
}

// -l<name> matches on its prefix, so any other flag starting with -l is read
// as a library name.
TEST(Tooling_Cli_OptionParser, dash_l_prefix_swallows_lookalike_flags) {
  auto parsed = parseBuildRun({"-link", "app.sun"});
  ASSERT_FALSE(parsed.response.has_value());
  EXPECT_EQ(parsed.options.linkOptions.libraries, Args({"ink"}));
}

TEST(Tooling_Cli_OptionParser, shared_flags_are_collected_in_order) {
  auto parsed = parseBuildRun(
      {"--path-var", "A=1", "--path-var", "A=2", "--path-var",
       "EMPTY=", "--lib-path", "one", "--lib-path", "two", "--moon",
       "lib.moon:std=std_v1", "--gh-token", "tok", "app.sun"});
  ASSERT_FALSE(parsed.response.has_value());
  const auto& shared = parsed.options.shared;
  ASSERT_EQ(shared.pathVariables.size(), 3u);
  EXPECT_EQ(shared.pathVariables[0],
            std::make_pair(std::string("A"), std::string("1")));
  EXPECT_EQ(shared.pathVariables[1],
            std::make_pair(std::string("A"), std::string("2")));
  EXPECT_EQ(shared.pathVariables[2],
            std::make_pair(std::string("EMPTY"), std::string("")));
  EXPECT_EQ(shared.libPaths, Args({"one", "two"}));
  ASSERT_EQ(shared.moonImports.size(), 1u);
  EXPECT_EQ(shared.moonImports[0].path, "lib.moon");
  EXPECT_EQ(parsed.options.githubToken, "tok");
}

TEST(Tooling_Cli_OptionParser, arguments_after_double_dash_go_to_the_program) {
  auto parsed = parseBuildRun({"app.sun", "--", "a", "--help", "b"});
  ASSERT_FALSE(parsed.response.has_value());
  EXPECT_EQ(parsed.options.inputFiles, Args({"app.sun"}));
  EXPECT_EQ(parsed.options.programArgs, Args({"a", "--help", "b"}));

  auto bare = parseBuildRun({"app.sun", "--"});
  ASSERT_FALSE(bare.response.has_value());
  EXPECT_TRUE(bare.options.programArgs.empty());
}

// Without -- every extra name is another source file, not a program argument.
TEST(Tooling_Cli_OptionParser, extra_positionals_are_more_input_files) {
  auto parsed = parseBuildRun({"a.sun", "b.sun"});
  ASSERT_FALSE(parsed.response.has_value());
  EXPECT_EQ(parsed.options.inputFiles, Args({"a.sun", "b.sun"}));
}

// A flag that takes a value takes the next argument whatever it looks like.
TEST(Tooling_Cli_OptionParser, value_flags_take_the_next_argument_as_is) {
  auto parsed = parseBuildRun({"-c", "-o", "--emit-ir", "app.sun"});
  ASSERT_FALSE(parsed.response.has_value());
  EXPECT_EQ(parsed.options.outputFile, "--emit-ir");
  EXPECT_FALSE(parsed.options.shared.emitIR);
}

TEST(Tooling_Cli_OptionParser, config_input_is_a_lone_sun_config_json) {
  auto lone = parseBuildRun({"-c", "proj/sun-config.json"});
  ASSERT_FALSE(lone.response.has_value());
  EXPECT_TRUE(lone.options.configInput);

  auto withSibling = parseBuildRun({"-c", "proj/sun-config.json", "b.sun"});
  ASSERT_FALSE(withSibling.response.has_value());
  EXPECT_FALSE(withSibling.options.configInput);
}

TEST(Tooling_Cli_OptionParser, linking_is_static_unless_dynamic_or_macos) {
  auto byDefault =
      parseBuildRun({"-c", "--target", "x86_64-linux-gnu", "app.sun"});
  ASSERT_FALSE(byDefault.response.has_value());
  EXPECT_TRUE(byDefault.options.linkOptions.staticLink);

  auto dynamic = parseBuildRun(
      {"-c", "--dynamic", "--target", "x86_64-linux-gnu", "app.sun"});
  ASSERT_FALSE(dynamic.response.has_value());
  EXPECT_FALSE(dynamic.options.linkOptions.staticLink);

  auto macos =
      parseBuildRun({"-c", "--target", "arm64-apple-darwin", "app.sun"});
  ASSERT_FALSE(macos.response.has_value());
  EXPECT_FALSE(macos.options.linkOptions.staticLink);
}

// ============================================================================
// Default command: informational and invalid commands
// ============================================================================

TEST(Tooling_Cli_OptionParser, help_prints_usage_on_stderr_and_succeeds) {
  for (const char* flag : {"-h", "--help"}) {
    auto parsed = parseBuildRun({"app.sun", flag});
    ASSERT_TRUE(parsed.response.has_value());
    EXPECT_EQ(commandMessage(*parsed.response).exitCode, 0);
    EXPECT_EQ(commandMessage(*parsed.response).stream,
              CommandMessage::Stream::Err);
    EXPECT_EQ(commandMessage(*parsed.response).text, sun::cli::renderUsage());
  }
  EXPECT_TRUE(
      startsWith(sun::cli::renderUsage(), "Usage: sun [options] <script.sun>"));
}

TEST(Tooling_Cli_OptionParser, version_prints_on_stdout) {
  auto parsed = parseBuildRun({"--version"});
  ASSERT_TRUE(parsed.response.has_value());
  EXPECT_EQ(commandMessage(*parsed.response).exitCode, 0);
  EXPECT_EQ(commandMessage(*parsed.response).stream,
            CommandMessage::Stream::Out);
  EXPECT_TRUE(startsWith(commandMessage(*parsed.response).text, "sun "));
  EXPECT_EQ(commandMessage(*parsed.response).text.back(), '\n');
}

// Arguments are read left to right, so the first problem wins.
TEST(Tooling_Cli_OptionParser, unknown_option_prints_usage_and_fails) {
  auto parsed = parseBuildRun({"--bogus", "--help"});
  expectRejected(parsed.response,
                 "Unknown option: --bogus\n" + sun::cli::renderUsage());
}

/** Required option values get a specific error before execution. */
TEST(Tooling_Cli_OptionParser, value_flag_without_a_value_is_rejected) {
  for (const char* flag : {"-o", "--target", "--sysroot", "--lib-path", "-l",
                           "-L", "--moon", "--gh-token", "--path-var"}) {
    auto parsed = parseBuildRun({"app.sun", flag});
    expectRejected(parsed.response, std::string(flag) + " requires a value\n");
  }
}

TEST(Tooling_Cli_OptionParser, malformed_moon_and_path_var_are_rejected) {
  expectRejected(parseBuildRun({"--moon", "lib.moon:std=", "app.sun"}).response,
                 "Invalid --moon format: lib.moon:std=\n"
                 "Expected: path.moon or path.moon:module=alias\n");
  expectRejected(parseBuildRun({"--path-var", "novalue", "app.sun"}).response,
                 "Invalid --path-var format: novalue\n"
                 "Expected: NAME=<dir>\n");
  expectRejected(parseBuildRun({"--path-var", "=dir", "app.sun"}).response,
                 "Invalid --path-var format: =dir\n"
                 "Expected: NAME=<dir>\n");
}

TEST(Tooling_Cli_OptionParser, missing_input_file_is_rejected) {
  const std::string noInput =
      "Error: No input file specified.\n" + sun::cli::renderUsage();
  expectRejected(parseBuildRun({}).response, noInput);
  expectRejected(parseBuildRun({"-c"}).response, noInput);
  // Parsing stops at --, so the name after it is a program argument
  expectRejected(parseBuildRun({"--", "app.sun"}).response, noInput);
  expectRejected(parseBuildRun({"--emit-moon"}).response,
                 "Error: --emit-moon requires an entrypoint file\n");
}

// ============================================================================
// Default command: rejected combinations
// ============================================================================

TEST(Tooling_Cli_OptionParser, target_needs_a_build_mode) {
  const std::string message =
      "Error: --target requires --emit-obj, -c or --emit-moon (JIT execution "
      "is host-only)\n";
  expectRejected(
      parseBuildRun({"--target", "aarch64-linux-gnu", "a.sun"}).response,
      message);
  for (const char* mode : {"-c", "--emit-obj", "--emit-moon"}) {
    auto parsed =
        parseBuildRun({mode, "--target", "aarch64-linux-gnu", "a.sun"});
    EXPECT_FALSE(parsed.response.has_value()) << mode;
  }
}

TEST(Tooling_Cli_OptionParser, static_and_dynamic_exclude_each_other) {
  const std::string message =
      "Error: --static and --dynamic are mutually exclusive\n";
  expectRejected(
      parseBuildRun({"-c", "--static", "--dynamic", "a.sun"}).response,
      message);
  // Checked before "--static needs -c", so this is the message without -c too
  expectRejected(parseBuildRun({"--static", "--dynamic", "a.sun"}).response,
                 message);
}

TEST(Tooling_Cli_OptionParser, no_test_only_applies_when_linking) {
  const std::string message =
      "Error: --no-test only applies when linking an executable; use it with "
      "-c\n";
  expectRejected(parseBuildRun({"--no-test", "a.sun"}).response, message);
  expectRejected(parseBuildRun({"--emit-obj", "--no-test", "a.sun"}).response,
                 message);
  expectRejected(parseBuildRun({"--emit-moon", "--no-test", "a.sun"}).response,
                 message);
  EXPECT_FALSE(
      parseBuildRun({"-c", "--no-test", "a.sun"}).response.has_value());
}

TEST(Tooling_Cli_OptionParser, static_only_applies_when_linking) {
  const std::string message =
      "Error: --static only applies when linking; use it with -c\n";
  expectRejected(parseBuildRun({"--static", "a.sun"}).response, message);
  expectRejected(parseBuildRun({"--emit-obj", "--static", "a.sun"}).response,
                 message);
  // --dynamic has no such rule
  EXPECT_FALSE(parseBuildRun({"--dynamic", "a.sun"}).response.has_value());
}

TEST(Tooling_Cli_OptionParser, static_is_not_supported_for_macos) {
  expectRejected(parseBuildRun({"-c", "--static", "--target",
                                "arm64-apple-darwin", "a.sun"})
                     .response,
                 "Error: --static is not supported for macOS targets\n");
}

TEST(Tooling_Cli_OptionParser, force_rebuild_needs_a_build_mode) {
  expectRejected(parseBuildRun({"--force-rebuild", "a.sun"}).response,
                 "Error: --force-rebuild is about built artifacts; use it "
                 "with -c or --emit-moon\n");
  EXPECT_FALSE(parseBuildRun({"--emit-moon", "--force-rebuild", "a.sun"})
                   .response.has_value());
}

TEST(Tooling_Cli_OptionParser, config_input_rejects_moon_obj_and_output_name) {
  const std::string wrongMode =
      "Error: a sun-config.json input works with -c or plain run; libraries "
      "in its entrypoints already build their .moon bundles under -c\n";
  expectRejected(parseBuildRun({"--emit-moon", "sun-config.json"}).response,
                 wrongMode);
  expectRejected(parseBuildRun({"--emit-obj", "sun-config.json"}).response,
                 wrongMode);
  expectRejected(parseBuildRun({"-c", "-o", "out", "sun-config.json"}).response,
                 "Error: -o does not combine with a sun-config.json input; "
                 "the config's entrypoint names determine the artifacts\n");
}

// ============================================================================
// sun test
// ============================================================================

TEST(Tooling_Cli_OptionParser, test_forwards_runner_flags_in_order) {
  auto parsed = parseTest({"app.sun", "--test-filter", "geo.*",
                           "--test-sequential", "--", "z", "--bogus"});
  ASSERT_FALSE(parsed.response.has_value());
  EXPECT_EQ(parsed.options.inputFile, "app.sun");
  EXPECT_EQ(
      parsed.options.forwardedArgs,
      Args({"--test-filter", "geo.*", "--test-sequential", "z", "--bogus"}));
}

TEST(Tooling_Cli_OptionParser, test_accepts_the_shared_flags) {
  auto parsed =
      parseTest({"--debug", "-O0", "-g", "--emit-ir", "--lib-path", "build",
                 "--moon", "lib.moon", "--path-var", "A=b", "app.sun"});
  ASSERT_FALSE(parsed.response.has_value());
  const auto& shared = parsed.options.shared;
  EXPECT_TRUE(shared.debugMode);
  EXPECT_FALSE(shared.optimize);
  EXPECT_TRUE(shared.emitIR);
  EXPECT_EQ(shared.libPaths, Args({"build"}));
  EXPECT_EQ(shared.moonImports.size(), 1u);
  EXPECT_EQ(shared.pathVariables.size(), 1u);
  EXPECT_TRUE(parsed.options.forwardedArgs.empty());
}

TEST(Tooling_Cli_OptionParser, test_rejects_flags_of_the_default_command) {
  for (const Args& args : {Args{"-lm"}, Args{"--gh-token", "tok"},
                           Args{"--target", "t"}, Args{"-h"}, Args{"--help"},
                           Args{"-c"}, Args{"-o", "out"}, Args{"--version"}}) {
    Args full = args;
    full.push_back("app.sun");
    expectRejected(parseTest(full).response,
                   "Unknown option for 'sun test': " + args[0] + "\n" +
                       sun::cli::kTestUsageFull);
  }
}

TEST(Tooling_Cli_OptionParser, test_value_flag_without_a_value_is_rejected) {
  for (const char* flag :
       {"--test-filter", "--lib-path", "--moon", "--path-var"}) {
    expectRejected(parseTest({"app.sun", flag}).response,
                   std::string(flag) + " requires a value\n");
  }
}

TEST(Tooling_Cli_OptionParser, test_takes_exactly_one_entrypoint) {
  expectRejected(parseTest({}).response, sun::cli::kTestUsageBrief);
  expectRejected(parseTest({"--debug"}).response, sun::cli::kTestUsageBrief);
  expectRejected(parseTest({"a.sun", "b.sun"}).response,
                 "'sun test' takes one entrypoint file\n");
  // A malformed flag is reported ahead of the missing file
  expectRejected(parseTest({"--path-var", "novalue"}).response,
                 "Invalid --path-var format: novalue\n"
                 "Expected: NAME=<dir>\n");
}

// ============================================================================
// sun fmt
// ============================================================================

TEST(Tooling_Cli_OptionParser, fmt_collects_inputs_and_check_mode) {
  auto parsed = parseFmt({"a.sun", "--check", "src"});
  ASSERT_FALSE(parsed.response.has_value());
  EXPECT_TRUE(parsed.options.checkMode);
  EXPECT_EQ(parsed.options.inputs, Args({"a.sun", "src"}));

  EXPECT_FALSE(parseFmt({"a.sun"}).options.checkMode);
  EXPECT_FALSE(parseFmt({"a.sun"}).options.noIgnore);
  EXPECT_TRUE(parseFmt({"--no-ignore", "a.sun"}).options.noIgnore);
}

TEST(Tooling_Cli_OptionParser, fmt_help_succeeds_and_mistakes_exit_with_two) {
  auto help = parseFmt({"--help"});
  ASSERT_TRUE(help.response.has_value());
  EXPECT_EQ(commandMessage(*help.response).exitCode, 0);
  EXPECT_EQ(commandMessage(*help.response).stream, CommandMessage::Stream::Err);
  EXPECT_EQ(commandMessage(*help.response).text, sun::cli::kFmtUsage);

  expectRejected(parseFmt({"--bogus", "a.sun"}).response,
                 "Unknown fmt option: --bogus\n", /*exitCode=*/2);
  expectRejected(parseFmt({"--"}).response, "Unknown fmt option: --\n",
                 /*exitCode=*/2);
  expectRejected(parseFmt({}).response, sun::cli::kFmtUsage, /*exitCode=*/2);
  expectRejected(parseFmt({"--check"}).response, sun::cli::kFmtUsage,
                 /*exitCode=*/2);
}

/** Source refresh is explicit and only applies to configured builds. */
TEST(Tooling_Cli_OptionParser, refresh_sources_requires_config_build) {
  auto parsed = parseBuildRun({"-c", "--refresh-sources", "sun-config.json"});
  EXPECT_FALSE(parsed.response);
  EXPECT_TRUE(parsed.options.refreshSources);
  expectRejected(parseBuildRun({"--refresh-sources", "a.sun"}).response,
                 "Error: --refresh-sources requires -c sun-config.json\n");
  expectRejected(parseBuildRun({"-c", "--refresh-sources", "a.sun"}).response,
                 "Error: --refresh-sources requires -c sun-config.json\n");
}

/** Bundle names are opaque CLI values for direct and config builds. */
TEST(VersionNameOptions, AcceptsOpaqueAndEmptyNames) {
  for (const auto& name : {"v1.0.0", "nightly candidate", ""}) {
    auto direct =
        parseBuildRun({"--emit-moon", "lib.sun", "--version-name", name});
    ASSERT_FALSE(direct.response);
    EXPECT_EQ(direct.options.versionName, name);
    auto config =
        parseBuildRun({"-c", "sun-config.json", "--version-name", name});
    ASSERT_FALSE(config.response);
    EXPECT_EQ(config.options.versionName, name);
  }
  EXPECT_TRUE(
      parseBuildRun({"--emit-moon", "lib.sun"}).options.versionName.empty());
}

/** A missing version-name argument produces a useful diagnostic. */
TEST(VersionNameOptions, RejectsMissingName) {
  auto parsed = parseBuildRun({"--emit-moon", "lib.sun", "--version-name"});
  ASSERT_TRUE(parsed.response);
  EXPECT_NE(commandMessage(*parsed.response).text.find("requires a value"),
            std::string::npos);
}

/** A local identity override belongs to one directly compiled artifact. */
TEST(ArtifactIdOptions, AcceptsSingleDirectCompilation) {
  for (const auto& mode : {"-c", "--emit-moon", "--emit-obj"}) {
    auto parsed = parseBuildRun({mode, "source.sun", "--id", "public_api"});
    ASSERT_FALSE(parsed.response);
    EXPECT_EQ(parsed.options.artifactId, "public_api");
  }
}

/** Overrides cannot rename configured products or ambiguous multi-file jobs. */
TEST(ArtifactIdOptions, RejectsInvalidOverrideContexts) {
  for (const auto& args :
       {Args{"-c", "sun-config.json", "--id", "other"},
        Args{"-c", "a.sun", "b.sun", "--id", "other"},
        Args{"a.sun", "--id", "other"}, Args{"-c", "a.sun", "--id", ""},
        Args{"-c", "a.sun", "--id"}}) {
    auto parsed = parseBuildRun(args);
    ASSERT_TRUE(parsed.response);
    EXPECT_NE(commandMessage(*parsed.response).text.find("--id"),
              std::string::npos);
  }
}

/** Worker options accept conventional and descriptive spellings. */
TEST(Tooling_Cli_OptionParser, worker_limit_spellings) {
  for (const Args& args :
       {Args{"--jobs", "4", "main.sun"}, Args{"--jobs=4", "main.sun"},
        Args{"-j4", "main.sun"}, Args{"-j", "4", "main.sun"},
        Args{"--num-workers=4", "main.sun"}}) {
    auto parsed = parseBuildRun(args);
    EXPECT_FALSE(parsed.response.has_value());
    EXPECT_EQ(parsed.options.shared.numWorkers, 4u);
  }
}

/** Explicit auto is distinct from inheriting an environment override. */
TEST(Tooling_Cli_OptionParser, automatic_workers) {
  auto defaults = parseBuildRun({"main.sun"});
  EXPECT_FALSE(defaults.options.shared.numWorkers.has_value());
  auto automatic = parseBuildRun({"--jobs=auto", "main.sun"});
  EXPECT_FALSE(automatic.response.has_value());
  EXPECT_EQ(automatic.options.shared.numWorkers, 0u);
}

/** Invalid worker limits fail during argument parsing. */
TEST(Tooling_Cli_OptionParser, rejects_invalid_workers) {
  for (const auto* value : {"0", "-1", "257", "4x", "", "4294967296"}) {
    auto parsed = parseBuildRun({"--jobs", value, "main.sun"});
    EXPECT_TRUE(parsed.response.has_value()) << value;
  }
}

/** Partition size accepts a positive instruction budget, independently of jobs.
 */
TEST(Tooling_Cli_OptionParser, partition_size) {
  for (const Args& args : {Args{"--partition-size", "5000", "main.sun"},
                           Args{"--partition-size=5000", "main.sun"}}) {
    auto parsed = parseBuildRun(args);
    ASSERT_FALSE(parsed.response.has_value());
    EXPECT_EQ(parsed.options.shared.partitionSize, 5000u);
    EXPECT_FALSE(parsed.options.shared.numWorkers.has_value());
  }
}

/** Invalid partition sizes fail before compilation. */
TEST(Tooling_Cli_OptionParser, rejects_invalid_partition_sizes) {
  for (const auto* value : {"0", "-1", "auto", "4x", "", "4294967296"}) {
    auto parsed = parseBuildRun({"--partition-size", value, "main.sun"});
    EXPECT_TRUE(parsed.response.has_value()) << value;
  }
}
