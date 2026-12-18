#include "cli/command_response.h"
#include "cli/options.h"
#include "driver/compiler.h"
#include "driver/sun_config.h"
#include "support/error.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_stage.h"
// config_build_command.cpp — `sun -c sun-config.json`, building a project.

#include <llvm/ADT/SmallVector.h>
#include <llvm/Support/Allocator.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/StringSaver.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/TargetParser/Host.h>
#include <stdlib.h>

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "abi/bundle_validation_cache.h"
#include "abi/exception_layout.h"
#include "cli/command_support.h"
#include "cli/commands/compile_command.h"
#include "cli/commands/config_build_command.h"
#include "cli/option_parser.h"
#include "config_command_support.h"
#include "driver/build_graph.h"
#include "driver/env_script.h"
#include "driver/git_source.h"
#include "driver/manifest_processor.h"
#include "driver/package.h"
#include "driver/system_dependencies.h"
#include "support/display_path.h"

using sun::support::TimingStage;
/** Short name for the centrally defined timing stages. */
namespace TimingStages = sun::support::timing_stages;

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli::commands {

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/** Runs ordered custom scripts with a snapshot of already resolved
 * dependencies. */
void runCustomBuild(const BuildRunOptions& options,
                    const sun::driver::SunConfig& config,
                    const sun::driver::ConfigEntrypoint& entry,
                    const std::filesystem::path& output) {
  namespace fs = std::filesystem;
  auto settings = options;
  if (sun::driver::configTargetKey(options.targetTriple) !=
      sun::driver::configTargetKey(config.targetTriple)) {
    settings.linkOptions = {};
    settings.shared.libPaths.clear();
    settings.shared.moonImports.clear();
    settings.staticRequested = false;
    settings.dynamicRequested = false;
  }
  llvm::json::Object dependencies, hostDependencies, hostErrors, variables;
  const bool native =
      sun::driver::configTargetKey(config.targetTriple) ==
      sun::driver::configTargetKey(llvm::sys::getDefaultTargetTriple());
  for (const auto& [name, descriptor] : config.dependencies) {
    auto root = sun::driver::resolveConfigDependency(config, name).string();
    dependencies[name] = root;
    if (native) {
      hostDependencies[name] = root;
    } else if (!descriptor.gitPackages.empty() ||
               std::any_of(
                   descriptor.selections.begin(), descriptor.selections.end(),
                   [](const auto& selected) {
                     return selected.package || !selected.binary.empty();
                   })) {
      try {
        auto host = sun::driver::SunConfig::loadFile(
            config.configFile, llvm::sys::getDefaultTargetTriple());
        hostDependencies[name] =
            sun::driver::resolveConfigDependency(host, name).string();
      } catch (const sun::support::SunError& error) {
        // Target-only distributions need not provide tools for the build host.
        hostErrors[name] = std::string(error.what());
      }
    }
  }
  for (const auto& [key, value] : config.pathVariables) {
    variables[key] = value;
  }
  llvm::json::Array paths, flags;
  for (const auto& path : config.sunPath) {
    paths.push_back(path);
  }
  if (settings.shared.exceptionTraceDepth || config.exceptionTraceDepth) {
    flags.push_back("--exception-trace-depth=" +
                    std::to_string(settings.shared.exceptionTraceDepth.value_or(
                        config.exceptionTraceDepth.value_or(
                            sun::abi::exceptions::defaultTraceDepth))));
  }
  if (settings.shared.partitionSize) {
    flags.push_back("--partition-size=" +
                    std::to_string(*settings.shared.partitionSize));
  }
  if (settings.shared.numWorkers) {
    flags.push_back("--jobs=" +
                    (*settings.shared.numWorkers
                         ? std::to_string(*settings.shared.numWorkers)
                         : "auto"));
  }
  if (settings.shared.debugInfo) {
    flags.push_back("-g");
  }
  if (!settings.shared.optimize) {
    flags.push_back("-O0");
  }
  if (settings.shared.debugMode) {
    flags.push_back("--debug");
  }
  if (settings.noTest) {
    flags.push_back("--no-test");
  }
  if (settings.forceRebuild) {
    flags.push_back("--force-rebuild");
  }
  if (settings.dynamicRequested) {
    flags.push_back("--dynamic");
  }
  if (settings.staticRequested) {
    flags.push_back("--static");
  }
  if (!settings.versionName.empty()) {
    flags.push_back("--version-name");
    flags.push_back(settings.versionName);
  }
  if (!settings.linkOptions.sysroot.empty()) {
    flags.push_back("--sysroot");
    flags.push_back(settings.linkOptions.sysroot);
  }
  for (const auto& path : settings.linkOptions.searchPaths) {
    flags.push_back("-L" + fs::absolute(path).string());
  }
  for (const auto& library : settings.linkOptions.libraries) {
    flags.push_back("-l" + library);
  }
  for (const auto& path : settings.shared.libPaths) {
    flags.push_back("--lib-path");
    flags.push_back(fs::absolute(path).string());
  }
  for (const auto& [name, value] : settings.shared.pathVariables) {
    flags.push_back("--path-var");
    flags.push_back(name + "=" + value);
  }
  for (const auto& moon : settings.shared.moonImports) {
    std::string spec = fs::absolute(moon.path).string();
    bool first = true;
    for (const auto& [from, to] : moon.moduleRemap) {
      spec += (first ? ":" : ",") + from + "=" + to;
      first = false;
    }
    flags.push_back("--moon");
    flags.push_back(spec);
  }
  const auto source =
      sun::driver::ManifestProcessor::expandPathVariables(entry.path, &config);
  const auto contextPath = fs::path(config.pathVariables.at("SUN_BUILD")) /
                           ".contexts" / (entry.name + ".json");
  fs::create_directories(contextPath.parent_path());
  std::error_code error;
  llvm::raw_fd_ostream file(contextPath.string(), error);
  if (error) {
    sun::support::logAndThrowError("cannot write build context: " +
                                   error.message());
  }
  file << llvm::json::Value(llvm::json::Object{
      {"version", 1},
      {"config", config.configFile.string()},
      {"display_root", sun::support::displayPathBase().string()},
      {"validation_cache",
       sun::abi::BundleValidationCache::directory().string()},
      {"target", config.targetTriple},
      {"source", source},
      {"artifact_id", entry.name},
      {"output", output.string()},
      {"tests", entry.testBinaryName},
      {"library", entry.type == sun::driver::ConfigEntrypoint::Type::Library},
      {"export", entry.exported},
      {"flags", std::move(flags)},
      {"variables", std::move(variables)},
      {"sun_path", std::move(paths)},
      {"dependencies", std::move(dependencies)},
      {"host_dependencies", std::move(hostDependencies)},
      {"host_errors", std::move(hostErrors)}});
  file.close();
  if (file.has_error()) {
    sun::support::logAndThrowError("cannot save build context");
  }

  /** Restores process state after the sequential script run. */
  struct Environment {
    fs::path previousDirectory = fs::current_path();
    std::map<std::string, std::optional<std::string>> previous;

    /** Sets one inherited build variable while retaining its previous value. */
    void set(const std::string& name, const std::string& value) {
      const char* old = std::getenv(name.c_str());
      previous[name] = old ? std::optional<std::string>(old) : std::nullopt;
      setenv(name.c_str(), value.c_str(), 1);
    }

    /** Restores the caller's environment even when a script fails. */
    ~Environment() {
      std::error_code ignored;
      fs::current_path(previousDirectory, ignored);
      for (const auto& [name, value] : previous) {
        if (value) {
          setenv(name.c_str(), value->c_str(), 1);
        } else {
          unsetenv(name.c_str());
        }
      }
    }
  } environment;

  environment.set("SUN_BUILD_CONTEXT", contextPath.string());
  environment.set("SUN_VALIDATION_CACHE",
                  sun::abi::BundleValidationCache::directory().string());
  environment.set(
      "SUN_EXECUTABLE",
      llvm::sys::fs::getMainExecutable(
          nullptr, reinterpret_cast<void*>(&configureProductCompiler)));
  environment.set("SUN_SOURCE", source);
  environment.set("SUN_OUTPUT", output.string());
  environment.set("SUN_TEST_OUTPUT", entry.testBinaryName);
  environment.set("SUN_TARGET", config.targetTriple);
  environment.set("SUN_BUILD", config.pathVariables.at("SUN_BUILD"));
  environment.set("SUN_INSTALL", config.pathVariables.at("SUN_INSTALL"));
  environment.set("SUN_JOBS", config.pathVariables.at("SUN_JOBS"));
  fs::current_path(config.configDir);
  for (const auto& script : entry.build) {
    std::string message;
    TimingStage customBuildScriptTiming(TimingStages::CustomBuildScript);
    if (llvm::sys::ExecuteAndWait(script, {script}, std::nullopt, {}, 0, 0,
                                  &message) != 0) {
      sun::support::logAndThrowError("build script failed: " + script +
                                     (message.empty() ? "" : ": " + message));
    }
  }
}

}  // namespace

