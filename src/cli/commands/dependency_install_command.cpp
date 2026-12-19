/** Implements the parsed dependency install command. */
#include "cli/commands/dependency_install_command.h"

#include <string>
#include <vector>

#include "cli/sun_command.h"
#include "config_command_support.h"

/** Executes parsed Sun commands. */
namespace sun::cli::commands {
int DependencyInstallCommand::run() const {
  return detail::executeConfigCommand(options_, detail::ConfigAction::Install);
}

int runDependencyCommand(const std::vector<std::string>& args) {
  std::vector<std::string> commandArgs{"dep"};
  commandArgs.insert(commandArgs.end(), args.begin(), args.end());
  return dispatchSunCommand(parseSunCommand(commandArgs));
}

}  // namespace sun::cli::commands
