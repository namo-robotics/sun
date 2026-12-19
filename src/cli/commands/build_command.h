/** Declares the owning representation of the build command. */
#pragma once

#include <utility>

#include "cli/command_options.h"
#include "cli/commands/base_command.h"

/** Represents a parsed Sun command and its owned options. */
namespace sun::cli::commands {
/**
 * Builds the projects selected by its parsed config options.
 *
 * For example, `sun build --entrypoint app`.
 */
class BuildCommand final : public BaseCommand {
 public:
  /** Takes ownership of the parsed options without executing the command. */
  explicit BuildCommand(ConfigCommandOptions options)
      : options_(std::move(options)) {}

  /** Exposes this command's parsed options without permitting mutation. */
  const ConfigCommandOptions& options() const { return options_; }

  /** Executes this command and returns its process exit status. */
  int run() const override;

 private:
  ConfigCommandOptions options_;
};

/** Resolves sun build arguments and invokes the ordinary config build path. */
int runBuildCommand(const std::vector<std::string>& args);

}  // namespace sun::cli::commands
