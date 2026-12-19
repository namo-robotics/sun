// bundle_command.cpp — `sun --emit-moon`, which builds a .moon library.

#include "cli/commands/bundle_command.h"

#include <exception>
#include <filesystem>
#include <string>

#include "cli/command_support.h"
#include "cli/options.h"
#include "driver/git_source.h"
#include "llvm/Support/raw_ostream.h"
#include "moon_bundling/moon_builder.h"
#include "support/display_path.h"
#include "support/error.h"
#include "support/terminal.h"

using sun::moon_bundling::MoonBuildOptions;

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli::commands {

/** Builds a compiled Moon library from an entrypoint and bundle settings. */
int buildMoonBundle(const std::string& entrypoint,
                    const std::filesystem::path& outputPath,
                    const MoonBuildOptions& buildOptions) {
  try {
    auto report = sun::moon_bundling::MoonBuilder::build(entrypoint, outputPath,
                                                         buildOptions);
    if (report.upToDate) {
      return 0;
    }
    for (const auto& f : report.sunFiles) {
      sun::support::logPathMessage("debug", "  Including: ", f);
    }
    for (const auto& p : report.protoFiles) {
      sun::support::logPathMessage("debug", "  Including proto: ", p);
    }
    for (const auto& m : report.moonImports) {
      sun::support::logPathMessage("debug", "  Moon import: ", m.path);
    }
    return 0;
  } catch (const sun::support::SunError& e) {
    llvm::errs() << e.what() << "\n";
    return 1;
  } catch (const std::exception& e) {
    sun::support::messageStream("error") << e.what() << "\n";
    return 1;
  }
}

/** Runs the bundle command and returns its process exit status. */
int runBundleCommand(const BuildRunOptions& options) {
  try {
    const std::string& entrypoint = options.inputFiles.at(0);
    const auto traceDepth = resolveExceptionTraceDepth(
        options.shared, entrypoint, options.targetTriple);
    sun::driver::GitDependencyBuildScope dependencyScope(
        options.shared.debugInfo, options.shared.optimize, options.forceRebuild,
        options.refreshSources, traceDepth);
    std::filesystem::path outputPath =
        options.outputFile.empty()
            ? sun::moon_bundling::MoonBuilder::defaultOutputPath(entrypoint)
            : std::filesystem::path(options.outputFile);

    MoonBuildOptions buildOptions;
    buildOptions.targetTriple = options.targetTriple;
    buildOptions.debugMode = options.shared.debugMode;
    buildOptions.debugInfo = options.shared.debugInfo;
    buildOptions.optimize = options.shared.optimize;
    buildOptions.exceptionTraceDepth = traceDepth;
    buildOptions.dumpProtoSun = options.dumpProtoSun;
    buildOptions.extraMoons = options.shared.moonImports;
    buildOptions.forceRebuild = options.forceRebuild;
    buildOptions.versionName = options.versionName;
    buildOptions.artifactId = options.artifactId;

    return buildMoonBundle(entrypoint, outputPath, buildOptions);
  } catch (const sun::support::SunError& error) {
    return reportSunError(error);
  }
}

}  // namespace sun::cli::commands
