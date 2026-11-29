/** Displays the compiler version. */
#include "cli/commands/version_command.h"

#include "cli/command_support.h"

/** Executes parsed commands through their common interface. */
namespace sun::cli::commands {
int VersionCommand::run() const { return reportCommandMessage(message_); }
}  // namespace sun::cli::commands
