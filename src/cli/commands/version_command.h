/** Displays the compiler version. */
#pragma once

#include <utility>

#include "cli/command_message.h"
#include "cli/commands/base_command.h"

/** Represents parsed commands and their execution behavior. */
namespace sun::cli::commands {
/**
 * Displays the compiler version.
 *
 * For example, `sun --version`.
 */
class VersionCommand final : public BaseCommand {
 public:
  /** Owns the output prepared during parsing without printing it. */
  explicit VersionCommand(CommandMessage message)
      : message_(std::move(message)) {}

  /** Returns the output that this command will print. */
  const CommandMessage& message() const { return message_; }

  /** Prints this command's output and returns its process exit status. */
  int run() const override;

 private:
  CommandMessage message_;
};
}  // namespace sun::cli::commands
