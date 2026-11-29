// fmt_command.h — `sun fmt`, the source formatter command.

#pragma once

#include <string>
#include <utility>
#include <vector>

#include "cli/commands/base_command.h"
#include "cli/options.h"

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli::commands {

/**
 * sun fmt [--check] [--no-ignore] <file.sun|sun-config.json|directory>...
 * Formats files in place; directories are searched recursively for .sun
 * files and sun-config.json. With --check nothing is rewritten and files that
 * would change are listed instead. Every file is processed before exiting. Exit
 * codes: 0 = clean/formatted, 1 = --check found differences, 2 = parse or I/O
 * error. `args` are the arguments after `fmt`.
 */
int runFmtCommand(const std::vector<std::string>& args);

/**
 * Formats sources using its parsed paths and formatting options.
 *
 * For example, `sun fmt --check src`.
 */
class FmtCommand final : public BaseCommand {
 public:
  /** Takes ownership of the parsed options without executing the command. */
  explicit FmtCommand(FmtOptions options) : options_(std::move(options)) {}

  /** Exposes this command's parsed options without permitting mutation. */
  const FmtOptions& options() const { return options_; }

  /** Executes this command and returns its process exit status. */
  int run() const override;

 private:
  FmtOptions options_;
};

}  // namespace sun::cli::commands
