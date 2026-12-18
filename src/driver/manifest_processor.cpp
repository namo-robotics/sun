// manifest_processor.cpp — see manifest_processor.h

#include "driver/manifest_processor.h"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "abi/nominal_identity.h"
#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/manifest_ast.h"
#include "driver/build_graph.h"
#include "driver/c_bindings.h"
#include "driver/package.h"
#include "driver/sun_config.h"
#include "parsing/parser.h"
#include "support/error.h"
#include "support/sun_path.h"
#include "support/target_os.h"

using sun::ast::ManifestAST;

/** Coordinates compilation, dependency loading, linking, and program execution.
 */
namespace sun::driver {

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {
/** Holds the explicitly selected config while compiling a source dependency. */
thread_local const SunConfig* sourceConfig = nullptr;

/** Provides the configured names used when expanding manifest paths. */
std::map<std::string, std::string>& pathVariables() {
  static std::map<std::string, std::string> vars;
  return vars;
}

/** Holds consuming-project values while a Git entrypoint is being built. */
std::map<std::string, std::string>& dependencyPathVariables() {
  static std::map<std::string, std::string> vars;
  return vars;
}

/** Provides project and editor defaults when a source config has no value. */
std::map<std::string, std::string>& defaultPathVariables() {
  static std::map<std::string, std::string> vars;
  return vars;
}
}  // namespace

void ManifestProcessor::setPathVariable(const std::string& name,
                                        const std::string& value) {
  pathVariables()[name] = value;
}

void ManifestProcessor::setDefaultPathVariable(const std::string& name,
                                               const std::string& value) {
  defaultPathVariables()[name] = value;
}

std::map<std::string, std::string>
ManifestProcessor::exchangeDependencyPathVariables(
    std::map<std::string, std::string> values) {
  dependencyPathVariables().swap(values);
  return values;
}

const SunConfig* ManifestProcessor::exchangeSourceConfig(
    const SunConfig* config) {
  const auto* previous = sourceConfig;
  sourceConfig = config;
  return previous;
}

void ManifestProcessor::clearPathVariables() {
  pathVariables().clear();
  defaultPathVariables().clear();
  dependencyPathVariables().clear();
}

/** Expands configured paths, optionally tolerating undefined variables. */
static std::optional<std::string> expandVariables(const std::string& input,
                                                  const SunConfig* config,
                                                  bool required) {
  std::string out;
  size_t i = 0;
  while (i < input.size()) {
    if (input[i] != '$') {
      out += input[i++];
      continue;
    }
    const bool braced = i + 1 < input.size() && input[i + 1] == '{';
    size_t nameStart = i + (braced ? 2 : 1);
    size_t nameEnd = nameStart;
    while (nameEnd < input.size() &&
           (braced
                ? input[nameEnd] != '}'
                : (std::isalnum(static_cast<unsigned char>(input[nameEnd])) ||
                   input[nameEnd] == '_'))) {
      ++nameEnd;
    }
    if (nameEnd == nameStart) {
      sun::support::logAndThrowError(
          "expected a variable name after '$' in manifest entry '" + input +
          "'");
    }
    if (braced && nameEnd == input.size()) {
      sun::support::logAndThrowError("unterminated dependency reference: " +
                                     input);
    }
    std::string name = input.substr(nameStart, nameEnd - nameStart);
    if (braced) {
      ++nameEnd;
    }
    if (config && config->dependencies.count(name)) {
      if (pathVariables().count(name) ||
          dependencyPathVariables().count(name) ||
          defaultPathVariables().count(name) ||
          config->pathVariables.count(name) || std::getenv(name.c_str())) {
        sun::support::logAndThrowError("dependency path variable collision: " +
                                       name);
      }
      out += resolveConfigDependency(*config, name, input.substr(nameEnd))
                 .string();
      i = nameEnd;
      continue;
    }
    const std::string* value = nullptr;
    if (auto it = pathVariables().find(name); it != pathVariables().end()) {
      value = &it->second;
    }
    if (!value) {
      auto it = dependencyPathVariables().find(name);
      if (it != dependencyPathVariables().end()) {
        value = &it->second;
      }
    }
    if (!value && config) {
      auto it = config->pathVariables.find(name);
      if (it != config->pathVariables.end()) {
        value = &it->second;
      }
    }
    if (!value) {
      auto it = defaultPathVariables().find(name);
      if (it != defaultPathVariables().end()) {
        value = &it->second;
      }
    }
    if (value) {
      out += *value;
    } else if (const char* env = std::getenv(name.c_str())) {
      out += env;
    } else {
      if (!required) {
        return std::nullopt;
      }
      sun::support::logAndThrowError(
          "undefined path variable '$" + name + "' in manifest entry '" +
          input + "'; define it in sun-config.json, with --path-var " + name +
          "=<dir>, the sun.pathVariables editor setting, or in "
          "the environment");
    }
    i = nameEnd;
  }
  return out;
}

std::string ManifestProcessor::expandPathVariables(const std::string& input,
                                                   const SunConfig* config) {
  return *expandVariables(input, config, true);
}

std::optional<std::string> ManifestProcessor::tryExpandPathVariables(
    const std::string& input, const SunConfig* config) {
  return expandVariables(input, config, false);
}

const ManifestAST* ManifestProcessor::findManifest(
    const sun::ast::BlockExprAST& program) {
  for (const auto& stmt : program.getBody()) {
    if (stmt && stmt->getType() == sun::ast::ASTNodeType::MANIFEST) {
      return static_cast<const ManifestAST*>(stmt.get());
    }
  }
  return nullptr;
}

std::string ManifestProcessor::resolvePath(const std::string& path,
                                           const std::string& baseDir,
                                           const SunConfig* config,
                                           const std::string& targetTriple) {
  std::filesystem::path p(path);
  if (p.is_absolute()) {
    return path;
  }
  auto relative = std::filesystem::path(baseDir) / p;
  if (std::filesystem::exists(relative)) {
    return relative.lexically_normal().string();
  }
  if (config) {
    for (const auto& dir : config->sunPath) {
      auto candidate =
          std::filesystem::path(expandPathVariables(dir, config)) / p;
      if (std::filesystem::exists(candidate)) {
        return candidate.lexically_normal().string();
      }
    }
  }
  auto resolved = sun::support::SunPath::resolve(path);
  if (!resolved.empty()) {
    return resolved.string();
  }
  resolved = sun::support::SunPath::resolveInstalledBundle(path, targetTriple);
  if (!resolved.empty()) {
    return resolved.lexically_normal().string();
  }
  return path;
}

std::optional<SunConfig> ManifestProcessor::configFor(
    const std::string& baseDir, const std::string& targetTriple) {
  if (sourceConfig) {
    return *sourceConfig;
  }
  if (std::getenv("SUN_BUILD_CONTEXT")) {
    auto config = buildContextConfig();
    if (configTargetKey(config.targetTriple) != configTargetKey(targetTriple)) {
      sun::support::logAndThrowError(
          "child compiler target differs from custom build context; use sun "
          "build-compile");
    }
    return config;
  }
  if (auto config = configForBuildDirectory(baseDir, targetTriple)) {
    return config;
  }
  return SunConfig::findFrom(baseDir, targetTriple);
}

std::string ManifestProcessor::artifactIdentity(
    const std::string& entrypoint, const std::string& localId,
    const std::string& targetTriple) {
  const auto path = std::filesystem::absolute(entrypoint);
  const auto config = configFor(path.parent_path().string(), targetTriple);
  const auto name = localId.empty() ? path.stem().string() : localId;
  sun::abi::validateLibraryId(name);
  const auto identity = config && !config->packageId.empty()
                            ? config->packageId + "/" + name
                            : name;
  sun::abi::validateLibraryId(identity);
  return identity;
}

/** Resolve a package library without treating its identity as a filesystem
 * path. Same-package imports use built prerequisites; external packages remain
 * declared dependencies. Compiler libraries use the ordinary bundle search
 * directories.
 */
static std::string resolveLibraryReference(const std::string& reference,
                                           const std::string& baseDir,
                                           const SunConfig* config,
                                           const std::string& targetTriple) {
  const auto slash = reference.rfind('/');
  if (slash == std::string::npos || slash == 0 ||
      slash + 1 == reference.size()) {
    sun::support::logAndThrowError(
        "library reference must be package-id/entrypoint-name: " + reference);
  }
  std::istringstream components(reference);
  std::string component;
  while (std::getline(components, component, '/')) {
    if (component.empty() || component == "." || component == ".." ||
        component.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOP"
                                    "QRSTUVWXYZ0123456789_-.") !=
            std::string::npos) {
      sun::support::logAndThrowError("invalid library reference: " + reference);
    }
  }
  const auto package = reference.substr(0, slash);
  const auto name = reference.substr(slash + 1);
  if (package == "sun" && (name == "stdlib" || name == "tls")) {
    return ManifestProcessor::resolvePath(name + ".moon", baseDir, config,
                                          targetTriple);
  }
  if (!config) {
    sun::support::logAndThrowError(
        "library reference requires sun-config.json: " + reference);
  }
  std::filesystem::path resolved;
  if (package == config->packageId) {
    const auto entries = findConfigEntrypoints(*config, {name});
    const auto& entry = *entries.front();
    if (entry.type != ConfigEntrypoint::Type::Library) {
      sun::support::logAndThrowError("entrypoint is not a library: " +
                                     reference);
    }
    resolved =
        entry.outputName.empty()
            ? std::filesystem::path(ManifestProcessor::expandPathVariables(
                  "${SUN_BUILD}", config)) /
                  (name + ".moon")
            : std::filesystem::path(ManifestProcessor::expandPathVariables(
                  entry.outputName, config));
  } else if (config->dependencies.count(package)) {
    resolved =
        resolveConfigDependency(*config, package, "/lib/" + name + ".moon") /
        "lib" / (name + ".moon");
  } else if (auto found = config->resolvedDependencies.find(package);
             found != config->resolvedDependencies.end()) {
    resolved = std::filesystem::path(found->second) / "lib" / (name + ".moon");
  } else {
    sun::support::logAndThrowError("undeclared library dependency: " + package);
  }
  if (!std::filesystem::is_regular_file(resolved)) {
    sun::support::logAndThrowError(
        "library entrypoint is unavailable: " + reference +
        "; build same-package prerequisites with requires or select the "
        "dependency entrypoint");
  }
  return resolved.lexically_normal().string();
}

