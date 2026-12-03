#pragma once

#include <llvm/ADT/StringRef.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/DynamicLibrary.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>

#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "abi/exception_layout.h"
#include "driver/exception_runtime.h"
#include "driver/exception_sources.h"
#include "support/terminal.h"
#include "support/timing/timing_stage.h"

/** Coordinates compilation, dependency loading, linking, and program execution.
 */
namespace sun::driver {

using sun::support::TimingStage;
/** Short name for the centrally defined timing stages. */
namespace TimingStages = sun::support::timing_stages;

/** Returns the host runtime archive embedded in this compiler. */
llvm::StringRef embeddedExceptionRuntime();

/** Returns the packaged archive for a Linux target, or an empty view if absent.
 */
llvm::StringRef embeddedLinuxExceptionRuntime(llvm::StringRef target);

/** Returns self-contained runtime source for compilation by the target
 * toolchain.
 */
llvm::StringRef embeddedExceptionRuntimeSource();

/**
 * Native libraries to link against, from -l / -L on the command line.
 * Distinct from SunPath's import search paths, which locate Sun .moon
 * libraries rather than native shared objects.
 */
struct LinkOptions {
  std::vector<std::string> libraries;    // -lfoo  -> "foo"
  std::vector<std::string> searchPaths;  // -Ldir  -> "dir"
  // Static archives carried inside imported .moon bundles, extracted to
  // disk. Linked together with -l libraries so either can depend on the other.
  std::vector<std::string> archives;
  std::vector<std::string> arguments;  // Explicit native linker arguments.
  std::string targetTriple;            // --target -> cross linker needed
  std::string sysroot;                 // --sysroot -> target's root fs
  bool staticLink = false;             // --static -> self-contained binary
};

/**
 * Quote a string for safe use as a single argument in a /bin/sh command.
 * The link command runs through std::system, and -l/-L values come from the
 * user, so they must not be able to inject shell syntax.
 */
inline std::string shellQuote(const std::string& s) {
  std::string out = "'";
  for (char c : s) {
    // A single-quoted string ends at the next quote; close, escape, reopen.
    if (c == '\'') {
      out += "'\\''";
    } else {
      out += c;
    }
  }
  out += "'";
  return out;
}

/**
 * Whether `tool` exists on PATH.
 */
inline bool haveTool(const std::string& tool) {
  TimingStage toolLookupTiming(TimingStages::ToolLookup);
  return std::system(
             ("command -v " + shellQuote(tool) + " >/dev/null 2>&1").c_str()) ==
         0;
}

/**
 * The triple a link is actually for: the explicit --target, or the host.
 */
inline llvm::Triple effectiveLinkTriple(const std::string& targetTriple) {
  return llvm::Triple(llvm::Triple::normalize(
      targetTriple.empty() ? llvm::sys::getDefaultTargetTriple()
                           : targetTriple));
}

/**
 * Pick the link driver for a target. SUN_CC overrides the choice entirely.
 *
 * Static Linux links require a musl toolchain for the target architecture
 * (`<arch>-linux-musl-gcc`). Missing musl never selects glibc or dynamic
 * linkage implicitly; users must request --dynamic or set SUN_CC explicitly.
 *
 * A macOS target links with Apple's own `cc` on a Mac; from any other host
 * there is no driver to pick — linking Mach-O needs the Apple SDK, which
 * cannot ship with a Linux toolchain — so stop at --emit-obj and link the
 * object on a Mac.
 *
 * Otherwise: host builds use `cc`; cross builds prefer a triple-prefixed
 * GCC (`aarch64-linux-gnu-gcc`), falling back to `clang --target=<triple>`.
 * Returns "" when no capable link driver exists on this machine.
 */
inline std::string linkerCommandFor(const std::string& targetTriple,
                                    bool staticLink = false) {
  if (const char* env = std::getenv("SUN_CC")) {
    return env;
  }

  if (effectiveLinkTriple(targetTriple).isOSDarwin()) {
    llvm::Triple host(llvm::sys::getDefaultTargetTriple());
    return host.isOSDarwin() ? "cc" : "";
  }

  if (staticLink && effectiveLinkTriple(targetTriple).isOSLinux()) {
    llvm::Triple triple = effectiveLinkTriple(targetTriple);
    std::string muslGcc = triple.getArchName().str() + "-linux-musl-gcc";
    if (haveTool(muslGcc)) {
      return muslGcc;
    }
    return "";
  }

  if (targetTriple.empty()) {
    return "cc";
  }
  std::string crossGcc = targetTriple + "-gcc";
  if (haveTool(crossGcc)) {
    return crossGcc;
  }
  if (haveTool("clang")) {
    std::string cmd = "clang --target=" + shellQuote(targetTriple);
    // LLD links any target; the GNU ld clang would otherwise invoke is
    // usually built for the host only.
    if (haveTool("ld.lld")) {
      cmd += " -fuse-ld=lld";
    }
    return cmd;
  }
  return "";
}

/**
 * What resolving the -l libraries for the JIT produced. Shared libraries
 * are dlopen'd into this process as a side effect; static archives cannot
 * be dlopen'd, so their paths come back for the caller to hand to the JIT's
 * own linker (SunJIT::addStaticLibrary).
 */
struct NativeLibraries {
  // Static archives (lib<name>.a) found for -l names with no shared library.
  std::vector<std::string> archives;
  std::vector<std::string> arguments;  // Explicit native linker arguments.
  // Names with nothing loadable at all. Not necessarily an error: libc and
  // libm are already resident in this process (and glibc ships their .so as
  // a linker script, which dlopen cannot open), so their symbols resolve
  // regardless. Callers should warn rather than abort, and let the JIT
  // report a genuinely missing symbol.
  std::vector<std::string> failed;
};

/**
 * Make libraries named by -l visible to the JIT.
 * The JIT resolves externs through DynamicLibrarySearchGenerator over the
 * current process, so a shared library only has to be dlopen'd into this
 * process for its symbols to become reachable. A name that resolves to a
 * static archive instead (lib<name>.a in a -L directory, or an explicit .a
 * path) is returned in `archives` for the JIT to link itself.
 */
inline NativeLibraries loadNativeLibraries(const LinkOptions& opts) {
  NativeLibraries result;

  for (const auto& lib : opts.libraries) {
    // An explicit archive path never goes through dlopen; the JIT links it.
    if (llvm::StringRef(lib).ends_with(".a")) {
      if (llvm::sys::fs::exists(lib)) {
        result.archives.push_back(lib);
      } else {
        result.failed.push_back(lib);
      }
      continue;
    }

    // An explicit path or filename is used as-is; a bare name gets the
    // platform's lib<name>.so decoration and is looked for in -L dirs first,
    // then left to the system loader (LD_LIBRARY_PATH, ldconfig).
    bool looksLikePath = lib.find('/') != std::string::npos ||
                         lib.find(".so") != std::string::npos ||
                         lib.find(".dylib") != std::string::npos;

    std::vector<std::string> candidates;
    if (looksLikePath) {
      candidates.push_back(lib);
    } else {
      for (const auto& dir : opts.searchPaths) {
        candidates.push_back(dir + "/lib" + lib + ".so");
        candidates.push_back(dir + "/lib" + lib + ".dylib");
      }
      candidates.push_back("lib" + lib + ".so");
      candidates.push_back("lib" + lib + ".dylib");

      // Without a -dev package there is no unversioned libfoo.so symlink,
      // only libfoo.so.N (macOS: libfoo.N.dylib). The loader will not guess
      // a version, but inside a directory the user explicitly pointed us at
      // we can.
      for (const auto& dir : opts.searchPaths) {
        std::error_code ec;
        std::string soPrefix = "lib" + lib + ".so.";
        std::string dylibPrefix = "lib" + lib + ".";
        for (llvm::sys::fs::directory_iterator it(dir, ec), end;
             it != end && !ec; it.increment(ec)) {
          llvm::StringRef name = llvm::sys::path::filename(it->path());
          if (name.starts_with(soPrefix) ||
              (name.starts_with(dylibPrefix) && name.ends_with(".dylib"))) {
            candidates.push_back(it->path());
          }
        }
      }
    }

    bool loaded = false;
    for (const auto& candidate : candidates) {
      if (!llvm::sys::DynamicLibrary::LoadLibraryPermanently(candidate.c_str(),
                                                             nullptr)) {
        loaded = true;
        break;
      }
    }
    if (loaded) {
      continue;
    }

    // No shared library anywhere: fall back to a static archive in the -L
    // directories, matching what the AOT linker would pick up.
    bool foundArchive = false;
    if (!looksLikePath) {
      for (const auto& dir : opts.searchPaths) {
        std::string archive = dir + "/lib" + lib + ".a";
        if (llvm::sys::fs::exists(archive)) {
          result.archives.push_back(archive);
          foundArchive = true;
          break;
        }
      }
    }

    if (!foundArchive) {
      result.failed.push_back(lib);
    }
  }

  return result;
}

/**
 * Emits an object file with the requested backend optimization setting.
 * Returns true on success, false on failure
 */
inline bool emitObjectFile(llvm::Module& module, const std::string& outputPath,
                           std::string& errorMsg, bool optimize = true) {
  TimingStage objectEmissionTiming(TimingStages::ObjectEmission);
  TimingStage exceptionRuntimeStorageTiming(
      TimingStages::ExceptionRuntimeStorage);
  if (!defineExceptionRuntimeStorage(module, errorMsg)) {
    return false;
  }
  exceptionRuntimeStorageTiming.finish();
  TimingStage targetMachineSetupTiming(TimingStages::TargetMachineSetup);
  // Honor a triple codegen already chose (set by --target); default to the
  // host otherwise.
  std::string targetTriple = module.getTargetTriple();
  if (targetTriple.empty()) {
    targetTriple = llvm::sys::getDefaultTargetTriple();
    module.setTargetTriple(targetTriple);
  }

  // Lookup the target
  std::string error;
  auto target = llvm::TargetRegistry::lookupTarget(targetTriple, error);
  if (!target) {
    errorMsg = "Failed to lookup target: " + error;
    return false;
  }

  // Debug info does not change the backend optimization level.
  auto cpu = "generic";
  auto features = "";
  llvm::TargetOptions opt;
  // Modern ELF startup invokes .init_array; legacy .ctors can remain inert.
  if (llvm::Triple(targetTriple).isOSBinFormatELF()) {
    opt.UseInitArray = true;
  }
  std::unique_ptr<llvm::TargetMachine> targetMachine(
      target->createTargetMachine(targetTriple, cpu, features, opt,
                                  llvm::Reloc::PIC_,
                                  /*CM=*/std::nullopt,
                                  optimize ? llvm::CodeGenOptLevel::Default
                                           : llvm::CodeGenOptLevel::None));

  if (!targetMachine) {
    errorMsg = "Failed to create target machine";
    return false;
  }

  // Preserve values live into native landing pads on AArch64 at O0.
  targetMachine->setGlobalISel(false);

  module.setDataLayout(targetMachine->createDataLayout());

  targetMachineSetupTiming.finish();
  TimingStage exceptionSourcePreparationTiming(
      TimingStages::ExceptionSourcePreparation);
  prepareExceptionSources(module, false);
  exceptionSourcePreparationTiming.finish();
  TimingStage objectOutputSetupTiming(TimingStages::ObjectOutputSetup);

  // Open output file
  std::error_code ec;
  llvm::raw_fd_ostream dest(outputPath, ec, llvm::sys::fs::OF_None);
  if (ec) {
    errorMsg = "Could not open output file: " + ec.message();
    return false;
  }

  // Emit object code
  std::optional<llvm::legacy::PassManager> pass(std::in_place);
  auto fileType = llvm::CodeGenFileType::ObjectFile;

  if (targetMachine->addPassesToEmitFile(*pass, dest, nullptr, fileType)) {
    errorMsg = "Target machine cannot emit object file";
    return false;
  }

  objectOutputSetupTiming.finish();
  TimingStage machineCodeGenerationTiming(TimingStages::MachineCodeGeneration);
  pass->run(module);
  machineCodeGenerationTiming.finish();
  TimingStage objectFlushTiming(TimingStages::ObjectFlush);
  dest.flush();
  dest.close();
  objectFlushTiming.finish();
  TimingStage objectReadTiming(TimingStages::ObjectRead);
  auto original = llvm::MemoryBuffer::getFile(outputPath);
  if (!original) {
    errorMsg = original.getError().message();
    return false;
  }
  objectReadTiming.finish();
  TimingStage exceptionSourceIndexingTiming(
      TimingStages::ExceptionSourceIndexing);
  auto indexed = indexExceptionSources(module, (*original)->getMemBufferRef());
  if (!indexed) {
    errorMsg = llvm::toString(indexed.takeError());
    return false;
  }
  exceptionSourceIndexingTiming.finish();
  TimingStage objectRewriteTiming(TimingStages::ObjectRewrite);
  llvm::raw_fd_ostream patched(outputPath, ec, llvm::sys::fs::OF_None);
  if (ec) {
    errorMsg = ec.message();
    return false;
  }
  patched << (*indexed)->getBuffer();
  patched.close();
  if (patched.has_error()) {
    errorMsg = patched.error().message();
    patched.clear_error();
    return false;
  }
  objectRewriteTiming.finish();
  TimingStage objectResourceCleanupTiming(TimingStages::ObjectResourceCleanup);
  indexed->reset();
  original->reset();
  pass.reset();
  targetMachine.reset();
  objectResourceCleanupTiming.finish();
  return true;
}

/** Selects an archive only when the link driver's ABI is known. For example,
 * the default static driver targets musl even on an x86_64 GNU host. */
llvm::StringRef selectExceptionRuntime(const LinkOptions& options,
                                       const llvm::Triple& target,
                                       const std::string& linker);

/** Links an object and its exception runtime with the selected target driver.
 * Returns false and sets errorMsg if linking fails. Darwin debug symbols are
 * collected while the temporary runtime input still exists. */
bool linkExecutable(const std::string& objectPath,
                    const std::string& outputPath, std::string& errorMsg,
                    const LinkOptions& linkOpts = {},
                    bool collectDebugSymbols = false);

/**
 * Compiles a standalone executable with the requested optimization setting.
 * Returns true on success, false on failure
 */
inline bool compileToExecutable(llvm::Module& module,
                                const std::string& outputPath,
                                std::string& errorMsg,
                                bool keepObjectFile = false,
                                const LinkOptions& linkOpts = {},
                                bool optimize = true) {
  // Generate temporary object file path
  std::string objectPath = outputPath + ".o";

  // Step 1: Emit object file
  if (!emitObjectFile(module, objectPath, errorMsg, optimize)) {
    return false;
  }

  // Step 2: Link to create executable
  bool hasDebugInfo = false;
  if (auto* units = module.getNamedMetadata("llvm.dbg.cu")) {
    for (auto* operand : units->operands()) {
      hasDebugInfo |=
          llvm::cast<llvm::DICompileUnit>(operand)->getEmissionKind() ==
          llvm::DICompileUnit::FullDebug;
    }
  }
  if (!linkExecutable(objectPath, outputPath, errorMsg, linkOpts,
                      hasDebugInfo)) {
    return false;
  }

  // Preserve the Mach-O debug map's main object, including when dsymutil is
  // unavailable. linkExecutable collects the .dSYM before removing the runtime.
  if (hasDebugInfo && effectiveLinkTriple(linkOpts.targetTriple).isOSDarwin()) {
    keepObjectFile = true;
  }

  // Step 3: Clean up object file if not keeping it
  if (!keepObjectFile) {
    TimingStage objectCleanupTiming(TimingStages::ObjectCleanup);
    std::remove(objectPath.c_str());
  }

  return true;
}

}  // namespace sun::driver
