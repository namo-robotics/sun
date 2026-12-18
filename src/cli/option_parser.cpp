/** Parses declared CLI syntax into typed requests before execution. */
#include "cli/option_parser.h"

#include <charconv>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "abi/exception_layout.h"
#include "abi/support_inventory.h"
#include "cli/command_message.h"
#include "cli/command_options.h"
#include "cli/command_response.h"
#include "cli/command_support.h"
#include "cli/commands/abi_info_command.h"
#include "cli/commands/bindgen_command.h"
#include "cli/commands/build_command.h"
#include "cli/commands/build_compile_command.h"
#include "cli/commands/dependency_install_command.h"
#include "cli/commands/dependency_path_command.h"
#include "cli/commands/describe_command.h"
#include "cli/commands/fmt_command.h"
#include "cli/commands/help_command.h"
#include "cli/commands/invalid_command.h"
#include "cli/commands/resolve_command.h"
#include "cli/commands/run_command.h"
#include "cli/commands/test_command.h"
#include "cli/commands/version_command.h"
#include "cli/options.h"
#include "cli/sun_command.h"
#include "cli/usage.h"
#include "driver/c_bindings.h"
#include "driver/compiler.h"
#include "moon_bundling/moon_import.h"

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli {
/** Keeps command declarations and scanner details private. */
namespace {
/** Identifies command syntax, including the nested dependency operation. */
enum class Command {
  Run,
  Test,
  Fmt,
  Build,
  Resolve,
  Describe,
  Install,
  DependencyPath,
  BuildCompile,
  Bindgen,
  Dep
};

/** Returns a command's bit in an option applicability mask. */
constexpr unsigned bit(Command command) {
  return 1u << static_cast<unsigned>(command);
}

constexpr unsigned Test = bit(Command::Test), Fmt = bit(Command::Fmt);
constexpr unsigned Describe = bit(Command::Describe),
                   Install = bit(Command::Install);
constexpr unsigned DependencyPath = bit(Command::DependencyPath);
constexpr unsigned BuildCompile = bit(Command::BuildCompile),
                   Bindgen = bit(Command::Bindgen);
constexpr unsigned Config =
    bit(Command::Build) | bit(Command::Resolve) | Describe | Install;
constexpr unsigned Compiler = bit(Command::Run) | Config | BuildCompile;
constexpr unsigned Shared = Compiler | Test;
constexpr unsigned HelpCommands = Compiler | Fmt | Bindgen;
/** Defines the accepted spelling of an option's value. */
enum class ValueForm { None, Value, Equals, Attached };

/** Declares an option's syntax, applicability, and help in one place. */
struct OptionSpec {
  OptionId id;
  std::string_view name, alias;
  ValueForm form;
  unsigned commands;
  std::string_view description;
};

constexpr OptionSpec optionSpecs[] = {
    {OptionId::PartitionSize, "--partition-size", "", ValueForm::Equals, Shared,
     "Soft LLVM instruction budget per compilation unit (default: 10000)"},
    {OptionId::Jobs, "--jobs", "-j", ValueForm::Equals, Shared,
     "Native compilation workers: auto (default, CPU/memory limited) or 1–256"},
    {OptionId::Jobs, "--num-workers", "", ValueForm::Equals, Shared,
     "Alias for --jobs"},
    {OptionId::TimeStages, "--time", "", ValueForm::None, ~0u,
     "Print stage timings and write a JSON report to .sun/timings"},
    {OptionId::Debug, "--debug", "", ValueForm::None, Shared,
     "Generate compiler debug artifacts"},
    {OptionId::OptimizeOff, "-O0", "", ValueForm::None, Shared,
     "Disable optimization"},
    {OptionId::DebugInfo, "-g", "", ValueForm::None, Shared,
     "Emit debug information"},
    {OptionId::EmitIR, "--emit-ir", "", ValueForm::None, Shared,
     "Print compiler IR"},
    {OptionId::Depth, "--exception-trace-depth", "", ValueForm::Equals, Shared,
     "Set exception trace depth"},
    {OptionId::LibPath, "--lib-path", "", ValueForm::Value, Shared,
     "Add a Moon library search directory"},
    {OptionId::Moon, "--moon", "", ValueForm::Value, Shared,
     "Load a Moon library with optional module remapping"},
    {OptionId::PathVar, "--path-var", "", ValueForm::Value, Shared,
     "Define a manifest path variable (NAME=value)"},
    {OptionId::Compile, "-c", "--compile", ValueForm::None, Compiler,
     "Compile instead of running"},
    {OptionId::Output, "-o", "", ValueForm::Value, Compiler,
     "Set the output file"},
    {OptionId::Target, "--target", "", ValueForm::Value, Compiler,
     "Set the target triple"},
    {OptionId::Sysroot, "--sysroot", "", ValueForm::Value, Compiler,
     "Set the target system root"},
    {OptionId::Static, "--static", "", ValueForm::None, Compiler,
     "Request static linking"},
    {OptionId::Dynamic, "--dynamic", "", ValueForm::None, Compiler,
     "Request dynamic linking"},
    {OptionId::EmitMoon, "--emit-moon", "", ValueForm::None, Compiler,
     "Build a Moon library"},
    {OptionId::DumpProto, "--dump-proto-sun", "", ValueForm::None, Compiler,
     "Print generated protocol source"},
    {OptionId::NoTest, "--no-test", "", ValueForm::None, Compiler,
     "Skip the test binary"},
    {OptionId::Refresh, "--refresh-sources", "", ValueForm::None, Compiler,
     "Refresh configured Git sources"},
    {OptionId::Id, "--id", "", ValueForm::Value, Compiler,
     "Set a direct compilation artifact ID"},
    {OptionId::VersionName, "--version-name", "", ValueForm::Value, Compiler,
     "Name the built Moon bundle"},
    {OptionId::Force, "--force-rebuild", "", ValueForm::None, Compiler,
     "Rebuild existing artifacts"},
    {OptionId::Library, "-l", "", ValueForm::Attached, Compiler,
     "Link a native library"},
    {OptionId::LibraryPath, "-L", "", ValueForm::Attached, Compiler,
     "Add a native library search directory"},
    {OptionId::Token, "--gh-token", "", ValueForm::Value, Compiler,
     "Set the GitHub token for private Moon URLs"},
    {OptionId::EmitLLVM, "--emit-llvm", "", ValueForm::None, Compiler,
     "Emit textual LLVM IR"},
    {OptionId::EmitObject, "--emit-obj", "", ValueForm::None, Compiler,
     "Emit an object file"},
    {OptionId::Help, "--help", "-h", ValueForm::None, HelpCommands,
     "Show command help"},
    {OptionId::Version, "--version", "", ValueForm::None, Compiler,
     "Show compiler version"},
    {OptionId::Abi, "--abi-info", "", ValueForm::None, Compiler,
     "Print ABI support as JSON"},
    {OptionId::Check, "--check", "", ValueForm::None, Fmt,
     "Check formatting without writing"},
    {OptionId::NoIgnore, "--no-ignore", "", ValueForm::None, Fmt,
     "Bypass formatter exclusions"},
    {OptionId::Sequential, "--test-sequential", "", ValueForm::None, Test,
     "Run tests sequentially"},
    {OptionId::Filter, "--test-filter", "", ValueForm::Value, Test,
     "Select tests by pattern"},
    {OptionId::All, "--all", "", ValueForm::None, Config,
     "Build all enabled entrypoints"},
    {OptionId::Entrypoint, "--entrypoint", "", ValueForm::Value, Config,
     "Select an entrypoint"},
    {OptionId::Package, "--package", "", ValueForm::Value, Config,
     "Select a project package"},
    {OptionId::ConfigFile, "--config", "", ValueForm::Value, Config,
     "Use the specified config file"},
    {OptionId::Dependency, "--dependency", "", ValueForm::Value, Config,
     "Select a dependency"},
    {OptionId::Field, "--field", "", ValueForm::Value, Describe,
     "Print build_root, install_root, or package_id"},
    {OptionId::DryRun, "--dry-run", "", ValueForm::None, Install,
     "Preview dependency installation"},
    {OptionId::Yes, "--yes", "", ValueForm::None, Install,
     "Confirm dependency installation"},
    {OptionId::Host, "--host", "", ValueForm::None, DependencyPath,
     "Read a host dependency"},
    {OptionId::LinkArg, "--link-arg", "", ValueForm::Value, BuildCompile,
     "Append an argument to the linker"},
    {OptionId::BindingTarget, "--target", "", ValueForm::Equals, Bindgen,
     "Set the C target triple"},
    {OptionId::Module, "--module", "", ValueForm::Equals, Bindgen,
     "Name the generated Sun module"},
    {OptionId::Allow, "--allow", "", ValueForm::Equals, Bindgen,
     "Select a C declaration (repeatable)"},
    {OptionId::BindingOutput, "--output", "", ValueForm::Equals, Bindgen,
     "Write bindings to this file or -"},
};

/** Declares a named command and the positional syntax shown in help. */
struct CommandSpec {
  std::string_view name;
  Command command;
  std::string_view synopsis;
};

constexpr CommandSpec commandSpecs[] = {
    {"", Command::Run, "[options] <script.sun> [-- args...]"},
    {"test", Command::Test, "[options] <script.sun> [-- args...]"},
    {"fmt", Command::Fmt,
     "[--check] [--no-ignore] <file.sun|sun-config.json|directory>..."},
    {"build", Command::Build, "[options]"},
    {"resolve", Command::Resolve, "--dependency <package> [options]"},
    {"describe", Command::Describe, "[options]"},
    {"dep install", Command::Install, "[options]"},
    {"dependency-path", Command::DependencyPath, "[--host] <package>"},
    {"build-compile", Command::BuildCompile, "[options]"},
    {"bindgen", Command::Bindgen,
     "HEADER --target TRIPLE --module NAME --allow DECL --output FILE [-- "
     "CLANG_ARGS...]"},
    {"dep", Command::Dep, "install [options]"},
};

/** Finds the declaration for a selected command. */
const CommandSpec& commandSpec(Command command) {
  for (const auto& spec : commandSpecs) {
    if (spec.command == command) {
      return spec;
    }
  }
  return commandSpecs[0];
}

/** Preserves the concrete response command when returning the full command
 * type. */
ParsedSunCommand parsedResponse(CommandResponse&& response) {
  return std::visit(
      /** Transfers the owning command into the complete parser result. */
      [](auto&& command) -> ParsedSunCommand { return std::move(command); },
      std::move(response));
}

/** Builds an error without printing or touching runtime state. */
commands::InvalidCommand makeFailure(const std::string& text, int code = 1) {
  return commands::InvalidCommand({code, CommandMessage::Stream::Err, text});
}

/** Keeps legacy command exit codes for syntax failures. */
int failureCode(Command command) {
  return command == Command::Fmt || command == Command::Bindgen ? 2 : 1;
}

/** Renders help from the selected command's declaration. */
std::string commandUsage(Command command) {
  if (command == Command::Run) {
    return renderUsage();
  }
  const auto& spec = commandSpec(command);
  return std::string(command == Command::Bindgen ? "usage: sun "
                                                 : "Usage: sun ") +
         std::string(spec.name) + " " + std::string(spec.synopsis) + "\n" +
         renderDeclaredOptions(std::string(spec.name));
}

/** Stores scanner output while preserving ordering of compiler assignments. */
struct ScannedArguments {
  std::vector<CompilerAssignment> compiler;
  TestOptions test;
  FmtOptions fmt;
  ConfigCommandOptions config;
  DependencyPathOptions dependency;
  BuildCompileOptions buildCompile;
  sun::driver::CBindingOptions binding;
};

/** Converts values that need validation before any command executes. */
std::optional<CommandResponse> convertValue(OptionId id,
                                            const std::string& value,
                                            OptionValue& converted) {
  converted = value;
  if (id == OptionId::Jobs) {
    unsigned workers = 0;
    if (value != "auto") {
      auto parsed =
          std::from_chars(value.data(), value.data() + value.size(), workers);
      if (parsed.ec != std::errc{} ||
          parsed.ptr != value.data() + value.size() || workers == 0 ||
          workers > 256) {
        return makeFailure(
            "--jobs must be auto or an integer between 1 and 256\n");
      }
    }
    converted = workers;
  } else if (id == OptionId::PartitionSize) {
    unsigned budget = 0;
    auto parsed =
        std::from_chars(value.data(), value.data() + value.size(), budget);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
        budget == 0) {
      return makeFailure(
          "--partition-size must be a positive instruction count\n");
    }
    converted = budget;
  } else if (id == OptionId::Depth) {
    unsigned depth = 0;
    const unsigned maximum = sun::abi::exceptions::maximumTraceDepth;
    bool valid = !value.empty();
    for (char digit : value) {
      if (digit < '0' || digit > '9' || depth > maximum / 10 ||
          (depth == maximum / 10 && unsigned(digit - '0') > maximum % 10)) {
        valid = false;
        break;
      }
      depth = depth * 10 + unsigned(digit - '0');
    }
    if (!valid) {
      return makeFailure(
          "--exception-trace-depth must be an integer between 0 and " +
          std::to_string(maximum) + "\n");
    }
    converted = depth;
  } else if (id == OptionId::Moon) {
    auto moon = sun::moon_bundling::parseMoonImportSpec(value);
    if (!moon) {
      return makeFailure("Invalid --moon format: " + value +
                         "\nExpected: path.moon or path.moon:module=alias\n");
    }
    converted = std::move(*moon);
  } else if (id == OptionId::PathVar) {
    auto equal = value.find('=');
    if (equal == std::string::npos || equal == 0) {
      return makeFailure("Invalid --path-var format: " + value +
                         "\nExpected: NAME=<dir>\n");
    }
    converted = std::make_pair(value.substr(0, equal), value.substr(equal + 1));
  } else if (id == OptionId::Id && value.empty()) {
    return makeFailure("Error: --id requires a nonempty value\n");
  }
  return std::nullopt;
}

/** Reads options once, consuming a value only according to its declaration. */
std::optional<CommandResponse> scan(Command command,
                                    const std::vector<std::string>& args,
                                    ScannedArguments& parsed) {
  std::optional<OptionId> outputMode;
  size_t positionals = 0;
  for (size_t index = 0; index < args.size(); ++index) {
    const auto& arg = args[index];
    if (arg == "--" && command != Command::Fmt &&
        command != Command::DependencyPath) {
      for (++index; index < args.size(); ++index) {
        if (command == Command::Bindgen) {
          parsed.binding.clangArgs.push_back(args[index]);
        } else if (command == Command::Test) {
          parsed.test.forwardedArgs.push_back(args[index]);
        } else {
          parsed.compiler.push_back({OptionId::Forwarded, args[index]});
        }
      }
      break;
    }
    const OptionSpec* matched = nullptr;
    std::string value;
    bool inlineValue = false;
    for (const auto& spec : optionSpecs) {
      if (!(spec.commands & bit(command))) {
        continue;
      }
      if (arg == spec.name || (!spec.alias.empty() && arg == spec.alias)) {
        matched = &spec;
        break;
      }
      if (spec.form == ValueForm::Equals && arg.starts_with(spec.name) &&
          arg.size() > spec.name.size() && arg[spec.name.size()] == '=') {
        matched = &spec;
        value = arg.substr(spec.name.size() + 1);
        inlineValue = true;
        break;
      }
      if (spec.id == OptionId::Jobs && spec.alias == "-j" &&
          arg.starts_with("-j") && arg.size() > 2) {
        matched = &spec;
        value = arg.substr(2);
        inlineValue = true;
        break;
      }
      if (spec.form == ValueForm::Attached && arg.starts_with(spec.name) &&
          arg.size() > spec.name.size()) {
        matched = &spec;
        value = arg.substr(spec.name.size());
        inlineValue = true;
        break;
      }
    }
    if (!matched) {
      if (arg.starts_with('-')) {
        if (command == Command::Fmt) {
          return makeFailure("Unknown fmt option: " + arg + "\n", 2);
        }
        if (command == Command::Test) {
          return makeFailure("Unknown option for 'sun test': " + arg + "\n" +
                             kTestUsageFull);
        }
        return makeFailure(
            "Unknown option: " + arg + "\n" + commandUsage(command),
            failureCode(command));
      }
      ++positionals;
      if (command == Command::Fmt) {
        parsed.fmt.inputs.push_back(arg);
      } else if (command == Command::Test) {
        if (positionals > 1) {
          return makeFailure("'sun test' takes one entrypoint file\n");
        }
        parsed.test.inputFile = arg;
      } else if (command == Command::Bindgen) {
        if (positionals > 1) {
          return makeFailure("sun bindgen: unexpected argument " + arg + "\n",
                             2);
        }
        parsed.binding.header = arg;
      } else if (command == Command::DependencyPath) {
        if (positionals > 1) {
          return makeFailure("usage: sun dependency-path [--host] <package>\n");
        }
        parsed.dependency.package = arg;
      } else {
        parsed.compiler.push_back({OptionId::Input, arg});
      }
      continue;
    }
    const auto& spec = *matched;
    if (spec.form != ValueForm::None && !inlineValue) {
      if (index + 1 == args.size() ||
          (command == Command::Bindgen && args[index + 1].starts_with("--"))) {
        if (spec.id == OptionId::Id) {
          return makeFailure("Error: --id requires a nonempty value\n");
        }
        if (spec.id == OptionId::VersionName) {
          return makeFailure("Error: --version-name requires a value\n");
        }
        return makeFailure(std::string(spec.name) + " requires a value\n",
                           failureCode(command));
      }
      value = args[++index];
    }
    if (command == Command::Bindgen && spec.form != ValueForm::None &&
        value.empty()) {
      return makeFailure(
          "sun bindgen: " + std::string(spec.name) + " requires a value\n", 2);
    }
    OptionValue converted;
    if (auto error = convertValue(spec.id, value, converted)) {
      return error;
    }
    switch (spec.id) {
      case OptionId::TimeStages:
        break;
      case OptionId::Help:
        return commands::HelpCommand(
            {0,
             command == Command::Bindgen ? CommandMessage::Stream::Out
                                         : CommandMessage::Stream::Err,
             command == Command::Fmt ? kFmtUsage : commandUsage(command)});
      case OptionId::Version:
        return commands::VersionCommand(
            {0, CommandMessage::Stream::Out, renderVersionLine()});
      case OptionId::Abi:
        return commands::AbiInfoCommand({0, CommandMessage::Stream::Out,
                                         sun::abi::compatibilitySupportJson()});
      case OptionId::Check:
        parsed.fmt.checkMode = true;
        break;
      case OptionId::NoIgnore:
        parsed.fmt.noIgnore = true;
        break;
      case OptionId::Sequential:
        parsed.test.forwardedArgs.push_back(arg);
        break;
      case OptionId::Filter:
        parsed.test.forwardedArgs.insert(parsed.test.forwardedArgs.end(),
                                         {"--test-filter", value});
        break;
      case OptionId::All:
        if (command != Command::Build) {
          return makeFailure("--all is only supported by sun build\n");
        }
        parsed.config.all = true;
        break;
      case OptionId::Entrypoint:
        parsed.config.entrypoint = value;
        break;
      case OptionId::Package:
        parsed.config.package = value;
        break;
      case OptionId::ConfigFile:
        parsed.config.configFile = value;
        break;
      case OptionId::Dependency:
        parsed.config.dependency = value;
        break;
      case OptionId::Field:
        if (value != "build_root" && value != "install_root" &&
            value != "package_id") {
          return makeFailure(
              "--field expects build_root, install_root, or package_id\n");
        }
        parsed.config.field = value;
        break;
      case OptionId::DryRun:
        parsed.config.dryRun = true;
        break;
      case OptionId::Yes:
        parsed.config.yes = true;
        break;
      case OptionId::Host:
        if (index != 0 || args.size() != 2) {
          return makeFailure("usage: sun dependency-path [--host] <package>\n");
        }
        parsed.dependency.host = true;
        break;
      case OptionId::LinkArg:
        parsed.buildCompile.linkArgs.push_back(value);
        break;
      case OptionId::BindingTarget:
        parsed.binding.target = value;
        break;
      case OptionId::Module:
        parsed.binding.module = value;
        break;
      case OptionId::Allow:
        parsed.binding.allow.push_back(value);
        break;
      case OptionId::BindingOutput:
        parsed.binding.output = value;
        break;
      default: {
        if (spec.id == OptionId::EmitObject || spec.id == OptionId::EmitLLVM) {
          if (outputMode && *outputMode != spec.id) {
            return makeFailure(
                "Error: --emit-obj and --emit-llvm are mutually exclusive\n");
          }
          outputMode = spec.id;
        }
        parsed.compiler.push_back({spec.id, std::move(converted)});
        break;
      }
    }
  }
  return std::nullopt;
}
}  // namespace

