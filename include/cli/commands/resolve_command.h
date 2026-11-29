/** Declares the owning representation of the resolve command. */
#pragma once

#include <utility>

#include "cli/command_options.h"
#include "cli/commands/base_command.h"

/** Represents a parsed Sun command and its owned options. */
namespace sun::cli::commands {
/**
 * Resolves the dependency selected by its parsed config options.
 *
 * For example, `sun resolve --dependency example/helper`.
 */
class ResolveCommand final : public BaseCommand {
 public:
  /** Takes ownership of the parsed options without executing the command. */
  explicit ResolveCommand(ConfigCommandOptions options)
      : options_(std::move(options)) {}

  /** Exposes this command's parsed options without permitting mutation. */
  const ConfigCommandOptions& options() const { return options_; }

  /** Executes this command and returns its process exit status. */
  int run() const override;

 private:
  ConfigCommandOptions options_;
};

/** Resolves a dependency through the selected graph and prints its root as
 * JSON. */
int runResolveCommand(const std::vector<std::string>& args);

}  // namespace sun::cli::commands
