#pragma once

#include <string>
#include <utility>
#include <vector>

#include "cli/commands/base_command.h"
#include "driver/c_bindings.h"

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli::commands {
/** Generates explicit Sun binding files from selected C header declarations. */
int runBindgenCommand(const std::vector<std::string>& arguments);

/**
 * Generates C bindings using its parsed header and generation options.
 *
 * For example:
 * @code{.sh}
 * sun bindgen api.h --target x86_64-unknown-linux-gnu --module api \
 *   --allow Widget --output api.sun
 * @endcode
 */
class BindgenCommand final : public BaseCommand {
 public:
  /** Takes ownership of the parsed options without executing the command. */
  explicit BindgenCommand(sun::driver::CBindingOptions options)
      : options_(std::move(options)) {}

  /** Exposes this command's parsed options without permitting mutation. */
  const sun::driver::CBindingOptions& options() const { return options_; }

  /** Executes this command and returns its process exit status. */
  int run() const override;

 private:
  sun::driver::CBindingOptions options_;
};

}  // namespace sun::cli::commands
