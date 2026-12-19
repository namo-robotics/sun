// test_command.cpp — `sun test`, which runs a program's test functions.

#include "cli/commands/test_command.h"

#include <cstdint>
#include <exception>
#include <filesystem>
#include <string>
#include <variant>
#include <vector>

#include "cli/command_support.h"
#include "cli/options.h"
#include "cli/program_arguments.h"
#include "cli/sun_command.h"
#include "driver/driver.h"
#include "driver/git_source.h"
#include "driver/sun_config.h"
#include "llvm/Support/raw_ostream.h"
#include "support/display_path.h"
#include "support/error.h"

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli::commands {

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/**
 * Compile one entrypoint with tests enabled and JIT-run the synthesized
 * runner. Returns zero when every selected test passed, including an empty
 * suite.
 */
int runTestEntrypoint(const std::string& inputFile,
                      const TestOptions& options) {
  // The runner reads its flags from main(argc, argv), argv[0] being the
  // entrypoint file, same as ordinary JIT execution.
  ProgramArguments programArgs(inputFile, options.forwardedArgs);

  try {
    auto driver = sun::driver::Driver::createForJIT(
        "main_module", /*debugInfo=*/true, options.shared.optimize,
        resolveExceptionTraceDepth(options.shared, inputFile));
    driver->setTestHandling(sun::driver::Driver::TestHandling::Compile);
    driver->setDumpIR(options.shared.emitIR);
    if (options.shared.debugMode) {
      driver->setDebugMode(true, inputFile);
    }
    driver->setMoonImports(options.shared.moonImports);
    auto result =
        driver->executeFile(inputFile, programArgs.argc(), programArgs.argv());
    // The runner returns 0 when every test passed, 1 otherwise
    if (auto* code = std::get_if<int32_t>(&result)) {
      return *code;
    }
  } catch (const sun::support::SunError& e) {
    return reportSunError(e);
  } catch (const std::exception& e) {
    return reportUnexpectedError(e);
  }
  return 0;
}

/**
 * Run the tests of every entrypoint a config declares, in turn. Returns 0
 * only when every suite passes.
 */
int runConfigTests(const TestOptions& options) {
  sun::support::DisplayPathScope displayPaths(
      std::filesystem::absolute(options.inputFile).parent_path());
  try {
    sun::driver::SunConfig config = loadConfigInput(options.inputFile);
    int failures = 0;
    for (const auto& entry : config.entrypoints) {
      DependencyPathVariables dependencyVariables(config, entry);
      if (config.entrypoints.size() > 1) {
        // Flushed so the header lands before the runner's own stdout.
        llvm::outs() << "== " << sun::support::displayPath(entry.path)
                     << " ==\n";
        llvm::outs().flush();
      }
      auto selectedOptions = options;
      if (!selectedOptions.shared.exceptionTraceDepth) {
        selectedOptions.shared.exceptionTraceDepth = config.exceptionTraceDepth;
      }
      if (runTestEntrypoint(entry.path, selectedOptions) != 0) {
        failures++;
      }
    }
    return failures > 0 ? 1 : 0;
  } catch (const sun::support::SunError& e) {
    return reportSunError(e);
  }
}

}  // namespace

/** Runs the test command and returns its process exit status. */
int TestCommand::run() const {
  const auto& options = options_;
  try {
    applySharedSettings(options.shared);
    sun::driver::GitDependencyBuildScope dependencyScope(
        true, options.shared.optimize, false, false,
        resolveExceptionTraceDepth(options.shared, options.inputFile));

    if (isConfigInput(options.inputFile)) {
      return runConfigTests(options);
    }
    return runTestEntrypoint(options.inputFile, options);
  } catch (const sun::support::SunError& error) {
    return reportSunError(error);
  }
}

/** Parses the legacy argument interface and executes test options. */
int runTestCommand(const std::vector<std::string>& args) {
  std::vector<std::string> commandArgs{"test"};
  commandArgs.insert(commandArgs.end(), args.begin(), args.end());
  return dispatchSunCommand(parseSunCommand(commandArgs));
}

}  // namespace sun::cli::commands
