/** Represents commands selected by option parsers instead of executable inputs.
 */
#pragma once

#include <variant>

#include "cli/commands/abi_info_command.h"
#include "cli/commands/help_command.h"
#include "cli/commands/invalid_command.h"
#include "cli/commands/version_command.h"

/** Shares informational and invalid commands between argument parsers. */
namespace sun::cli {
/** Holds an informational command or a command that reports invalid arguments.
 */
using CommandResponse =
    std::variant<commands::HelpCommand, commands::VersionCommand,
                 commands::AbiInfoCommand, commands::InvalidCommand>;

/** Executes the informational or invalid command returned by an option parser.
 */
int runCommandResponse(const CommandResponse& response);

/** Returns the prepared output without executing the response command. */
const CommandMessage& commandMessage(const CommandResponse& response);
}  // namespace sun::cli