std::string renderDeclaredOptions(const std::string& command) {
  Command selected = Command::Run;
  for (const auto& spec : commandSpecs) {
    if (spec.name == command) {
      selected = spec.command;
    }
  }
  std::string result = "\nOptions:\n";
  for (const auto& spec : optionSpecs) {
    if (!(spec.commands & bit(selected))) {
      continue;
    }
    if (spec.id == OptionId::All && selected != Command::Build) {
      continue;
    }
    result += "  " + std::string(spec.name);
    if (!spec.alias.empty()) {
      result += ", " + std::string(spec.alias);
    }
    if (spec.form != ValueForm::None) {
      result += " <value>";
    }
    result += "  " + std::string(spec.description) + "\n";
  }
  return result;
}

std::optional<CommandResponse> applyCompilerAssignments(
    const std::vector<CompilerAssignment>& assignments,
    BuildRunOptions& options) {
  for (const auto& assignment : assignments) {
    const auto* stringValue = std::get_if<std::string>(&assignment.value);
    const std::string empty;
    const std::string& value = stringValue ? *stringValue : empty;
    switch (assignment.id) {
      case OptionId::PartitionSize:
        options.shared.partitionSize = std::get<unsigned>(assignment.value);
        break;
      case OptionId::Jobs:
        options.shared.numWorkers = std::get<unsigned>(assignment.value);
        break;
      case OptionId::Debug:
        options.shared.debugMode = true;
        break;
      case OptionId::OptimizeOff:
        options.shared.optimize = false;
        break;
      case OptionId::DebugInfo:
        options.shared.debugInfo = true;
        break;
      case OptionId::EmitIR:
        options.shared.emitIR = true;
        break;
      case OptionId::Depth:
        options.shared.exceptionTraceDepth =
            std::get<unsigned>(assignment.value);
        break;
      case OptionId::LibPath:
        options.shared.libPaths.push_back(value);
        break;
      case OptionId::Moon:
        options.shared.moonImports.push_back(
            std::get<sun::moon_bundling::MoonImport>(assignment.value));
        break;
      case OptionId::PathVar:
        options.shared.pathVariables.push_back(
            std::get<std::pair<std::string, std::string>>(assignment.value));
        break;
      case OptionId::Compile:
        options.compileMode = true;
        break;
      case OptionId::Output:
        options.outputFile = value;
        break;
      case OptionId::Target:
        options.targetTriple = value;
        break;
      case OptionId::Sysroot:
        options.linkOptions.sysroot = value;
        break;
      case OptionId::Static:
        options.staticRequested = true;
        break;
      case OptionId::Dynamic:
        options.dynamicRequested = true;
        break;
      case OptionId::EmitMoon:
        options.emitMoon = true;
        break;
      case OptionId::DumpProto:
        options.dumpProtoSun = true;
        break;
      case OptionId::NoTest:
        options.noTest = true;
        break;
      case OptionId::Refresh:
        options.refreshSources = true;
        break;
      case OptionId::Id:
        options.artifactId = value;
        break;
      case OptionId::VersionName:
        options.versionName = value;
        break;
      case OptionId::Force:
        options.forceRebuild = true;
        break;
      case OptionId::Library:
        options.linkOptions.libraries.push_back(value);
        break;
      case OptionId::LibraryPath:
        options.linkOptions.searchPaths.push_back(value);
        break;
      case OptionId::Token:
        options.githubToken = value;
        break;
      case OptionId::EmitLLVM:
        if (options.emitObjOnly && !options.emitLLVMOnly) {
          return makeFailure(
              "Error: --emit-obj and --emit-llvm are mutually exclusive\n");
        }
        options.compileMode = options.emitObjOnly = options.emitLLVMOnly = true;
        break;
      case OptionId::EmitObject:
        if (options.emitLLVMOnly) {
          return makeFailure(
              "Error: --emit-obj and --emit-llvm are mutually exclusive\n");
        }
        options.compileMode = options.emitObjOnly = true;
        break;
      case OptionId::Input:
        options.inputFiles.push_back(value);
        break;
      case OptionId::Forwarded:
        options.programArgs.push_back(value);
        break;
      default:
        return makeFailure("Invalid compiler assignment\n");
    }
  }
  return std::nullopt;
}

