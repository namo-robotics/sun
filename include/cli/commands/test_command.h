// test_command.h — `sun test`, which runs a program's test functions.

#pragma once

#include <string>
#include <utility>
#include <vector>

#include "cli/commands/base_command.h"
#include "cli/options.h"

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli::commands {

/**
 * sun test [options] <script.sun> [-- args...]
 * Compiles the entrypoint with tests enabled and JIT-runs the synthesized
 * runner. --test-sequential, --test-filter &lt;pattern&gt; and everything after
 * -- are forwarded to the runner's main. A sun-config.json as the entrypoint
 * runs every configured entrypoint's tests in turn. Returns 0 only when
 * every test passed. `args` are the arguments after `test`.
 */
int runTestCommand(const std::vector<std::string>& args);

/**
 * Runs tests using its parsed entrypoint and runner options.
 *
 * For example, `sun test main.sun`.
 */
class TestCommand final : public BaseCommand {
 public:
  /** Takes ownership of the parsed options without executing the command. */
  explicit TestCommand(TestOptions options) : options_(std::move(options)) {}

  /** Exposes this command's parsed options without permitting mutation. */
  const TestOptions& options() const { return options_; }

  /** Executes this command and returns its process exit status. */
  int run() const override;

 private:
  TestOptions options_;
};

}  // namespace sun::cli::commands
