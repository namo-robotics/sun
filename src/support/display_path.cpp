/** Keeps display-only path policy separate from source and artifact identity.
 */
#include "support/display_path.h"

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "support/terminal.h"
#include "support/terminal_format.h"

/** Renders paths for the current compiler invocation. */
namespace sun::support {
/** Isolates rendering policy between independent compiler threads. */
namespace {
thread_local std::optional<std::filesystem::path> displayRoot;
thread_local std::array<std::pair<std::filesystem::path, std::string>, 2>
    buildLabels;
}  // namespace

DisplayPathScope::DisplayPathScope(const std::filesystem::path& directory)
    : previous_(displayRoot) {
  if (!directory.empty()) {
    std::error_code error;
    auto absolute = std::filesystem::absolute(directory, error);
    if (!error) {
      displayRoot = absolute.lexically_normal();
    }
  }
}

DisplayPathScope::~DisplayPathScope() { displayRoot = std::move(previous_); }

BuildProgressScope::BuildProgressScope(const std::string& identity,
                                       const std::filesystem::path& output,
                                       const std::filesystem::path& tests) {
  previous_[0] = {std::filesystem::absolute(output).lexically_normal(),
                  identity};
  if (!tests.empty()) {
    previous_[1] = {std::filesystem::absolute(tests).lexically_normal(),
                    identity + " (tests)"};
  }
  // Change active labels only after both paths and labels are ready.
  previous_.swap(buildLabels);
}

BuildProgressScope::~BuildProgressScope() { previous_.swap(buildLabels); }

void logBuildProgress(const std::string& label,
                      const std::filesystem::path& output,
                      const std::optional<std::filesystem::path>& source) {
  if (messageEnabled("info")) {
    auto& stream = messageStream("info");
    std::string identity;
    if (!buildLabels[0].first.empty()) {
      const auto path = std::filesystem::absolute(output).lexically_normal();
      for (const auto& [artifact, name] : buildLabels) {
        if (artifact == path) {
          identity = name;
          break;
        }
      }
    }
    stream << label << terminalFileLabel(output, stream, identity) << "\n";
    stream.flush();
  }
  if (messageEnabled("debug")) {
    auto& stream = messageStream("debug");
    stream << label;
    if (source) {
      stream << std::filesystem::absolute(*source).string() << " -> ";
    }
    stream << std::filesystem::absolute(output).string() << "\n";
    stream.flush();
  }
}

void logPathMessage(const std::string& level, const std::string& label,
                    const std::filesystem::path& path,
                    const std::optional<std::filesystem::path>& output) {
  if (!messageEnabled(level)) {
    return;
  }
  auto& stream = messageStream(level);
  stream << label << displayPath(path);
  if (output) {
    stream << " -> " << displayPath(*output);
  }
  stream << "\n";
  stream.flush();
}

std::filesystem::path displayPathBase() {
  if (displayRoot) {
    return *displayRoot;
  }
  std::error_code error;
  return std::filesystem::current_path(error);
}

std::string displayPath(const std::filesystem::path& path) {
  const auto spelling = path.string();
  if (!displayRoot || path.empty() ||
      (spelling.front() == '<' && spelling.back() == '>')) {
    return path.string();
  }
  std::error_code error;
  auto absolute = std::filesystem::absolute(path, error);
  if (error) {
    return path.string();
  }
  absolute = absolute.lexically_normal();
  auto relative = absolute.lexically_relative(*displayRoot);
  if (!relative.empty() && *relative.begin() != "..") {
    return relative.string();
  }
  return absolute.string();
}
}  // namespace sun::support