/** Runs the config build command and returns its process exit status. */
int runConfigBuildCommand(const BuildRunOptions& options) {
  TimingStage packageSetupTiming(TimingStages::PackageSetup);
  sun::support::DisplayPathScope displayPaths(
      std::filesystem::absolute(options.inputFiles.at(0)).parent_path());
  try {
    sun::driver::GitDependencyBuildScope dependencyScope(
        options.shared.debugInfo, options.shared.optimize, options.forceRebuild,
        options.refreshSources,
        resolveExceptionTraceDepth(options.shared, options.inputFiles.at(0),
                                   options.targetTriple));
    if (!options.artifactId.empty()) {
      sun::support::logAndThrowError(
          "--id is only supported for direct compilation; configured builds "
          "use entrypoint names");
    }
    auto graph = sun::driver::loadConfigGraph(options.inputFiles.at(0),
                                              options.targetTriple);
    sun::driver::ConfigGraphScope graphScope(graph);
    sun::abi::ValidationCacheScope validationCache(
        graph.root / ".sun/cache/validation/v1", options.forceRebuild);
    sun::driver::BuildSessionScope buildSession;
    configureProductCompiler(options);
    packageSetupTiming.finish();
    std::vector<sun::driver::SunConfig> configs;
    std::string missing;
    for (const auto& file : graph.projects) {
      auto config =
          sun::driver::SunConfig::loadFile(file, options.targetTriple);
      if ((!options.buildPackage.empty() &&
           config.packageId != options.buildPackage) ||
          config.entrypoints.empty()) {
        continue;
      }
      try {
        sun::driver::checkSystemDependencies(config);
      } catch (const sun::support::SunError& error) {
        missing += error.getMessage() + "\n";
      }
      configs.push_back(std::move(config));
    }
    if (!missing.empty()) {
      sun::support::logAndThrowError(missing);
    }
    const bool matched = !configs.empty();
    for (auto& config : configs) {
      const auto defaults = sun::driver::defaultConfigEntrypoints(config);
      auto names = options.buildEntrypoint.empty()
                       ? defaults
                       : std::vector<std::string>{options.buildEntrypoint};
      if (options.buildAll) {
        names.clear();
        for (const auto& entry : config.entrypoints) {
          names.push_back(entry.name);
        }
      }
      sun::driver::buildConfigProducts(graph, config, names);
      if (options.buildEntrypoint.empty()) {
        sun::driver::packageConfigProducts(graph, std::move(config), defaults);
      }
    }
    if (!matched &&
        (graph.skippedProjects.empty() || !options.buildPackage.empty() ||
         !options.buildEntrypoint.empty())) {
      sun::support::logAndThrowError(
          "no matching build products in config graph");
    }
    sun::driver::writeEnvScript(graph, options.targetTriple);
    return 0;
  } catch (const sun::support::SunError& e) {
    return reportSunError(e);
  } catch (const std::exception& e) {
    return reportUnexpectedError(e);
  }
}

