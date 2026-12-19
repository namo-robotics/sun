/** Links native Sun executables and collects driver diagnostics. */
#include <llvm/ADT/ScopeExit.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/FileUtilities.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/TargetParser/Triple.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>  // IWYU pragma: keep

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "driver/compiler.h"
#include "support/terminal.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_stage.h"

using sun::support::TimingStage;
/** Short name for the centrally defined timing stages. */
namespace TimingStages = sun::support::timing_stages;

/** Coordinates native linking for the selected target. */
namespace sun::driver {
/** Keeps command construction and temporary runtime files private to the
 * linker. */
namespace {
/** Explains which toolchain can link the requested target. */
std::string missingDriverMessage(const LinkOptions& linkOpts,
                                 const llvm::Triple& triple) {
  if (triple.isOSDarwin()) {
    return "cannot link for '" + linkOpts.targetTriple +
           "' from this machine: Mach-O linking needs Apple's SDK. "
           "Stop at --emit-obj and link the object on a Mac (cc -o "
           "prog prog.o -lc++), or set SUN_CC to a capable driver";
  }
  if (linkOpts.staticLink && triple.isOSLinux()) {
    return "static linking requires " + triple.getArchName().str() +
           "-linux-musl-gcc; install the musl toolchain, explicitly use "
           "--dynamic for shared-library linkage, or set SUN_CC to a "
           "compatible static link driver";
  }
  return "no link driver for target '" + linkOpts.targetTriple + "': install " +
         linkOpts.targetTriple +
         "-gcc or clang (or set SUN_CC), or stop at --emit-obj and "
         "link on the target machine";
}

/** Appends target flags and native libraries in link order. */
void appendLinkOptions(std::string& cmd, const LinkOptions& linkOpts,
                       const llvm::Triple& triple) {
  const bool isDarwin = triple.isOSDarwin();
  // Apple's driver otherwise compiles the extracted runtime for the host.
  if (isDarwin && !linkOpts.targetTriple.empty()) {
    cmd +=
        " -arch " +
        shellQuote(triple.isAArch64() ? "arm64" : triple.getArchName().str());
  }

  if (linkOpts.staticLink) {
    cmd += " -static";
  }
  if (!linkOpts.sysroot.empty()) {
    cmd += isDarwin ? " -isysroot " + shellQuote(linkOpts.sysroot)
                    : " --sysroot=" + shellQuote(linkOpts.sysroot);
  }

  for (const auto& dir : linkOpts.searchPaths) {
    cmd += " -L" + shellQuote(dir);
  }
  // GNU archive groups resolve circular dependencies. Darwin resolves them
  // directly.
  const bool groupArchives = !isDarwin && !linkOpts.archives.empty();
  if (groupArchives) {
    cmd += " -Wl,--start-group";
  }
  for (const auto& archive : linkOpts.archives) {
    cmd += " " + shellQuote(archive);
  }
  // Shared libraries must follow their users for GNU --as-needed.
  for (const auto& lib : linkOpts.libraries) {
    cmd += " -l" + shellQuote(lib);
  }
  if (groupArchives) {
    cmd += " -Wl,--end-group";
  }

  for (const auto& argument : linkOpts.arguments) {
    cmd += " " + shellQuote(argument);
  }
}

/** Writes the selected archive or fallback source and appends it to the
 * command. The caller owns cleanup so the file survives debug-symbol
 * collection. */
bool appendExceptionRuntime(std::string& cmd, llvm::StringRef archive,
                            const llvm::Triple& target,
                            const std::string& outputPath,
                            llvm::FileRemover& runtimeCleanup,
                            std::string& errorMsg) {
  TimingStage exceptionRuntimePreparationTiming(
      TimingStages::ExceptionRuntimePreparation);
  llvm::SmallString<256> runtimePath;
  int runtimeFD;
  auto error = llvm::sys::fs::createUniqueFile(
      outputPath +
          (archive.empty() ? ".runtime-%%%%%%.cpp" : ".runtime-%%%%%%.a"),
      runtimeFD, runtimePath);
  if (error) {
    errorMsg = "Could not extract exception runtime: " + error.message();
    return false;
  }
  runtimeCleanup.setFile(runtimePath);
  llvm::raw_fd_ostream runtimeFile(runtimeFD, true);
  runtimeFile << (archive.empty() ? embeddedExceptionRuntimeSource() : archive);
  runtimeFile.close();
  if (runtimeFile.has_error()) {
    errorMsg = "Could not write extracted exception runtime: " +
               runtimeFile.error().message();
    runtimeFile.clear_error();
    return false;
  }
  if (archive.empty()) {
    cmd += " -std=c++20 -O2 -fPIC -fno-exceptions -fno-rtti -funwind-tables";
  }
  if (target.isOSLinux()) {
    cmd += " -pthread";
  }
  cmd += " " + shellQuote(runtimePath.str().str());
  cmd += target.isOSDarwin() ? " -lc++" : " -lstdc++";
  return true;
}

/** Runs the link driver and reports each diagnostic with its Sun severity. */
bool runLinkDriver(const std::string& cmd, std::string& errorMsg) {
  TimingStage nativeLinkDriverTiming(TimingStages::NativeLinkDriver);
  llvm::outs().flush();
  FILE* pipe = popen((cmd + " 2>&1").c_str(), "r");
  if (!pipe) {
    errorMsg = "could not start link driver";
    return false;
  }
  std::string output;
  char buffer[4096];
  while (fgets(buffer, sizeof(buffer), pipe)) {
    output += buffer;
  }
  int status = pclose(pipe);
  nativeLinkDriverTiming.finish();
  TimingStage linkDiagnosticsTiming(TimingStages::LinkDiagnostics);
  int result = status >= 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  size_t start = 0;
  while (start < output.size()) {
    size_t end = output.find('\n', start);
    std::string line = output.substr(start, end - start);
    const char* level = line.find("warning:") != std::string::npos ? "warning"
                        : line.find("note:") != std::string::npos  ? "note"
                        : result != 0                              ? "error"
                                                                   : "info";
    sun::support::logMessage(level, line);
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  if (result != 0) {
    errorMsg = "Linker failed with exit code: " + std::to_string(result);
    return false;
  }

  return true;
}
}  // namespace

bool linkExecutable(const std::vector<std::string>& objectPaths,
                    const std::string& outputPath, std::string& errorMsg,
                    const LinkOptions& linkOpts, bool collectDebugSymbols) {
  TimingStage nativeLinkTiming(TimingStages::NativeLink);
  TimingStage linkSetupTiming(TimingStages::LinkSetup);
  const auto triple = effectiveLinkTriple(linkOpts.targetTriple);
  const bool isDarwin = triple.isOSDarwin();
  const auto linker =
      linkerCommandFor(linkOpts.targetTriple, linkOpts.staticLink);
  if (linker.empty()) {
    errorMsg = missingDriverMessage(linkOpts, triple);
    return false;
  }
  if (isDarwin && linkOpts.staticLink) {
    errorMsg = "fully static binaries are not supported on macOS";
    return false;
  }

  std::string cmd = linker + " -o " + shellQuote(outputPath);
  for (const auto& object : objectPaths) {
    cmd += " " + shellQuote(object);
  }
  appendLinkOptions(cmd, linkOpts, triple);
  std::optional<llvm::FileRemover> runtimeCleanup(std::in_place);
  auto removeRuntimeFile = llvm::make_scope_exit(
      /** Measures temporary runtime file removal on success or failure. */
      [&] {
        TimingStage runtimeCleanupTiming(TimingStages::RuntimeCleanup);
        runtimeCleanup.reset();
        runtimeCleanupTiming.finish();
      });
  const auto archive = selectExceptionRuntime(linkOpts, triple, linker);
  if (!appendExceptionRuntime(cmd, archive, triple, outputPath, *runtimeCleanup,
                              errorMsg)) {
    return false;
  }
  linkSetupTiming.finish();
  if (!runLinkDriver(cmd, errorMsg)) {
    return false;
  }

  if (collectDebugSymbols && isDarwin && haveTool("dsymutil")) {
    TimingStage debugSymbolCollectionTiming(
        TimingStages::DebugSymbolCollection);
    if (std::system(("dsymutil " + shellQuote(outputPath)).c_str()) != 0) {
      sun::support::logMessage(
          "warning", "Could not collect debug symbols for " + outputPath);
    }
  }

  return true;
}

}  // namespace sun::driver
