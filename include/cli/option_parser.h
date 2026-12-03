// option_parser.h — turn `sun` command-line arguments into option structs.
//
// Parsing reads arguments without printing or changing global state. Help,
// version, ABI information, and invalid arguments produce command objects;
// otherwise the parsed options are ready for the requested operation.
//
// Arguments are the ones after the command: for `sun -c app.sun` that is
// {"-c", "app.sun"}, for `sun test app.sun` it is {"app.sun"}.

#pragma once

#include <optional>
#include <string>
#include <vector>

#include "cli/command_options.h"
#include "cli/command_response.h"
#include "cli/options.h"

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli {

/** Removes the global timing flag before command parsing.
 * For example, {"build", "--time-stages"} becomes {"build"}.
 * @param args Command arguments; option values and arguments after -- are
 * preserved.
 * @return Whether --time-stages was present as an option. */
bool extractStageTimingOption(std::vector<std::string>& args);

/**
 * Parse the default command (run, compile or bundle) and check the result
 * with validateBuildRunOptions.
 */
std::optional<CommandResponse> parseBuildRunArguments(
    const std::vector<std::string>& args, BuildRunOptions& options);

/**
 * Find the first combination of flags that makes no sense, such as --static
 * without -c. Returns nothing when the options are consistent.
 */
std::optional<CommandResponse> validateBuildRunOptions(
    const BuildRunOptions& options);

/**
 * Parse `sun test`.
 */
std::optional<CommandResponse> parseTestArguments(
    const std::vector<std::string>& args, TestOptions& options);

/**
 * Parse `sun fmt`.
 */
std::optional<CommandResponse> parseFmtArguments(
    const std::vector<std::string>& args, FmtOptions& options);

/** Converts compiler arguments to ordered settings without requiring an input.
 */
std::optional<CommandResponse> parseCompilerAssignments(
    const std::vector<std::string>& args,
    std::vector<CompilerAssignment>& assignments);

/** Applies converted settings in order, reporting conflicting output modes. */
std::optional<CommandResponse> applyCompilerAssignments(
    const std::vector<CompilerAssignment>& assignments,
    BuildRunOptions& options);

/** Derives target and input defaults, then validates the complete options. */
std::optional<CommandResponse> finalizeBuildRunOptions(
    BuildRunOptions& options);

}  // namespace sun::cli