void configureProductCompiler(const BuildRunOptions& options) {
  sun::driver::setBuildConfiguration(
      std::string(options.shared.debugInfo ? "debug" : "release") +
          (options.shared.optimize ? "" : "-unoptimized"),
      options.forceRebuild);
  // Keep a direct build's ID override out of its configured dependencies.
  auto configuredOptions = options;
  configuredOptions.artifactId.clear();
  sun::driver::setProductCompiler([options = std::move(configuredOptions)](
                                      const sun::driver::SunConfig& config,
                                      const sun::driver::ConfigEntrypoint&
                                          entry,
                                      const std::filesystem::path& output) {
    /** Restores the caller's source configuration after compiling a dependency.
     */
    struct ConfigGuard {
      const sun::driver::SunConfig* previous;
      /** Applies the producer's settings to all source compilation. */
      explicit ConfigGuard(const sun::driver::SunConfig& config)
          : previous(
                sun::driver::ManifestProcessor::exchangeSourceConfig(&config)) {
      }
      /** Restores the outer consumer even if compilation fails. */
      ~ConfigGuard() {
        sun::driver::ManifestProcessor::exchangeSourceConfig(previous);
      }
    } guard(config);
    sun::support::BuildProgressScope progress(
        config.packageId.empty() ? entry.name
                                 : config.packageId + "/" + entry.name,
        output,
        sun::driver::ManifestProcessor::expandPathVariables(
            entry.testBinaryName, &config));
    auto selectedOptions = options;
    if (!selectedOptions.shared.exceptionTraceDepth) {
      selectedOptions.shared.exceptionTraceDepth = config.exceptionTraceDepth;
    }
    if (const auto* dependency = sun::driver::gitDependencyBuildOptions()) {
      selectedOptions.shared.debugInfo = dependency->debugInfo;
      selectedOptions.shared.optimize = dependency->optimize;
      selectedOptions.shared.exceptionTraceDepth =
          dependency->exceptionTraceDepth;
      selectedOptions.forceRebuild = dependency->forceRebuild;
    }
    selectedOptions.noTest =
        options.noTest || sun::driver::isCurrentlyBuildingDependency();
    if (!entry.build.empty()) {
      runCustomBuild(selectedOptions, config, entry, output);
      return;
    }
    if (!entry.compileArgs.empty() || !entry.pkgConfig.empty()) {
      std::vector<std::string> args;
      for (const auto& arg : entry.compileArgs) {
        args.push_back(
            sun::driver::ManifestProcessor::expandPathVariables(arg, &config));
      }
      if (!entry.pkgConfig.empty()) {
        auto program = llvm::sys::findProgramByName("pkg-config");
        if (!program) {
          sun::support::logAndThrowError("pkg-config is required by " +
                                         entry.path);
        }
        const auto flagsPath = output.string() + ".link-flags";
        std::vector<llvm::StringRef> query{*program, "--libs"};
        for (const auto& package : entry.pkgConfig) {
          query.push_back(package);
        }
        std::optional<llvm::StringRef> redirects[] = {
            llvm::StringRef(""), llvm::StringRef(flagsPath), std::nullopt};
        TimingStage customBuildQueryTiming(TimingStages::CustomBuildQuery);
        if (llvm::sys::ExecuteAndWait(*program, query, std::nullopt,
                                      redirects) != 0) {
          sun::support::logAndThrowError("pkg-config failed for " + entry.path);
        }
        auto contents = llvm::MemoryBuffer::getFile(flagsPath);
        if (!contents) {
          sun::support::logAndThrowError("cannot read pkg-config flags");
        }
        llvm::BumpPtrAllocator allocator;
        llvm::StringSaver saver(allocator);
        llvm::SmallVector<const char*> flags;
        llvm::cl::TokenizeGNUCommandLine((*contents)->getBuffer(), saver,
                                         flags);
        for (const auto* flag : flags) {
          args.emplace_back(flag);
        }
      }
      args.insert(args.end(), {"-c", entry.path, "--no-test"});
      if (!config.targetTriple.empty()) {
        args.insert(args.end(), {"--target", config.targetTriple});
      }
      const bool forceRebuild = selectedOptions.forceRebuild;
      if (auto error = parseBuildRunArguments(args, selectedOptions)) {
        runCommandResponse(*error);
        sun::support::logAndThrowError("invalid compile_args for " +
                                       entry.path);
      }
      selectedOptions.forceRebuild = forceRebuild;
    }
    if (!selectedOptions.artifactId.empty()) {
      sun::support::logAndThrowError(
          "--id cannot override a configured entrypoint name");
    }
    auto job = makeCompileJob(selectedOptions);
    job.inputFiles = {
        entry.git.empty()
            ? sun::driver::ManifestProcessor::expandPathVariables(entry.path,
                                                                  &config)
            : sun::driver::resolveGitEntrypoint(entry, options.refreshSources)};
    job.outputFile = output.string();
    job.artifactId = entry.name;
    job.targetTriple = config.targetTriple;
    if (sun::driver::configTargetKey(options.targetTriple) !=
        sun::driver::configTargetKey(config.targetTriple)) {
      job.baseLinkOpts = {};
      job.moonImports.clear();
    }
    job.baseLinkOpts.targetTriple = config.targetTriple;
    if (sun::driver::effectiveLinkTriple(config.targetTriple).isOSDarwin()) {
      job.baseLinkOpts.staticLink = false;
    }
    for (const auto& argument : entry.linkArgs) {
      job.baseLinkOpts.arguments.push_back(
          sun::driver::ManifestProcessor::expandPathVariables(argument,
                                                              &config));
    }
    job.noTest = options.noTest || sun::driver::isCurrentlyBuildingDependency();
    job.testBinaryName = sun::driver::ManifestProcessor::expandPathVariables(
        entry.testBinaryName, &config);
    job.requireProductionArtifact = entry.exported;
    const bool library =
        entry.type == sun::driver::ConfigEntrypoint::Type::Library;
    const auto status =
        library ? detail::buildLibrary(job) : compileEntrypoint(job);
    if (status != 0) {
      sun::support::logAndThrowError("config build failed: " +
                                     sun::support::displayPath(entry.path));
    }
  });
}

}  // namespace sun::cli::commands