ResolvedManifest ManifestProcessor::process(const ManifestAST& manifest,
                                            const std::string& baseDir,
                                            const std::string& targetTriple) {
  generateCBindings(baseDir, targetTriple);
  ResolvedManifest out;
  out.baseDir = baseDir;

  // Explicit path variables win, followed by consuming-project overrides
  // during Git builds, then source config, defaults, and the environment.
  auto configOpt = sourceConfig ? std::optional<SunConfig>{}
                                : configFor(baseDir, targetTriple);
  const SunConfig* config =
      sourceConfig ? sourceConfig : (configOpt ? &*configOpt : nullptr);

  auto addSuns = [&](const std::vector<sun::ast::ManifestSunDependency>& suns) {
    for (const auto& sunDep : suns) {
      out.sunFiles.push_back(resolvePath(
          expandPathVariables(sunDep.path, config), baseDir, config));
    }
  };
  auto addMoons = [&](const std::vector<sun::ast::ManifestMoonDependency>&
                          moons) {
    for (const auto& moonDep : moons) {
      if (moonDep.url) {
        sun::support::logAndThrowError(
            "manifest library URLs are no longer supported; move the URL and "
            "hash to sun-config.json dependencies and use a package library "
            "reference");
      }
      const bool fileImport =
          std::filesystem::path(moonDep.path).extension() == ".moon" ||
          moonDep.path.find('$') != std::string::npos;
      std::string resolved =
          fileImport ? resolvePath(expandPathVariables(moonDep.path, config),
                                   baseDir, config, targetTriple)
                     : resolveLibraryReference(moonDep.path, baseDir, config,
                                               targetTriple);
      if (std::filesystem::path(resolved).extension() != ".moon" ||
          resolved.find("://") != std::string::npos) {
        sun::support::logAndThrowError(
            "manifest libraries must name package entrypoints or local .moon "
            "files");
      }
      if (moonDep.rename.has_value()) {
        out.moonImports.emplace_back(resolved, moonDep.rename.value(),
                                     moonDep.rename.value());
      } else {
        out.moonImports.emplace_back(resolved);
      }
    }
  };
  auto addProtos =
      [&](const std::vector<sun::ast::ManifestProtoDependency>& protos) {
        for (const auto& protoDep : protos) {
          out.protoFiles.push_back(resolvePath(
              expandPathVariables(protoDep.path, config), baseDir, config));
        }
      };
  auto addArchives =
      [&](const std::vector<sun::ast::ManifestArchiveDependency>& archives) {
        for (const auto& archiveDep : archives) {
          out.nativeArchives.push_back(
              {resolvePath(expandPathVariables(archiveDep.path, config),
                           baseDir, config),
               archiveDep.cpuFeatures, archiveDep.runtimeServices});
        }
      };

  // Entries from the target block matching the OS being compiled for. The
  // compilation's --target (host when absent) makes the choice, never the
  // manifest itself. Target-specific .sun files come before the shared list:
  // they define the per-OS primitives (constants, errno, socket options)
  // that the shared files consume, and later files may reference earlier
  // ones but not the other way round.
  auto addTestSuns =
      [&](const std::vector<sun::ast::ManifestSunDependency>& suns) {
        for (const auto& sunDep : suns) {
          out.testSunFiles.push_back(resolvePath(
              expandPathVariables(sunDep.path, config), baseDir, config));
        }
      };

  auto osName = sun::support::targetOsName(
      sun::support::resolvedTargetTriple(targetTriple));
  for (const auto& block : manifest.getTargets()) {
    if (!osName || block.os != *osName) {
      continue;
    }
    addSuns(block.suns);
    addTestSuns(block.testSuns);
  }

  addSuns(manifest.getSuns());
  addTestSuns(manifest.getTestSuns());
  addMoons(manifest.getMoons());
  addProtos(manifest.getProtos());
  addArchives(manifest.getArchives());

  for (const auto& block : manifest.getTargets()) {
    if (!osName || block.os != *osName) {
      continue;
    }
    addMoons(block.moons);
    addProtos(block.protos);
    addArchives(block.archives);
  }

  return out;
}

std::optional<ResolvedManifest> ManifestProcessor::fromEntrypointFile(
    const std::string& entrypointPath, const std::string& targetTriple) {
  std::filesystem::path filePath = std::filesystem::absolute(entrypointPath);
  std::string baseDir = filePath.parent_path().string();

  std::ifstream file(entrypointPath);
  if (!file.is_open()) {
    return std::nullopt;
  }
  std::stringstream buffer;
  buffer << file.rdbuf();
  std::string source = buffer.str();

  auto parser = sun::parsing::Parser::createStringParser(source);
  parser.setFilePath(entrypointPath);
  std::unique_ptr<sun::ast::BlockExprAST> ast;
  try {
    ast = parser.parseProgram();
  } catch (...) {
    return std::nullopt;
  }

  const auto* manifest = findManifest(*ast);
  if (!manifest) {
    return std::nullopt;
  }
  return process(*manifest, baseDir, targetTriple);
}

}  // namespace sun::driver
