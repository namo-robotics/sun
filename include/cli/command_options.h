/** Stores parsed settings shared by project and custom-build commands. */
#pragma once

#include <variant>

#include "cli/options.h"

/** Holds command options without executing compiler operations. */
namespace sun::cli {
/** Identifies a declared option independently of its command-line spelling. */
enum class OptionId {
  TimeStages,
  Jobs,
  PartitionSize,
  Debug,
  OptimizeOff,
  DebugInfo,
  EmitIR,
  Depth,
  LibPath,
  Moon,
  PathVar,
  Compile,
  Output,
  Target,
  Sysroot,
  Static,
  Dynamic,
  EmitMoon,
  DumpProto,
  NoTest,
  Refresh,
  Id,
  VersionName,
  Force,
  Library,
  LibraryPath,
  Token,
  EmitLLVM,
  EmitObject,
  Help,
  Version,
  Abi,
  Check,
  NoIgnore,
  Sequential,
  Filter,
  All,
  Entrypoint,
  Package,
  ConfigFile,
  Dependency,
  Field,
  DryRun,
  Yes,
  Host,
  LinkArg,
  BindingTarget,
  Module,
  Allow,
  BindingOutput,
  Input,
  Forwarded
};

/** Stores a converted option value; strings are owned by the parsed request. */
using OptionValue =
    std::variant<std::string, unsigned, sun::moon_bundling::MoonImport,
                 std::pair<std::string, std::string>>;

/** Applies one explicit compiler setting in command-line order. */
struct CompilerAssignment {
  OptionId id;
  OptionValue value = std::string{};
};

/** Holds parsed project selection and compiler options before config discovery.
 */
struct ConfigCommandOptions {
  std::string configFile, package, entrypoint, dependency, field;
  bool all = false, dryRun = false, yes = false;
  std::vector<CompilerAssignment> compiler;
};

/** Selects one pre-resolved dependency from a custom build context. */
struct DependencyPathOptions {
  bool host = false;
  std::string package;
};

/** Holds explicit overrides to apply after inherited custom build settings. */
struct BuildCompileOptions {
  std::vector<CompilerAssignment> compiler;
  std::vector<std::string> linkArgs;
};

}  // namespace sun::cli
