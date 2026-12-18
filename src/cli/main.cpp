/** Parses the process command line before dispatching a command object. */
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "cli/command_support.h"
#include "cli/option_parser.h"
#include "cli/sun_command.h"
#include "support/display_path.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_session.h"
#include "support/timing/timing_stage.h"

using sun::support::TimingStage;
/** Short name for the centrally defined timing stages. */
namespace TimingStages = sun::support::timing_stages;

/**
 * Entry point for the Sun compiler's command-line interface.
 * Parses the process arguments into a command object and runs it, using the
 * working directory as the base for displayed paths when it is available.
 * For example, `sun build` selects the project build command. Help, version
 * requests, and invalid arguments are also handled by command objects.
 *
 * @param argc Number of process arguments, including the executable name.
 * @param argv Process arguments, with the executable name at index zero.
 * @return The selected command's exit code: zero on success, nonzero on
 * failure.
 */
int main(int argc, char* argv[]) {
  std::vector<std::string> args =
      argc > 1 ? std::vector<std::string>(argv + 1, argv + argc)
               : std::vector<std::string>{};
  sun::support::TimingSession timings(sun::cli::extractStageTimingOption(args));
  int exitCode;
  {
    TimingStage commandSetupTiming(TimingStages::CommandSetup);
    sun::cli::configureTimingEnvironmentForChildren(timings.directory());
    const auto parsedCommand = sun::cli::parseSunCommand(args);
    // Display formatting must not prevent help or diagnostics from running.
    std::error_code pathError;
    sun::support::DisplayPathScope displayPaths(
        std::filesystem::current_path(pathError));
    commandSetupTiming.finish();
    exitCode = sun::cli::dispatchSunCommand(parsedCommand);
  }
  timings.finish(exitCode);
  return exitCode;
}
