#pragma once

#include "cli/options.h"

/** Builds products declared by ordinary or composed Sun configs. */
namespace sun::cli::commands {

/** Builds the selected config graph through the shared product scheduler. */
int runConfigBuildCommand(const BuildRunOptions& options);

/** Supplies compiler settings to local dependency builds. */
void configureProductCompiler(const BuildRunOptions& options);

}  // namespace sun::cli::commands