std::optional<CommandResponse> parseCompilerAssignments(
    const std::vector<std::string>& args,
    std::vector<CompilerAssignment>& assignments) {
  ScannedArguments parsed;
  if (auto response = scan(Command::Run, args, parsed)) {
    return response;
  }
  assignments = std::move(parsed.compiler);
  return std::nullopt;
}

std::optional<CommandResponse> finalizeBuildRunOptions(
    BuildRunOptions& options) {
  options.linkOptions.staticLink =
      !options.dynamicRequested &&
      !sun::driver::effectiveLinkTriple(options.targetTriple).isOSDarwin();
  options.configInput =
      options.inputFiles.size() == 1 && isConfigInput(options.inputFiles[0]);
  return validateBuildRunOptions(options);
}

std::optional<CommandResponse> parseBuildRunArguments(
    const std::vector<std::string>& args, BuildRunOptions& options) {
  std::vector<CompilerAssignment> assignments;
  if (auto response = parseCompilerAssignments(args, assignments)) {
    return response;
  }
  if (auto response = applyCompilerAssignments(assignments, options)) {
    return response;
  }
  return finalizeBuildRunOptions(options);
}

/** Checks for incompatible or incomplete build and execution options. */
std::optional<CommandResponse> validateBuildRunOptions(
    const BuildRunOptions& options) {
  if (!options.artifactId.empty() &&
      (options.configInput || options.inputFiles.size() != 1 ||
       (!options.compileMode && !options.emitMoon))) {
    return makeFailure(
        "Error: --id requires direct compilation of one entrypoint; configured "
        "builds use entrypoint names\n");
  }
  if (options.emitLLVMOnly && options.emitMoon) {
    return makeFailure(
        "Error: --emit-moon and --emit-llvm are mutually exclusive\n");
  }
  bool linksExecutable = options.compileMode && !options.emitObjOnly;

  // Cross-compilation produces object files and .moon artifacts; the JIT can
  // only run host code.
  if (!options.targetTriple.empty() && !options.emitObjOnly &&
      !options.emitMoon && !options.compileMode) {
    return makeFailure(
        "Error: --target requires --emit-obj, -c or --emit-moon "
        "(JIT execution is host-only)\n");
  }
  if (options.staticRequested && options.dynamicRequested) {
    return makeFailure(
        "Error: --static and --dynamic are mutually exclusive\n");
  }
  if (options.noTest && !linksExecutable) {
    return makeFailure(
        "Error: --no-test only applies when linking an "
        "executable; use it with -c\n");
  }
  if (options.staticRequested && !linksExecutable) {
    return makeFailure(
        "Error: --static only applies when linking; use it "
        "with -c\n");
  }
  if (options.refreshSources &&
      (!options.compileMode || !options.configInput)) {
    return makeFailure(
        "Error: --refresh-sources requires -c sun-config.json\n");
  }
  if (options.forceRebuild && !options.compileMode && !options.emitMoon) {
    return makeFailure(
        "Error: --force-rebuild is about built artifacts; use it with -c "
        "or --emit-moon\n");
  }
  // macOS has no fully static binaries: Apple ships no static libSystem or
  // startup objects, and its linker rejects -static for executables.
  if (options.staticRequested &&
      sun::driver::effectiveLinkTriple(options.targetTriple).isOSDarwin()) {
    return makeFailure("Error: --static is not supported for macOS targets\n");
  }
  if (options.configInput && (options.emitMoon || options.emitObjOnly)) {
    return makeFailure(
        "Error: a sun-config.json input works with -c or plain "
        "run; libraries in its entrypoints already build their "
        ".moon bundles under -c\n");
  }
  if (options.configInput && !options.outputFile.empty()) {
    return makeFailure(
        "Error: -o does not combine with a sun-config.json "
        "input; the config's entrypoint names determine the "
        "artifacts\n");
  }
  if (options.inputFiles.empty()) {
    if (options.emitMoon) {
      return makeFailure("Error: --emit-moon requires an entrypoint file\n");
    }
    return makeFailure("Error: No input file specified.\n" + renderUsage());
  }
  return std::nullopt;
}

