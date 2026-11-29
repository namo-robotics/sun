/** Declares the owning representation of the describe command. */
#pragma once

#include <utility>

#include "cli/command_options.h"
#include "cli/commands/base_command.h"

/** Represents a parsed Sun command and its owned options. */
namespace sun::cli::commands {
/**
 * Describes projects selected by its parsed config options.
 *
 * For example, `sun describe --field build_root`.
 */
class DescribeCommand final : public BaseCommand {
 public:
  /** Takes ownership of the parsed options without executing the command. */
  explicit DescribeCommand(ConfigCommandOptions options)
      : options_(std::move(options)) {}

  /** Exposes this command's parsed options without permitting mutation. */
  const ConfigCommandOptions& options() const { return options_; }

  /** Executes this command and returns its process exit status. */
  int run() const override;

 private:
  ConfigCommandOptions options_;
};

/** Prints resolved project paths without compiling or downloading dependencies.
 */
int runDescribeCommand(const std::vector<std::string>& args);

}  // namespace sun::cli::commands
