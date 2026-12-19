/** Defines the execution interface shared by all Sun commands. */
#pragma once

/** Represents parsed commands and their execution behavior. */
namespace sun::cli::commands {
/**
 * Executes a command independently of how its arguments were parsed.
 *
 * For example, `sun build` runs a BuildCommand through this interface.
 */
class BaseCommand {
 public:
  /** Allows derived commands to be destroyed through the common interface. */
  virtual ~BaseCommand() = default;

  /** Performs the requested action and returns its process exit status. */
  virtual int run() const = 0;
};
}  // namespace sun::cli::commands
