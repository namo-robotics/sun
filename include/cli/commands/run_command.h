/** Declares the default Sun run, compile, or bundle command. */
#pragma once

#include <utility>

#include "cli/commands/base_command.h"
#include "cli/options.h"

/** Runs a direct compiler command using parsed options. */
namespace sun::cli::commands {
/**
 * Runs, compiles, or bundles the inputs selected by its parsed options.
 *
 * For example, `sun main.sun` runs a program; `sun -c main.sun` compiles
 * it.
 */
class RunCommand final : public BaseCommand {
 public:
  /** Takes ownership of the parsed options without executing the command. */
  explicit RunCommand(BuildRunOptions options) : options_(std::move(options)) {}

  /** Exposes this command's parsed options without permitting mutation. */
  const BuildRunOptions& options() const { return options_; }

  /** Executes this command and returns its process exit status. */
  int run() const override;

 private:
  BuildRunOptions options_;
};

}  // namespace sun::cli::commands
