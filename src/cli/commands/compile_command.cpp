// compile_command.cpp — `sun -c`, which compiles a program ahead of time.

#include "cli/commands/compile_command.h"

#include <llvm/ADT/ScopeExit.h>

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "abi/abi_compatibility_checker.h"
#include "abi/abi_validation_scope.h"
#include "abi/bundle_validation_cache.h"
#include "cli/command_support.h"
#include "cli/options.h"
#include "driver/build_record.h"
#include "driver/c_bindings.h"
#include "driver/compiler.h"
#include "driver/driver.h"
#include "driver/exception_runtime.h"
#include "driver/git_source.h"
#include "driver/input_hash.h"
#include "driver/manifest_processor.h"
#include "driver/parallel_compilation/native_compilation.h"
#include "llvm/Support/raw_ostream.h"
#include "moon_bundling/native_archive.h"
#include "moon_bundling/proto_importer.h"
#include "support/display_path.h"
#include "support/error.h"
#include "support/terminal.h"
#include "support/timing/scoped_timing_job.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_session.h"
#include "support/timing/timing_stage.h"

using sun::support::TimingStage;
/** Short name for the centrally defined timing stages. */
namespace TimingStages = sun::support::timing_stages;

using sun::driver::BuildRecord;
using sun::driver::LinkOptions;

