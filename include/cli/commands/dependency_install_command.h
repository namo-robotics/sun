/** Declares the owning representation of the dep command. */
#pragma once

#include <utility>

#include "cli/command_options.h"
#include "cli/commands/base_command.h"

/** Represents a parsed Sun command and its owned options. */
namespace sun::cli::commands {
/**
 * Installs dependencies with parsed selection and confirmation options.
 *
 * For example, `sun dep install --dry-run`.
 */
class DependencyInstallCommand final : public BaseCommand {
 public:
  /** Takes ownership of the parsed options without executing the command. */
  explicit DependencyInstallCommand(ConfigCommandOptions options)
      : options_(std::move(options)) {}

  /** Exposes this command's parsed options without permitting mutation. */
  const ConfigCommandOptions& options() const { return options_; }

  /** Executes this command and returns its process exit status. */
  int run() const override;

 private:
  ConfigCommandOptions options_;
};

/** Installs selected config dependencies only on explicit user request. */
int runDependencyCommand(const std::vector<std::string>& args);

}  // namespace sun::cli::commands
