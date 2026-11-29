/** Shares project execution details between individual CLI command classes. */
#pragma once

#include "cli/command_options.h"
#include "cli/commands/compile_command.h"

/** Implements common config operations without interpreting CLI arguments. */
namespace sun::cli::commands::detail {
/** Selects the project operation performed by the common execution helper. */
enum class ConfigAction { Build, Resolve, Describe, Install };

/** Discovers the config and performs the selected operation with parsed
 * options. */
int executeConfigCommand(const ConfigCommandOptions& options,
                         ConfigAction action);

/** Builds a configured library's Moon bundle and its optional test binary. */
int buildLibrary(const CompileJob& job);

}  // namespace sun::cli::commands::detail
