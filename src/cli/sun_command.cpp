/** Dispatches parsed commands through their common execution interface. */
#include "cli/sun_command.h"

#include <variant>

#include "cli/command_message.h"
#include "cli/command_response.h"
#include "cli/commands/base_command.h"

/** Executes commands without interpreting their arguments or purpose. */
namespace sun::cli {
int dispatchSunCommand(const ParsedSunCommand& parsedCommand) {
  return std::visit(
      /** Executes normal, informational, and invalid commands identically. */
      [](const commands::BaseCommand& command) { return command.run(); },
      parsedCommand);
}

int runCommandResponse(const CommandResponse& response) {
  return std::visit(
      /** Executes an option parser's selected response command. */
      [](const commands::BaseCommand& command) { return command.run(); },
      response);
}

const CommandMessage& commandMessage(const CommandResponse& response) {
  return std::visit(
      /** Borrows prepared output without executing its command. */
      [](const auto& command) -> const CommandMessage& {
        return command.message();
      },
      response);
}
}  // namespace sun::cli
