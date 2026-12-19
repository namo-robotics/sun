/** Implements the parsed dependency path command. */
#include "cli/commands/dependency_path_command.h"

#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>

#include <exception>
#include <optional>
#include <string>
#include <vector>

#include "cli/command_support.h"
#include "cli/sun_command.h"
#include "driver/build_graph.h"
#include "support/error.h"

/** Executes parsed Sun commands. */
namespace sun::cli::commands {
int DependencyPathCommand::run() const {
  const auto& options = options_;
  try {
    const bool host = options.host;
    auto context = sun::driver::readBuildContext();
    auto* roots =
        context.getObject(host ? "host_dependencies" : "dependencies");
    auto path = roots ? roots->getString(options.package) : std::nullopt;
    if (!path && host) {
      if (auto* errors = context.getObject("host_errors")) {
        if (auto error = errors->getString(options.package)) {
          sun::support::logAndThrowError("host dependency unavailable: " +
                                         error->str());
        }
      }
    }
    if (!path) {
      sun::support::logAndThrowError(
          "dependency is absent from build context: " + options.package);
    }
    llvm::outs() << *path << "\n";
    return 0;
  } catch (const sun::support::SunError& e) {
    return reportSunError(e);
  } catch (const std::exception& e) {
    return reportUnexpectedError(e);
  }
}

int runDependencyPathCommand(const std::vector<std::string>& args) {
  std::vector<std::string> commandArgs{"dependency-path"};
  commandArgs.insert(commandArgs.end(), args.begin(), args.end());
  return dispatchSunCommand(parseSunCommand(commandArgs));
}

}  // namespace sun::cli::commands
