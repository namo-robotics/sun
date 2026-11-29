/** Declares the owning representation of the dependency-path command. */
#pragma once

#include <utility>

#include "cli/command_options.h"
#include "cli/commands/base_command.h"

/** Represents a parsed Sun command and its owned options. */
namespace sun::cli::commands {
/**
 * Looks up the dependency selected by its parsed build-context options.
 *
 * For example, `sun dependency-path example/helper` inside a custom build
 * script.
 */
class DependencyPathCommand final : public BaseCommand {
 public:
  /** Takes ownership of the parsed options without executing the command. */
  explicit DependencyPathCommand(DependencyPathOptions options)
      : options_(std::move(options)) {}

  /** Exposes this command's parsed options without permitting mutation. */
  const DependencyPathOptions& options() const { return options_; }

  /** Executes this command and returns its process exit status. */
  int run() const override;

 private:
  DependencyPathOptions options_;
};

/** Prints a pre-resolved dependency root from the inherited script context. */
int runDependencyPathCommand(const std::vector<std::string>& args);

}  // namespace sun::cli::commands