using sun::driver::Driver;

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli::commands {

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/**
 * Compile the job's input files into the driver's module.
 */
void compileInputs(Driver& driver, const CompileJob& job) {
  TimingStage compileInputsTiming(TimingStages::CompileInputs);
  if (job.inputFiles.size() > 1) {
    driver.compileFiles(job.inputFiles, job.moonImports);
  } else {
    driver.compileFile(job.inputFiles[0]);
  }
}

/**
 * The job's link options plus the static libraries the driver's imported
 * bundles carry, so a program using such a bundle needs no -l flags.
 */
LinkOptions makeLinkOptions(const CompileJob& job, const Driver& driver) {
  LinkOptions linkOpts = job.baseLinkOpts;
  const auto& bundled = driver.getNativeArchivePaths();
  linkOpts.archives.insert(linkOpts.archives.end(), bundled.begin(),
                           bundled.end());
  return linkOpts;
}

/**
 * The name of the job's test binary.
 */
std::string getTestOutputName(const CompileJob& job) {
  return job.testBinaryName.empty() ? job.outputFile + "_test"
                                    : job.testBinaryName;
}

/**
 * Whether the job's builds may be skipped. --force-rebuild asks for the work
 * regardless, and so do flags that print or write something besides the
 * artifact.
 */
bool maySkip(const CompileJob& job) {
  return !job.forceRebuild && !job.emitIR && !job.debugMode &&
         !job.dumpProtoSun && !job.emitLLVMOnly;
}

/**
 * The hash of everything the job reads to build its executable, object, or LLVM
 * IR file, or with `forTests` its test binary. Resolves the manifest the way
 * the driver will, so the files hashed are the files compiled.
 */
std::string computeJobInputHash(const CompileJob& job, bool forTests) {
  TimingStage inputHashingTiming(TimingStages::InputHashing);
  TimingStage dependencyResolutionTiming(TimingStages::DependencyResolution);
  namespace fs = std::filesystem;
  sun::driver::BuildInputs inputs;
  inputs.artifactKind = forTests           ? "tests"
                        : job.emitLLVMOnly ? "llvm-ir"
                        : job.emitObjOnly  ? "object"
                                           : "executable";
  if (inputs.artifactKind == "executable" || forTests) {
    inputs.settings.emplace_back(
        "codegen_partition_policy",
        sun::driver::parallel_compilation::nativePartitionPolicy());
  }
  inputs.targetTriple = job.targetTriple;
  // Tests always carry debug info
  inputs.debugInfo = forTests || job.debugInfo;
  inputs.optimize = job.optimize;
  inputs.exceptionTraceDepth = job.exceptionTraceDepth;

  inputs.moonImports = job.moonImports;
  for (auto& moon : inputs.moonImports) {
    moon.path = sun::driver::ManifestProcessor::resolvePath(
        moon.path, fs::current_path().string(), nullptr, job.targetTriple);
  }

  std::vector<std::string> sourceFiles = job.inputFiles;
  std::vector<std::string> protoFiles;
  std::vector<sun::moon_bundling::NativeArchive> nativeArchives;
  const std::string& entrypoint = job.inputFiles[0];
  inputs.settings.emplace_back(
      "artifact_id", sun::driver::ManifestProcessor::artifactIdentity(
                         entrypoint, job.artifactId, job.targetTriple));
  // Several input files are compiled as given; one is an entrypoint whose
  // manifest names the rest.
  if (job.inputFiles.size() == 1) {
    if (auto manifest = sun::driver::ManifestProcessor::fromEntrypointFile(
            entrypoint, job.targetTriple)) {
      sourceFiles.insert(sourceFiles.end(), manifest->sunFiles.begin(),
                         manifest->sunFiles.end());
      if (forTests) {
        sourceFiles.insert(sourceFiles.end(), manifest->testSunFiles.begin(),
                           manifest->testSunFiles.end());
      }
      inputs.moonImports.insert(inputs.moonImports.end(),
                                manifest->moonImports.begin(),
                                manifest->moonImports.end());
      protoFiles = std::move(manifest->protoFiles);
      nativeArchives = std::move(manifest->nativeArchives);
    }
  }
  const auto baseDir = fs::absolute(entrypoint).parent_path().string();
  sun::driver::generateCBindings(baseDir, job.targetTriple);
  const auto protoModules =
      sun::moon_bundling::ProtoImporter::importAll(protoFiles, baseDir);
  dependencyResolutionTiming.finish();
  sun::driver::addSourceDigests(inputs, sourceFiles, protoModules);
  for (const auto& archive : nativeArchives) {
    inputs.archives.emplace_back(
        fs::path(archive.path).filename().string(),
        sun::driver::computeFileDigest(archive.path, "native archive"));
  }

  // How the artifact is linked. Native libraries are named, not read: a
  // system library changing underneath is outside what sun can see.
  const LinkOptions& link = job.baseLinkOpts;
  for (const auto& library : link.libraries) {
    inputs.settings.emplace_back("library", library);
  }
  for (const auto& path : link.searchPaths) {
    inputs.settings.emplace_back("library-path", path);
  }
  for (const auto& argument : link.arguments) {
    inputs.settings.emplace_back("link-argument", argument);
  }
  inputs.settings.emplace_back("sysroot", link.sysroot);
  inputs.settings.emplace_back("static", link.staticLink ? "1" : "0");
  inputs.settings.emplace_back("static-link-policy", "require-musl");
  const char* linkDriver = std::getenv("SUN_CC");
  inputs.settings.emplace_back("link-driver", linkDriver ? linkDriver : "");
  return sun::driver::computeInputHash(inputs);
}

/**
 * True when the artifact at `path` records `inputHash`. `record` receives
 * whatever the artifact recorded.
 */
bool isUpToDate(const std::string& path, const std::string& inputHash,
                std::optional<BuildRecord>& record) {
  TimingStage cacheLookupTiming(TimingStages::CacheLookup);
  record = sun::driver::readBuildRecord(path);
  return record && record->inputHash == inputHash;
}

}  // namespace

/** Derives the default output filename from the input entrypoint. */
std::string deriveOutputName(const std::string& entrypoint) {
  std::string output = entrypoint;
  size_t dotPos = output.rfind(".sun");
  if (dotPos != std::string::npos && dotPos == output.length() - 4) {
    output = output.substr(0, dotPos);
  }
  return output;
}

/** Resolves command options into the inputs and outputs of a compilation job.
 */
