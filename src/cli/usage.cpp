// usage.cpp — the help and version text of the `sun` command line.

#include "cli/usage.h"

#include <string>

#include "generated/sun_build_timestamp.h"
#include "generated/sun_version.h"

/** Parses command-line options and runs the selected compiler command. */
namespace sun::cli {

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

// Everything in the help text below its first line, which names the program.
/** Renders the compiler overview and its declared option listing. */
std::string usageBody() {
  return std::string(
             "Commands:\n"
             "  build            Build the nearest sun-config.json and its "
             "projects\n"
             "                   --config <file> --package <id> --entrypoint "
             "<name>\n"
             "                   --all builds every enabled entrypoint\n"
             "  resolve          Resolve --dependency <package-id> and print "
             "its root "
             "as JSON\n"
             "  dep install      Install dependencies (--dry-run previews "
             "changes)\n"
             "  describe         Print resolved project and entrypoint paths "
             "as JSON\n"
             "                   --field build_root|install_root|package_id "
             "prints "
             "plain text\n"
             "  dependency-path  Read a resolved dependency from a custom "
             "build "
             "context\n"
             "  build-compile    Compile the custom build target with "
             "inherited "
             "settings\n"
             "  bindgen          Generate Sun bindings from C headers (see sun "
             "bindgen "
             "--help)\n"
             "\n"
             "Environment:\n"
             "  SUN_LOG_LEVEL     debug, info (default), warn, or error\n"
             "\n") +
         renderDeclaredOptions("") +
         "\n"
         "Subcommands:\n"
         "  fmt [--check] <file.sun|sun-config.json|directory>...\n"
         "                    Format files in place; directories are searched "
         "recursively\n"
         "                    (--check: exit 1 if formatting would change a "
         "file)\n"
         "  test [--test-sequential] [--test-filter <pattern>] <script.sun> "
         "[-- "
         "args...]\n"
         "                    JIT-run the program's test functions (parallel "
         "by "
         "default);\n"
         "                    exit 0 when every test passes\n"
         "\n"
         "Arguments after -- are passed to main(argc, "
         "argv).\n"
         "\n"
         "sun-config.json files in the entrypoint's folder and its parents "
         "define "
         "sun_path,\n"
         "path_variables and entrypoints (nearest definitions win; \"root\": "
         "true "
         "stops the\n"
         "search). They override --path-var, editor settings and the "
         "environment. A "
         "config\n"
         "that declares entrypoints can stand in for them: `sun -c "
         "sun-config.json` "
         "builds\n"
         "every product, `sun test sun-config.json` runs every suite, and "
         "plain "
         "`sun\n"
         "sun-config.json` runs the single binary entrypoint.\n"
         "\n"
         "Examples:\n"
         "  sun program.sun                              # JIT execute\n"
         "  sun --emit-moon -o lib.moon module.sun       # Create library\n"
         "  sun --lib-path build/ program.sun            # Use precompiled "
         "libs\n";
}

}  // namespace

const std::string kFmtUsage = std::string(
                                  "Usage: sun fmt [--check] [--no-ignore] "
                                  "<file.sun|sun-config.json|directory>...\n") +
                              renderDeclaredOptions("fmt");

const std::string kTestUsageFull =
    std::string("Usage: sun test [options] <script.sun> [-- args...]\n") +
    renderDeclaredOptions("test");

const char* const kTestUsageBrief =
    "Usage: sun test [--test-sequential] "
    "[--test-filter <pattern>] <script.sun> [-- args...]\n";

/** Returns command-line help using the canonical executable name `sun`. */
std::string renderUsage() {
  return "Usage: sun [options] <script.sun> [-- args...]\n" + usageBody();
}

/** Returns the compiler version text displayed by the command line. */
std::string renderVersionLine() {
  const std::string name = SUN_VERSION_NAME;
  return std::string("sun") + (name.empty() ? "" : " " + name) + " (" +
         SUN_GIT_HASH + ", built " + SUN_BUILD_TIMESTAMP + ")\n";
}

}  // namespace sun::cli
