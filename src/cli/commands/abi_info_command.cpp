/** Displays the compiler ABI support information. */
#include "cli/commands/abi_info_command.h"

#include "cli/command_support.h"

/** Executes parsed commands through their common interface. */
namespace sun::cli::commands {
int AbiInfoCommand::run() const { return reportCommandMessage(message_); }
}  // namespace sun::cli::commands
