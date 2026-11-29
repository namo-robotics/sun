/** Displays the requested command help. */
#include "cli/commands/help_command.h"

#include "cli/command_support.h"

/** Executes parsed commands through their common interface. */
namespace sun::cli::commands {
int HelpCommand::run() const { return reportCommandMessage(message_); }
}  // namespace sun::cli::commands