std::optional<CommandResponse> parseTestArguments(
    const std::vector<std::string>& args, TestOptions& options) {
  ScannedArguments parsed;
  if (auto response = scan(Command::Test, args, parsed)) {
    return response;
  }
  BuildRunOptions shared;
  if (auto response = applyCompilerAssignments(parsed.compiler, shared)) {
    return response;
  }
  options = std::move(parsed.test);
  options.shared = std::move(shared.shared);
  if (options.inputFile.empty()) {
    return makeFailure(kTestUsageBrief);
  }
  return std::nullopt;
}

std::optional<CommandResponse> parseFmtArguments(
    const std::vector<std::string>& args, FmtOptions& options) {
  ScannedArguments parsed;
  if (auto response = scan(Command::Fmt, args, parsed)) {
    return response;
  }
  options = std::move(parsed.fmt);
  if (options.inputs.empty()) {
    return makeFailure(kFmtUsage, 2);
  }
  return std::nullopt;
}

bool extractStageTimingOption(std::vector<std::string>& args) {
  bool enabled = false;
  for (size_t index = 0; index < args.size();) {
    if (args[index] == "--") {
      break;
    }
    if (args[index] == "--time") {
      enabled = true;
      args.erase(args.begin() + index);
      continue;
    }
    bool consumesValue = false;
    for (const auto& spec : optionSpecs) {
      if (spec.form != ValueForm::None &&
          (args[index] == spec.name ||
           (!spec.alias.empty() && args[index] == spec.alias))) {
        consumesValue = true;
        break;
      }
    }
    index += consumesValue && index + 1 < args.size() ? 2 : 1;
  }
  return enabled;
}