CompileJob makeCompileJob(const BuildRunOptions& options) {
  TimingStage jobSetupTiming(TimingStages::JobSetup);
  CompileJob job;
  job.inputFiles = options.inputFiles;
  job.outputFile = options.outputFile;
  job.targetTriple = options.targetTriple;
  job.baseLinkOpts = options.linkOptions;
  job.baseLinkOpts.targetTriple = options.targetTriple;
  job.moonImports = options.shared.moonImports;
  job.emitObjOnly = options.emitObjOnly;
  job.emitLLVMOnly = options.emitLLVMOnly;
  job.emitIR = options.shared.emitIR;
  job.debugMode = options.shared.debugMode;
  job.debugInfo = options.shared.debugInfo;
  job.optimize = options.shared.optimize;
  job.exceptionTraceDepth = resolveExceptionTraceDepth(
      options.shared, options.inputFiles.front(), options.targetTriple);
  job.dumpProtoSun = options.dumpProtoSun;
  job.noTest = options.noTest;
  job.forceRebuild = options.forceRebuild;
  job.versionName = options.versionName;
  job.artifactId = options.artifactId;
  return job;
}

/** Builds the executable used to run the selected Sun tests. */
int compileTestBinary(const CompileJob& job, bool hasExecutable) {
  const std::string testOutput = getTestOutputName(job);
  sun::support::ScopedTimingJob timing(
      testOutput, sun::support::TimingSession::OutputKind::Tests,
      job.inputFiles[0], job.targetTriple, job.optimize);
  timing.recordCacheDecision(
      job.forceRebuild ? sun::support::TimingSession::CacheStatus::Forced
      : maySkip(job)   ? sun::support::TimingSession::CacheStatus::Miss
                       : sun::support::TimingSession::CacheStatus::Bypassed);
  sun::abi::ValidationCacheScope validationCache({}, job.forceRebuild);
  sun::abi::AbiValidationScope compatibility(
      {.targetTriple = job.targetTriple,
       .execution = sun::abi::NativeExecution::NativeLink,
       .debugInfo = true,
       .optimize = job.optimize,
       .exceptionTraceDepth = job.exceptionTraceDepth});
  const std::string& inputFile = job.inputFiles[0];
  const std::string inputHash = computeJobInputHash(job, /*forTests=*/true);
  std::optional<BuildRecord> existing;
  if (maySkip(job) && isUpToDate(testOutput, inputHash, existing)) {
    timing.succeed(sun::support::TimingSession::CacheStatus::Hit);
    sun::support::logBuildProgress("Up to date: ", testOutput);
    return 0;
  }

  sun::support::logBuildProgress("Building tests: ", testOutput, inputFile);

  // Tests inherit production optimization and always carry debug info.
  TimingStage driverSetupTiming(TimingStages::DriverSetup);
  auto testDriver = Driver::createForAOT("test_module", job.targetTriple,
                                         /*debugInfo=*/true, job.optimize,
                                         job.exceptionTraceDepth);

  driverSetupTiming.finish();
  auto cleanup = llvm::make_scope_exit(
      /** Releases compiler state while its timing job is still active. */
      [&] {
        TimingStage compilerCleanupTiming(TimingStages::CompilerCleanup);
        testDriver.reset();
      });
  if (job.debugMode) {
    // Separate folder (<input>_test_debug/) so the production build's
    // artifacts survive; this one also carries test_runner.sun.
    std::filesystem::path inputPath(inputFile);
    testDriver->setDebugMode(true, (inputPath.parent_path() /
                                    (inputPath.stem().string() + "_test.sun"))
                                       .string());
  }
  testDriver->setMoonImports(job.moonImports);
  testDriver->setTestHandling(Driver::TestHandling::Compile);
  testDriver->setExecutable(true);

  compileInputs(*testDriver, job);

  if (job.emitIR) {
    testDriver->printUserDefinedIR();
  }

  // Recorded even under --force-rebuild, so the next run can skip
  sun::driver::embedBuildRecord(
      testDriver->getModule(),
      {inputHash, /*hasTests=*/true, hasExecutable, /*testListingVersion=*/1});
  std::string errorMsg;
  sun::support::logPathMessage("debug", "Linking tests: ", testOutput);
  if (!sun::driver::compileToExecutable(
          testDriver->getModule(), testOutput, errorMsg,
          /*keepObjectFile=*/false, makeLinkOptions(job, *testDriver),
          job.optimize)) {
    sun::support::messageStream("error")
        << "Test compilation failed: " << errorMsg << "\n";
    return 1;
  }
  timing.succeed();
  sun::support::logBuildProgress("Built ", testOutput);
  return 0;
}

