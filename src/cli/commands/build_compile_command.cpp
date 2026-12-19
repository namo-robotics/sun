#include "cli/command_options.h"
#include "cli/command_response.h"
#include "cli/options.h"
#include "driver/compiler.h"
#include "support/error.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_stage.h"
/** Implements the parsed build compile command. */
#include <llvm/Support/JSON.h>

#include <exception>
#include <string>
#include <vector>

#include "abi/bundle_validation_cache.h"
#include "cli/command_support.h"
#include "cli/commands/build_compile_command.h"
#include "cli/commands/compile_command.h"
#include "cli/option_parser.h"
#include "cli/sun_command.h"
#include "config_command_support.h"
#include "driver/build_graph.h"
#include "support/display_path.h"

using sun::support::TimingStage;
/** Short name for the centrally defined timing stages. */
namespace TimingStages = sun::support::timing_stages;

/** Executes parsed Sun commands. */
namespace sun::cli::commands {
int BuildCompileCommand::run() const {
  TimingStage buildContextSetupTiming(TimingStages::BuildContextSetup);
  const auto& request = options_;
  try {
    auto context = sun::driver::readBuildContext();
    sun::abi::ValidationCacheScope validationCache(
        std::string(context.getString("validation_cache").value_or("")));
    sun::support::DisplayPathScope displayPaths(
        std::string(context.getString("display_root").value_or("")));
    auto config = sun::driver::buildContextConfig();
    auto* inherited = context.getArray("flags");
    auto source = context.getString("source"),
         output = context.getString("output"),
         tests = context.getString("tests");
    if (!inherited || !source || !output || !tests) {
      sun::support::logAndThrowError("incomplete compiler build context");
    }
    std::vector<std::string> flags;
    for (const auto& flag : *inherited) {
      if (!flag.getAsString()) {
        sun::support::logAndThrowError("invalid context compiler flag");
      }
      flags.push_back(flag.getAsString()->str());
    }
    std::vector<CompilerAssignment> inheritedSettings;
    if (auto response = parseCompilerAssignments(flags, inheritedSettings)) {
      return runCommandResponse(*response);
    }
    BuildRunOptions options;
    if (auto response = applyCompilerAssignments(inheritedSettings, options)) {
      return runCommandResponse(*response);
    }
    if (auto response = applyCompilerAssignments(request.compiler, options)) {
      return runCommandResponse(*response);
    }
    options.compileMode = true;
    options.inputFiles.push_back(source->str());
    options.outputFile = output->str();
    options.targetTriple = config.targetTriple;
    if (auto response = finalizeBuildRunOptions(options)) {
      return runCommandResponse(*response);
    }
    if (options.inputFiles.size() != 1 || options.configInput ||
        options.emitObjOnly || options.emitMoon) {
      sun::support::logAndThrowError(
          "build-compile must produce the configured artifact");
    }
    if (!options.artifactId.empty()) {
      sun::support::logAndThrowError(
          "--id cannot override a configured entrypoint name");
    }
    const auto id = context.getString("artifact_id");
    if (!id || id->empty()) {
      sun::support::logAndThrowError("missing configured artifact identity");
    }
    applyBuildRunSettings(options);
    auto job = makeCompileJob(options);
    sun::support::BuildProgressScope progress(
        config.packageId.empty() ? id->str()
                                 : config.packageId + "/" + id->str(),
        output->str(), tests->str());
    job.artifactId = id->str();
    job.testBinaryName = tests->str();
    job.requireProductionArtifact =
        context.getBoolean("export").value_or(false);
    job.baseLinkOpts.arguments = request.linkArgs;
    if (sun::driver::effectiveLinkTriple(config.targetTriple).isOSDarwin()) {
      job.baseLinkOpts.staticLink = false;
    }
    buildContextSetupTiming.finish();
    return context.getBoolean("library").value_or(false)
               ? detail::buildLibrary(job)
               : compileEntrypoint(job);
  } catch (const sun::support::SunError& e) {
    return reportSunError(e);
  } catch (const std::exception& e) {
    return reportUnexpectedError(e);
  }
}

int runBuildCompileCommand(const std::vector<std::string>& args) {
  std::vector<std::string> commandArgs{"build-compile"};
  commandArgs.insert(commandArgs.end(), args.begin(), args.end());
  return dispatchSunCommand(parseSunCommand(commandArgs));
}

}  // namespace sun::cli::commands
