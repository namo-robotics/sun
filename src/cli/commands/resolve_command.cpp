/** Implements the parsed resolve command. */
#include "cli/commands/resolve_command.h"

#include <string>
#include <vector>

#include "cli/sun_command.h"
#include "config_command_support.h"

/** Executes parsed Sun commands. */
namespace sun::cli::commands {
int ResolveCommand::run() const {
  return detail::executeConfigCommand(options_, detail::ConfigAction::Resolve);
}

int runResolveCommand(const std::vector<std::string>& args) {
  std::vector<std::string> commandArgs{"resolve"};
  commandArgs.insert(commandArgs.end(), args.begin(), args.end());
  return dispatchSunCommand(parseSunCommand(commandArgs));
}

}  // namespace sun::cli::commands
