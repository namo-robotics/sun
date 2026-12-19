/** Declares the owning representation of the build-compile command. */
#pragma once

#include <utility>

#include "cli/command_options.h"
#include "cli/commands/base_command.h"

/** Represents a parsed Sun command and its owned options. */
namespace sun::cli::commands {
/**
 * Compiles a custom target with its parsed compiler and linker overrides.
 *
 * For example, `sun build-compile --dynamic` inside a custom build script.
 */
class BuildCompileCommand final : public BaseCommand {
 public:
  /** Takes ownership of the parsed options without executing the command. */
  explicit BuildCompileCommand(BuildCompileOptions options)
      : options_(std::move(options)) {}

  /** Exposes this command's parsed options without permitting mutation. */
  const BuildCompileOptions& options() const { return options_; }

  /** Executes this command and returns its process exit status. */
  int run() const override;

 private:
  BuildCompileOptions options_;
};

/** Compiles the current script target with inherited settings and extra flags.
 */
int runBuildCompileCommand(const std::vector<std::string>& args);

}  // namespace sun::cli::commands
