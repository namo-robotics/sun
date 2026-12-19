// command_support.h — small helpers that more than one `sun` command needs.
//
// The commands share a few chores: recognising a sun-config.json given in
// place of an entrypoint, pointing the library search at the folders the user
// named, and printing errors the same way everywhere.

#pragma once

#include <exception>
#include <string>

#include "cli/command_message.h"
#include "cli/options.h"
#include "driver/sun_config.h"
#include "support/error.h"

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli {

/** Applies consuming-project variables during a Git entrypoint build only. */
class DependencyPathVariables {
 public:
  /** Saves the previous overrides and selects this entrypoint's project values.
   */
  DependencyPathVariables(const sun::driver::SunConfig& config,
                          const sun::driver::ConfigEntrypoint& entry);
  /** Restores the overrides that were active before this entrypoint. */
  ~DependencyPathVariables();
  /** Prevents duplicating the responsibility to restore overrides. */
  DependencyPathVariables(const DependencyPathVariables&) = delete;
  /** Prevents replacing a scope responsible for restoring overrides. */
  DependencyPathVariables& operator=(const DependencyPathVariables&) = delete;

 private:
  std::map<std::string, std::string> previous_;
};

/**
 * True when the input argument is a sun-config.json rather than a .sun
 * entrypoint. A config with an entrypoints list stands in for its
 * entrypoints on the command line.
 */
bool isConfigInput(const std::string& input);

/**
 * Parse the config named on the command line and insist it declares
 * entrypoints — without them there is nothing to stand in for. Resolves Git
 * sources and applies project paths to builds outside the project directory.
 * refreshSources fetches a fresh revision even when a checkout is cached.
 */
sun::driver::SunConfig loadConfigInput(const std::string& input,
                                       const std::string& targetTriple = "",
                                       bool refreshSources = false);

/** Shares the resolved report directory with child compiler processes.
 * For example, a child launched from a package directory still writes reports
 * to the parent's absolute timing directory. Environment update failures warn
 * without preventing the command from running.
 * @param directory Resolved absolute report directory, or empty when disabled.
 */
void configureTimingEnvironmentForChildren(const std::string& directory);

/**
 * Put the shared options into effect: define the path variables, then set up
 * the library search from the environment and the --lib-path folders.
 */
void applySharedSettings(const SharedOptions& shared);

/** Selects explicit trace depth before the nearest project's depth or the
 * default. */
unsigned resolveExceptionTraceDepth(const SharedOptions& shared,
                                    const std::string& input,
                                    const std::string& target = "");

/**
 * Put the default command's options into effect: the GitHub token, the
 * target the library search is for, and the shared settings.
 */
void applyBuildRunSettings(const BuildRunOptions& options);

/**
 * Print a command's text verbatim on its stream and return its exit code.
 */
int reportCommandMessage(const CommandMessage& message);

/**
 * Print a compile error and return the failing exit code.
 */
int reportSunError(const sun::support::SunError& error);

/**
 * Print any other exception, marked as an error, and return the failing exit
 * code.
 */
int reportUnexpectedError(const std::exception& error);

}  // namespace sun::cli
