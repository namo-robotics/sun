/** Parses the command line into an owning command object before dispatch. */
#pragma once

#include <variant>

#include "cli/command_response.h"
#include "cli/commands/bindgen_command.h"
#include "cli/commands/build_command.h"
#include "cli/commands/build_compile_command.h"
#include "cli/commands/dependency_install_command.h"
#include "cli/commands/dependency_path_command.h"
#include "cli/commands/describe_command.h"
#include "cli/commands/fmt_command.h"
#include "cli/commands/resolve_command.h"
#include "cli/commands/run_command.h"
#include "cli/commands/test_command.h"

/** Parses and dispatches complete command representations. */
namespace sun::cli {
/** Holds one concrete command, including informational and invalid commands. */
using ParsedSunCommand = std::variant<
    commands::HelpCommand, commands::VersionCommand, commands::AbiInfoCommand,
    commands::InvalidCommand, commands::RunCommand, commands::TestCommand,
    commands::FmtCommand, commands::BuildCommand, commands::ResolveCommand,
    commands::DescribeCommand, commands::DependencyInstallCommand,
    commands::DependencyPathCommand, commands::BuildCompileCommand,
    commands::BindgenCommand>;

/** Parses process arguments without reading files or executing a command. */
ParsedSunCommand parseSunCommand(const std::vector<std::string>& args);

/** Executes any parsed command through the common run interface. */
int dispatchSunCommand(const ParsedSunCommand& parsedCommand);

}  // namespace sun::cli
