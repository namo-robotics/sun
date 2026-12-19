// command_support.cpp — small helpers that more than one `sun` command needs.

#include "cli/command_support.h"

#include <stdlib.h>

#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "abi/exception_layout.h"
#include "cli/command_message.h"
#include "cli/options.h"
#include "driver/build_graph.h"
#include "driver/git_source.h"
#include "driver/manifest_processor.h"
#include "driver/sun_config.h"
#include "llvm/Support/raw_ostream.h"
#include "moon_bundling/library_cache.h"
#include "moon_bundling/moon_cache.h"
#include "support/error.h"
#include "support/sun_path.h"
#include "support/terminal.h"

using sun::driver::SunConfig;
using sun::moon_bundling::LibraryCache;

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli {

unsigned resolveExceptionTraceDepth(const SharedOptions& shared,
                                    const std::string& input,
                                    const std::string& target) {
  if (shared.exceptionTraceDepth) {
    return *shared.exceptionTraceDepth;
  }
  auto config = SunConfig::findFrom(
      std::filesystem::absolute(input).parent_path(), target);
  return config && config->exceptionTraceDepth
             ? *config->exceptionTraceDepth
             : sun::abi::exceptions::defaultTraceDepth;
}

DependencyPathVariables::DependencyPathVariables(
    const SunConfig& config, const sun::driver::ConfigEntrypoint& entry)
    : previous_(sun::driver::ManifestProcessor::exchangeDependencyPathVariables(
          entry.git.empty() ? std::map<std::string, std::string>{}
                            : config.pathVariables)) {}

DependencyPathVariables::~DependencyPathVariables() {
  sun::driver::ManifestProcessor::exchangeDependencyPathVariables(
      std::move(previous_));
}

/** Reports whether the input names a project configuration file. */
bool isConfigInput(const std::string& input) {
  return std::filesystem::path(input).filename() == SunConfig::kFileName;
}

/** Loads project configuration for the selected compilation target. */
SunConfig loadConfigInput(const std::string& input,
                          const std::string& targetTriple,
                          bool refreshSources) {
  SunConfig config = sun::driver::configureBuildPaths(
      sun::driver::loadConfigGraph(input, targetTriple),
      SunConfig::loadFile(std::filesystem::absolute(input), targetTriple));
  if (config.entrypoints.empty()) {
    sun::support::logAndThrowError(
        input +
        " declares no entrypoints; add an 'entrypoints' list or "
        "name a .sun file directly");
  }
  // Cached sources live outside the project, so carry its selected settings.
  for (const auto& path : config.sunPath) {
    sun::support::SunPath::addSearchPath(path);
  }
  for (const auto& [name, value] : config.pathVariables) {
    sun::driver::ManifestProcessor::setDefaultPathVariable(name, value);
  }
  std::set<std::pair<std::string, std::string>> refreshed;
  for (auto& entry : config.entrypoints) {
    entry.path = sun::driver::ManifestProcessor::expandPathVariables(entry.path,
                                                                     &config);
    entry.outputName = sun::driver::ManifestProcessor::expandPathVariables(
        entry.outputName, &config);
    entry.testBinaryName = sun::driver::ManifestProcessor::expandPathVariables(
        entry.testBinaryName, &config);
    if (!entry.git.empty()) {
      const bool refresh =
          refreshSources && refreshed.emplace(entry.git, entry.version).second;
      entry.path = sun::driver::resolveGitEntrypoint(entry, refresh);
    }
  }
  return config;
}

void configureTimingEnvironmentForChildren(const std::string& directory) {
  if (!directory.empty() &&
      setenv("SUN_TIMINGS_DIR", directory.c_str(), 1) != 0) {
    llvm::errs() << "warning: could not normalize compiler timing directory "
                    "for child processes\n";
  }
}

/** Applies command-line settings shared by compiler commands. */
void applySharedSettings(const SharedOptions& shared) {
  if (shared.partitionSize) {
    const auto value = std::to_string(*shared.partitionSize);
    if (setenv("SUN_CODEGEN_PARTITION_SIZE", value.c_str(), 1) != 0) {
      sun::support::logAndThrowError(
          "Unable to set compilation partition size");
    }
  }
  if (shared.numWorkers) {
    const auto value =
        *shared.numWorkers ? std::to_string(*shared.numWorkers) : "auto";
    if (setenv("SUN_CODEGEN_WORKERS", value.c_str(), 1) != 0) {
      sun::support::logAndThrowError(
          "Unable to set native compilation worker limit");
    }
  }
  for (const auto& [name, value] : shared.pathVariables) {
    sun::driver::ManifestProcessor::setPathVariable(name, value);
  }
  for (const auto& libPath : shared.libPaths) {
    // Manifest `libraries:` entries resolve through SunPath.
    sun::support::SunPath::addSearchPath(libPath);
  }
}

/** Applies the build and execution settings selected on the command line. */
void applyBuildRunSettings(const BuildRunOptions& options) {
  if (!options.githubToken.empty()) {
    sun::moon_bundling::MoonCache::setGithubToken(options.githubToken);
  }
  // The target has to be known before the search paths are read
  LibraryCache::instance().setTargetTriple(options.targetTriple);
  applySharedSettings(options.shared);
}

/** Prints CLI text without logging prefixes and returns its exit code. */
int reportCommandMessage(const CommandMessage& message) {
  auto& stream = message.stream == CommandMessage::Stream::Err ? llvm::errs()
                                                               : llvm::outs();
  stream << message.text;
  stream.flush();
  return message.exitCode;
}

/** Prints a compiler diagnostic for the command-line user. */
int reportSunError(const sun::support::SunError& error) {
  std::cerr << error.what() << std::endl;
  return 1;
}

/** Prints an unexpected exception as a command-line failure. */
int reportUnexpectedError(const std::exception& error) {
  sun::support::logMessage("error", error.what());
  return 1;
}

}  // namespace sun::cli
