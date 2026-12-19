/** Describes output owned by informational and invalid commands. */
#pragma once

#include <string>

/** Stores command output independently of execution. */
namespace sun::cli {
/** Holds a command's output stream, text, and process exit status. */
struct CommandMessage {
  /** Selects the stream used to print command output. */
  enum class Stream { Out, Err };

  int exitCode = 0;
  Stream stream = Stream::Err;
  std::string text;
};
}  // namespace sun::cli