/** Compiles and links a program entrypoint using the prepared job settings. */
int compileEntrypoint(const CompileJob& job) {
  sun::support::ScopedTimingJob timing(
      job.outputFile,
      job.emitLLVMOnly  ? sun::support::TimingSession::OutputKind::LLVMIR
      : job.emitObjOnly ? sun::support::TimingSession::OutputKind::Object
                        : sun::support::TimingSession::OutputKind::Executable,
      job.inputFiles[0], job.targetTriple, job.optimize);
  timing.recordCacheDecision(
      job.forceRebuild ? sun::support::TimingSession::CacheStatus::Forced
      : maySkip(job)   ? sun::support::TimingSession::CacheStatus::Miss
                       : sun::support::TimingSession::CacheStatus::Bypassed);
  sun::abi::ValidationCacheScope validationCache({}, job.forceRebuild);
  sun::abi::AbiValidationScope compatibility(
      {.targetTriple = job.targetTriple,
       .execution = sun::abi::NativeExecution::NativeLink,
       .debugInfo = job.debugInfo,
       .optimize = job.optimize,
       .exceptionTraceDepth = job.exceptionTraceDepth});
  const std::string& inputFile = job.inputFiles[0];

  try {
    const bool wantTests = !job.noTest && !job.emitObjOnly;
    const std::string inputHash = computeJobInputHash(job, /*forTests=*/false);

    // Which artifacts a program yields is known only after compiling it, so
    // each one records it for the other: the executable says whether there
    // are tests, the test binary whether there is an executable.
    if (maySkip(job)) {
      std::optional<BuildRecord> built;
      if (isUpToDate(job.outputFile, inputHash, built)) {
        timing.succeed(sun::support::TimingSession::CacheStatus::Hit);
        sun::support::logBuildProgress("Up to date: ", job.outputFile);
        if (!wantTests || !built->hasTests) {
          return 0;
        }
        timing.finish();
        return compileTestBinary(job);
      }
      // A program of only tests has no executable to find up to date; its
      // test binary is the whole build.
      if (wantTests &&
          isUpToDate(getTestOutputName(job),
                     computeJobInputHash(job, /*forTests=*/true), built) &&
          !built->hasExecutable) {
        if (job.requireProductionArtifact) {
          sun::support::logAndThrowError(
              "packaged entrypoint has no production executable: " + inputFile);
        }
        timing.succeed(sun::support::TimingSession::CacheStatus::Hit);
        timing.setOutput(getTestOutputName(job),
                         sun::support::TimingSession::OutputKind::Tests);
        sun::support::logBuildProgress("Up to date: ", getTestOutputName(job));
        return 0;
      }
    }

    sun::support::logBuildProgress("Building ", job.outputFile, inputFile);

    TimingStage driverSetupTiming(TimingStages::DriverSetup);
    auto driver =
        Driver::createForAOT("main_module", job.targetTriple, job.debugInfo,
                             job.optimize, job.exceptionTraceDepth);
    driverSetupTiming.finish();
    auto cleanup = llvm::make_scope_exit(
        /** Measures compiler destruction on successful and failed builds. */
        [&] {
          if (driver) {
            TimingStage compilerCleanupTiming(TimingStages::CompilerCleanup);
            driver.reset();
          }
        });
    if (job.debugMode) {
      driver->setDebugMode(true, inputFile);
    }
    driver->setMoonImports(job.moonImports);
    driver->setDumpProtoSun(job.dumpProtoSun);
    driver->setExecutable(!job.emitObjOnly);

    compileInputs(*driver, job);

    // Print IR if requested (only user-defined, not imports)
    if (job.emitIR) {
      driver->printUserDefinedIR();
    }

    bool buildTests =
        driver->programHasTests() && !job.noTest && !job.emitObjOnly;
    // A program of only tests has no main; that is fine, the test binary
    // is the deliverable. Without tests a missing main stays a link error.
    bool hasMain = driver->getModule().getFunction("main") != nullptr;
    bool emitProduction = hasMain || !buildTests;

    if (emitProduction) {
      sun::driver::embedBuildRecord(driver->getModule(),
                                    {inputHash, driver->programHasTests(),
                                     /*hasExecutable=*/true});
    }
    std::string errorMsg;
    bool success = true;
    if (!emitProduction) {
      timing.setOutput(job.outputFile,
                       sun::support::TimingSession::OutputKind::Entrypoint);
      if (job.requireProductionArtifact) {
        sun::support::logAndThrowError(
            "packaged entrypoint has no production executable: " + inputFile);
      }
      sun::support::messageStream("info")
          << "No main() found; emitting only the test binary\n";
    } else if (job.emitLLVMOnly) {
      TimingStage writeLLVMIRTiming(TimingStages::WriteLLVMIR);
      sun::support::logPathMessage("debug",
                                   "Writing LLVM IR: ", job.outputFile);
      std::error_code ec;
      llvm::raw_fd_ostream output(job.outputFile, ec);
      if (ec) {
        errorMsg = ec.message();
        success = false;
      } else {
        driver->getModule().print(output, nullptr);
        output.flush();
        success = !output.has_error();
        if (!success) {
          errorMsg = "Failed to write LLVM IR";
        }
      }
    } else if (job.emitObjOnly) {
      sun::support::logPathMessage("debug", "Writing object: ", job.outputFile);
      success = sun::driver::defineExceptionRuntimeStorage(driver->getModule(),
                                                           errorMsg);
      if (success) {
        success = sun::driver::emitObjectFile(
            driver->getModule(), job.outputFile, errorMsg, job.optimize);
      }
    } else {
      sun::support::logPathMessage("debug",
                                   "Linking executable: ", job.outputFile);
      success = sun::driver::compileToExecutable(
          driver->getModule(), job.outputFile, errorMsg,
          /*keepObjectFile=*/false, makeLinkOptions(job, *driver),
          job.optimize);
    }

    if (!success) {
      sun::support::messageStream("error")
          << "Compilation failed: " << errorMsg << "\n";
      return 1;
    }
    if (emitProduction) {
      sun::support::logBuildProgress("Built ", job.outputFile);
    }

    // A program with tests also gets a test binary, so `sun -c` leaves
    // both artifacts behind. --no-test skips this second compile entirely.
    timing.succeed();
    if (buildTests) {
      {
        TimingStage compilerCleanupTiming(TimingStages::CompilerCleanup);
        driver.reset();
      }
      timing.finish();
      return compileTestBinary(job, emitProduction);
    }
    return 0;
  } catch (const sun::support::SunError& e) {
    return reportSunError(e);
  } catch (const std::exception& e) {
    return reportUnexpectedError(e);
  }
}

/** Runs the compile command and returns its process exit status. */
int runCompileCommand(const BuildRunOptions& options) {
  try {
    CompileJob job = makeCompileJob(options);
    sun::driver::GitDependencyBuildScope dependencyScope(
        options.shared.debugInfo, options.shared.optimize, options.forceRebuild,
        options.refreshSources, job.exceptionTraceDepth);
    if (job.outputFile.empty()) {
      job.outputFile = deriveOutputName(job.inputFiles[0]);
      if (job.emitObjOnly) {
        job.outputFile += job.emitLLVMOnly ? ".ll" : ".o";
      }
    }
    return compileEntrypoint(job);
  } catch (const sun::support::SunError& error) {
    return reportSunError(error);
  }
}

}  // namespace sun::cli::commands
