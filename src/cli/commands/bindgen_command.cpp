/** Generates explicit C bindings from a parsed command. */
#include "cli/commands/bindgen_command.h"

#include <exception>
#include <string>
#include <vector>

#include "cli/command_support.h"
#include "cli/sun_command.h"
#include "driver/c_bindings.h"
#include "support/error.h"

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli::commands {
/** Generates bindings from validated command options. */
int BindgenCommand::run() const {
  const auto& options = options_;
  try {
    sun::driver::generateCBinding(options);
    return 0;
  } catch (const sun::support::SunError& error) {
    return reportSunError(error);
  } catch (const std::exception& error) {
    return reportUnexpectedError(error);
  }
}

/** Parses the legacy argument interface and executes bindgen options. */
int runBindgenCommand(const std::vector<std::string>& args) {
  std::vector<std::string> commandArgs{"bindgen"};
  commandArgs.insert(commandArgs.end(), args.begin(), args.end());
  return dispatchSunCommand(parseSunCommand(commandArgs));
}

}  // namespace sun::cli::commands
