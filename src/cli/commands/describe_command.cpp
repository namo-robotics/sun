/** Implements the parsed describe command. */
#include "cli/commands/describe_command.h"

#include <string>
#include <vector>

#include "cli/sun_command.h"
#include "config_command_support.h"

/** Executes parsed Sun commands. */
namespace sun::cli::commands {
int DescribeCommand::run() const {
  return detail::executeConfigCommand(options_, detail::ConfigAction::Describe);
}

int runDescribeCommand(const std::vector<std::string>& args) {
  std::vector<std::string> commandArgs{"describe"};
  commandArgs.insert(commandArgs.end(), args.begin(), args.end());
  return dispatchSunCommand(parseSunCommand(commandArgs));
}

}  // namespace sun::cli::commands
