/** Executes the default command after argument parsing has completed. */
#include "cli/commands/run_command.h"

#include "cli/command_support.h"
#include "cli/commands/bundle_command.h"
#include "cli/commands/compile_command.h"
#include "cli/commands/config_build_command.h"
#include "cli/commands/jit_command.h"

/** Executes parsed compiler commands. */
namespace sun::cli::commands {
int RunCommand::run() const {
  const auto& options = options_;
  applyBuildRunSettings(options);
  configureProductCompiler(options);

  if (options.emitMoon) {
    return runBundleCommand(options);
  }
  if (options.compileMode && options.configInput) {
    return runConfigBuildCommand(options);
  }
  if (options.compileMode) {
    return runCompileCommand(options);
  }
  return runJitCommand(options);
}

}  // namespace sun::cli::commands