ParsedSunCommand parseSunCommand(const std::vector<std::string>& args) {
  Command command = Command::Run;
  size_t first = 0;
  if (!args.empty()) {
    for (const auto& spec : commandSpecs) {
      if (!spec.name.empty() && spec.name != "dep install" &&
          args.front() == spec.name) {
        command = spec.command;
        first = 1;
        break;
      }
    }
  }
  if (command == Command::Dep) {
    if (args.size() == 1 || args[1] == "--help" || args[1] == "-h" ||
        (args[1] == "install" && args.size() == 3 && args[2] == "--help")) {
      const auto usage = commandUsage(Command::Install);
      if (args.size() == 1) {
        return commands::InvalidCommand(
            {1, CommandMessage::Stream::Out, usage});
      }
      return commands::HelpCommand({0, CommandMessage::Stream::Out, usage});
    }
    if (args[1] != "install") {
      return makeFailure("unknown dep command: " + args[1] + "\n");
    }
    command = Command::Install;
    first = 2;
  }
  if (command == Command::Run) {
    BuildRunOptions options;
    if (auto response = parseBuildRunArguments(args, options)) {
      return parsedResponse(std::move(*response));
    }
    return commands::RunCommand(std::move(options));
  }
  const std::vector<std::string> tail(args.begin() + first, args.end());
  if (command == Command::Test) {
    TestOptions options;
    if (auto response = parseTestArguments(tail, options)) {
      return parsedResponse(std::move(*response));
    }
    return commands::TestCommand(std::move(options));
  }
  if (command == Command::Fmt) {
    FmtOptions options;
    if (auto response = parseFmtArguments(tail, options)) {
      return parsedResponse(std::move(*response));
    }
    return commands::FmtCommand(std::move(options));
  }
  ScannedArguments parsed;
  if (auto response = scan(command, tail, parsed)) {
    return parsedResponse(std::move(*response));
  }
  if (command == Command::Bindgen) {
    const auto& b = parsed.binding;
    if (b.header.empty() || b.target.empty() || b.module.empty() ||
        b.output.empty() || b.allow.empty()) {
      return makeFailure(
          "sun bindgen: header, --target, --module, --allow and --output are "
          "required\n",
          2);
    }
    return commands::BindgenCommand(std::move(parsed.binding));
  }
  if (command == Command::DependencyPath) {
    if (parsed.dependency.package.empty()) {
      return makeFailure("usage: sun dependency-path [--host] <package>\n");
    }
    return commands::DependencyPathCommand(std::move(parsed.dependency));
  }
  BuildRunOptions preliminary;
  if (auto response = applyCompilerAssignments(parsed.compiler, preliminary)) {
    return parsedResponse(std::move(*response));
  }
  if (command == Command::BuildCompile) {
    if (!preliminary.artifactId.empty()) {
      return makeFailure("--id cannot override a configured entrypoint name\n");
    }
    if (preliminary.emitObjOnly || preliminary.emitMoon ||
        !preliminary.inputFiles.empty()) {
      return makeFailure(
          "build-compile must produce the configured artifact\n");
    }
    if (preliminary.staticRequested && preliminary.dynamicRequested) {
      return makeFailure(
          "Error: --static and --dynamic are mutually exclusive\n");
    }
    parsed.buildCompile.compiler = std::move(parsed.compiler);
    return commands::BuildCompileCommand(std::move(parsed.buildCompile));
  }
  auto& config = parsed.config;
  if (config.all && !config.entrypoint.empty()) {
    return makeFailure("--all cannot be combined with --entrypoint\n");
  }
  if (command == Command::Resolve && config.dependency.empty()) {
    return makeFailure("sun resolve requires --dependency\n");
  }
  if (command == Command::Install &&
      (!config.entrypoint.empty() || !config.dependency.empty())) {
    return makeFailure(
        "sun dep install selects projects with --package, not --entrypoint or "
        "--dependency\n");
  }
  preliminary.compileMode = true;
  preliminary.inputFiles.push_back(
      config.configFile.empty() ? "sun-config.json" : config.configFile);
  if (auto response = finalizeBuildRunOptions(preliminary)) {
    return parsedResponse(std::move(*response));
  }
  config.compiler = std::move(parsed.compiler);
  switch (command) {
    case Command::Build:
      return commands::BuildCommand(std::move(config));
    case Command::Resolve:
      return commands::ResolveCommand(std::move(config));
    case Command::Describe:
      return commands::DescribeCommand(std::move(config));
    case Command::Install:
      return commands::DependencyInstallCommand(std::move(config));
    default:
      return makeFailure("Invalid config command\n");
  }
}

}  // namespace sun::cli
