/** Implements shared execution for config-based commands. */
#include "config_command_support.h"

#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>

#include <exception>
#include <filesystem>
#include <utility>
#include <vector>

#include "cli/command_options.h"
#include "cli/command_response.h"
#include "cli/command_support.h"
#include "cli/commands/bundle_command.h"
#include "cli/commands/compile_command.h"
#include "cli/commands/config_build_command.h"
#include "cli/option_parser.h"
#include "cli/options.h"
#include "driver/build_graph.h"
#include "driver/build_record.h"
#include "driver/manifest_processor.h"
#include "driver/package.h"
#include "driver/sun_config.h"
#include "driver/system_dependencies.h"
#include "moon_bundling/moon_builder.h"
#include "support/error.h"

/** Implements common config operations without interpreting CLI arguments. */
namespace sun::cli::commands::detail {
/**
 * The bundling flags that match a compile job's flags.
 */
static sun::moon_bundling::MoonBuildOptions makeMoonBuildOptions(
    const CompileJob& job) {
  sun::moon_bundling::MoonBuildOptions buildOptions;
  buildOptions.targetTriple = job.targetTriple;
  buildOptions.debugMode = job.debugMode;
  buildOptions.debugInfo = job.debugInfo;
  buildOptions.optimize = job.optimize;
  buildOptions.exceptionTraceDepth = job.exceptionTraceDepth;
  buildOptions.dumpProtoSun = job.dumpProtoSun;
  buildOptions.extraMoons = job.moonImports;
  buildOptions.forceRebuild = job.forceRebuild;
  buildOptions.versionName = job.versionName;
  buildOptions.artifactId = job.artifactId;
  return buildOptions;
}

/**
 * Build a library entrypoint: its .moon bundle, then its test binary. The
 * bundle is the production artifact; the only executable a library yields is
 * its test binary, and a library without tests yields none.
 */
int buildLibrary(const CompileJob& job) {
  std::filesystem::path moonPath(job.outputFile);
  if (moonPath.extension() != ".moon") {
    moonPath += ".moon";
  }
  if (buildMoonBundle(job.inputFiles[0], moonPath, makeMoonBuildOptions(job)) !=
      0) {
    return 1;
  }
  const auto record = sun::driver::readBuildRecord(moonPath.string());
  if (job.noTest || (record && !record->hasTests)) {
    return 0;
  }
  try {
    return compileTestBinary(job);
  } catch (const sun::support::SunError& e) {
    return reportSunError(e);
  } catch (const std::exception& e) {
    return reportUnexpectedError(e);
  }
}

/** Discovers the config and executes one command's parsed project selection. */
int executeConfigCommand(const ConfigCommandOptions& request,
                         ConfigAction action) {
  try {
    const auto& package = request.package;
    const auto& entrypoint = request.entrypoint;
    const auto& dependency = request.dependency;
    const auto& field = request.field;
    const bool all = request.all, dryRun = request.dryRun, yes = request.yes;
    auto configFile = request.configFile;
    if (configFile.empty()) {
      auto directory = std::filesystem::current_path();
      for (;;) {
        auto candidate = directory / "sun-config.json";
        if (std::filesystem::is_regular_file(candidate)) {
          configFile = candidate.string();
          break;
        }
        if (directory == directory.parent_path()) {
          sun::support::logAndThrowError("no sun-config.json found");
        }
        directory = directory.parent_path();
      }
    }
    BuildRunOptions options;
    if (auto response = applyCompilerAssignments(request.compiler, options)) {
      return runCommandResponse(*response);
    }
    options.compileMode = true;
    options.inputFiles.push_back(configFile);
    if (auto response = finalizeBuildRunOptions(options)) {
      return runCommandResponse(*response);
    }
    options.buildPackage = package;
    options.buildEntrypoint = entrypoint;
    options.buildAll = all;
    applyBuildRunSettings(options);
    if (action == ConfigAction::Build) {
      return runConfigBuildCommand(options);
    }
    if (action == ConfigAction::Resolve && dependency.empty()) {
      sun::support::logAndThrowError("sun resolve requires --dependency");
    }
    auto graph = sun::driver::loadConfigGraph(configFile, options.targetTriple);
    sun::driver::ConfigGraphScope scope(graph);
    if (action == ConfigAction::Install) {
      if (!entrypoint.empty() || !dependency.empty()) {
        sun::support::logAndThrowError(
            "sun dep install selects projects with --package, not --entrypoint "
            "or --dependency");
      }
      std::vector<sun::driver::SunConfig> configs;
      for (const auto& file : graph.projects) {
        auto config =
            sun::driver::SunConfig::loadFile(file, options.targetTriple);
        if (package.empty() || config.packageId == package) {
          configs.push_back(
              sun::driver::configureBuildPaths(graph, std::move(config)));
        }
      }
      if (configs.empty()) {
        sun::support::logAndThrowError("consumer package not found: " +
                                       package);
      }
      sun::driver::installConfigDependencies(graph, configs, dryRun, yes);
      return 0;
    }
    configureProductCompiler(options);
    for (const auto& file : graph.projects) {
      auto config =
          sun::driver::SunConfig::loadFile(file, options.targetTriple);
      if ((!package.empty() && config.packageId != package) ||
          (package.empty() && file != graph.projects.front())) {
        continue;
      }
      config = sun::driver::configureBuildPaths(graph, std::move(config));
      if (action == ConfigAction::Describe) {
        if (!field.empty()) {
          const auto& value =
              field == "package_id"
                  ? config.packageId
                  : config.pathVariables.at(
                        field == "build_root" ? "SUN_BUILD" : "SUN_INSTALL");
          llvm::outs() << value << "\n";
          return 0;
        }
        llvm::json::Array entries;
        for (const auto& entry : config.entrypoints) {
          const auto path = sun::driver::ManifestProcessor::expandPathVariables(
              entry.path, &config);
          const auto output =
              entry.outputName.empty()
                  ? (std::filesystem::path(
                         config.pathVariables.at("SUN_BUILD")) /
                     std::filesystem::path(path).stem())
                        .string()
                  : sun::driver::ManifestProcessor::expandPathVariables(
                        entry.outputName, &config);
          const auto tests =
              entry.testBinaryName.empty()
                  ? output + "_test"
                  : sun::driver::ManifestProcessor::expandPathVariables(
                        entry.testBinaryName, &config);
          entries.push_back(llvm::json::Object{
              {"name", entry.name},
              {"path", path},
              {"output_name", output},
              {"test_binary_name", tests},
              {"type",
               entry.type == sun::driver::ConfigEntrypoint::Type::Library
                   ? "library"
                   : "binary"}});
        }
        llvm::outs()
            << llvm::json::Value(llvm::json::Object{
                   {"package_id", config.packageId},
                   {"build_root", config.pathVariables.at("SUN_BUILD")},
                   {"install_root", config.pathVariables.at("SUN_INSTALL")},
                   {"entrypoints", std::move(entries)}})
            << "\n";
        return 0;
      }
      const auto root =
          sun::driver::resolveConfigDependency(config, dependency);
      llvm::json::Value result(llvm::json::Object{
          {"package", dependency},
          {"root", root.string()},
          {"target", sun::driver::configTargetKey(config.targetTriple)}});
      llvm::outs() << result << "\n";
      return 0;
    }
    sun::support::logAndThrowError("consumer package not found: " + package);
  } catch (const sun::support::SunError& error) {
    return reportSunError(error);
  } catch (const std::exception& error) {
    return reportUnexpectedError(error);
  }
}

}  // namespace sun::cli::commands::detail
