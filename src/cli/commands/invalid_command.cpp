/** Reports invalid arguments and returns their failure status. */
#include "cli/commands/invalid_command.h"

#include "cli/command_support.h"

/** Executes parsed commands through their common interface. */
namespace sun::cli::commands {
int InvalidCommand::run() const { return reportCommandMessage(message_); }
}  // namespace sun::cli::commands
