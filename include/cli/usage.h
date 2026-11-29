// usage.h — the help and version text of the `sun` command line.
//
// The text is produced as strings rather than printed directly, so the option
// parser can hand it back as a command message and tests can read it.

#pragma once

#include <string>

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli {

/**
 * The full help text, using the canonical executable name `sun`.
 */
std::string renderUsage();

/**
 * The line `sun --version` prints: version name, git hash, and UTC build time.
 */
std::string renderVersionLine();

// Usage line of `sun fmt`.
extern const std::string kFmtUsage;

// Usage line of `sun test` shown after an unknown option; lists every flag.
extern const std::string kTestUsageFull;

// Usage line of `sun test` shown when no entrypoint was named.
extern const char* const kTestUsageBrief;

/** Renders declared options for the named command; empty names select run. */
std::string renderDeclaredOptions(const std::string& command);

}  // namespace sun::cli
