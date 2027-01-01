/** Parses compiler inputs, retains source files, and provides entrypoints. */
#include <llvm/Support/raw_ostream.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ast/block_expr_ast.h"
#include "driver/c_bindings.h"
#include "driver/driver.h"
#include "driver/manifest_processor.h"
#include "driver/sun_value.h"
#include "moon_bundling/moon_import.h"
#include "moon_bundling/proto_importer.h"
#include "parsing/doc_comments.h"
#include "parsing/parser.h"
#include "semantic_analysis/analysis_session.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/display_path.h"
#include "support/error.h"
#include "support/source_manager.h"
#include "support/terminal.h"

using sun::ast::BlockExprAST;
using sun::driver::SunValue;
using sun::driver::VoidValue;
using sun::moon_bundling::MoonImport;
using sun::parsing::Parser;
using sun::semantic_analysis::AnalysisSession;
using sun::support::logAndThrowError;
using sun::support::SourceManager;
using sun::support::SunError;

/** Coordinates compilation, dependency loading, linking, and execution. */
namespace sun::driver {

SunValue Driver::executeString(const std::string& source, int argc, char** argv,
                               const std::string& filePath) {
  groupModuleInitializers_ = false;
  std::string effectivePath = filePath;
  if (!filePath.empty()) {
    std::filesystem::path sourcePath = std::filesystem::absolute(filePath);
    baseDir = sourcePath.parent_path().string();
    effectivePath = sourcePath.string();
  } else {
    // Anonymous source (e.g., from executeString in tests)
    effectivePath = SourceManager::instance().addAnonymousSource(source);
  }

  ctx->mainModule->setSourceFileName(effectivePath);

  // Register source for error reporting
  if (!filePath.empty()) {
    SourceManager::instance().addSource(effectivePath, source);
  }

  auto parser = Parser::createStringParser(source);
  parser.setBaseDir(baseDir);
  if (!filePath.empty()) {
    parser.setFilePath(filePath);
  } else {
    parser.setFilePath(effectivePath);
  }

  auto blockAst = parser.parseProgram();
  auto output = compileAst(std::move(blockAst), parser, true);
  if (!output.semanticUnit) {
    return VoidValue{};
  }
  return executeJITModule(argc, argv);
}

SunValue Driver::executeFile(const std::string& filename, int argc,
                             char** argv) {
  std::filesystem::path filePath = std::filesystem::absolute(filename);
  std::string baseDirPath = filePath.parent_path().string();
  std::string canonical = std::filesystem::canonical(filePath).string();

  std::ifstream file(filename);
  if (!file.is_open()) {
    sun::support::messageStream("error")
        << "Could not open file '" << sun::support::displayPath(filename)
        << "'\n";
    return VoidValue{};
  }
  std::stringstream buffer;
  buffer << file.rdbuf();
  std::string source = buffer.str();

  // First parse to check for manifest
  auto preParser = Parser::createStringParser(source);
  preParser.setFilePath(canonical);
  auto preAst = preParser.parseProgram();

  std::vector<std::string> sunFiles;
  std::vector<MoonImport> moonImports = moonImports_;
  std::vector<std::string> protoFiles = protoFiles_;

  if (const auto* manifest = ManifestProcessor::findManifest(*preAst)) {
    // Manifest found - collect all dependencies. The module's triple picks
    // which target: blocks apply (the host's for JIT execution).
    auto resolved = ManifestProcessor::process(
        *manifest, baseDirPath, ctx->mainModule->getTargetTriple());
    sunFiles = std::move(resolved.sunFiles);
    moonImports.insert(moonImports.end(), resolved.moonImports.begin(),
                       resolved.moonImports.end());
    protoFiles.insert(protoFiles.end(), resolved.protoFiles.begin(),
                      resolved.protoFiles.end());
    manifestArchivePaths_.clear();
    for (auto& archive : resolved.nativeArchives) {
      manifestArchivePaths_.push_back(std::move(archive.path));
    }
    // test_files are part of the program only when building the test binary
    hasTests_ |= !resolved.testSunFiles.empty();
    if (testHandling_ == TestHandling::Compile) {
      sunFiles.insert(sunFiles.end(), resolved.testSunFiles.begin(),
                      resolved.testSunFiles.end());
    }
  }

  // Add the entrypoint file itself
  sunFiles.insert(sunFiles.begin(), canonical);

  // Analyze all source files in one compilation session.
  return executeFiles(sunFiles, moonImports, argc, argv, protoFiles);
}

Parser Driver::prepareStringParser(const std::string& source,
                                   const std::string& filePath) {
  groupModuleInitializers_ = false;
  std::string effectivePath = filePath;
  if (!filePath.empty()) {
    std::filesystem::path sourcePath = std::filesystem::absolute(filePath);
    baseDir = sourcePath.parent_path().string();
    effectivePath = sourcePath.string();
  } else {
    // Anonymous source
    effectivePath = SourceManager::instance().addAnonymousSource(source);
  }

  ctx->mainModule->setSourceFileName(effectivePath);

  // Register source for error reporting
  SourceManager::instance().addSource(effectivePath, source);

  auto parser = Parser::createStringParser(source);
  parser.setBaseDir(baseDir);
  if (!filePath.empty()) {
    parser.setFilePath(filePath);
  } else {
    parser.setFilePath(effectivePath);
  }
  return parser;
}

Driver::CompilationOutput Driver::compileString(const std::string& source,
                                                const std::string& filePath) {
  auto parser = prepareStringParser(source, filePath);
  auto blockAst = parser.parseProgram();
  return compileAst(std::move(blockAst), parser, false);
}

Driver::AnalyzedProgram Driver::analyzeString(const std::string& source,
                                              const std::string& filePath) {
  AnalyzedProgram result;
  result.analysisSession = std::make_shared<AnalysisSession>();
  try {
    auto parser = prepareStringParser(source, filePath);
    result.ast = parser.parseProgram();
    if (result.ast) {
      sun::parsing::attachDocComments(*result.ast, source);
      result.ast = prepareProgramForAnalysis(std::move(result.ast), parser);
      auto outcome = runSemanticAnalysis(*result.ast, result.analysisSession);
      result.semantic = std::move(outcome.result.semanticUnit);
      result.partial = std::move(outcome.partial);
      result.error = std::move(outcome.error);
    }
  } catch (const SunError& error) {
    result.error = error;
  }
  return result;
}

Driver::AnalyzedProgram Driver::analyzeFiles(
    const std::vector<std::string>& sourceFiles,
    const std::vector<MoonImport>& moonImports,
    const std::vector<std::string>& protoFiles,
    const std::map<std::string, std::string>& sourceOverrides) {
  AnalyzedProgram result;
  result.analysisSession = std::make_shared<AnalysisSession>();
  moonImports_ = moonImports;
  try {
    result.ast = parseSourceFiles(sourceFiles, protoFiles, sourceOverrides);
    auto stubParser = Parser::createStringParser("");
    result.ast = prepareProgramForAnalysis(std::move(result.ast), stubParser);
    auto outcome = runSemanticAnalysis(*result.ast, result.analysisSession);
    result.semantic = std::move(outcome.result.semanticUnit);
    result.partial = std::move(outcome.partial);
    result.error = std::move(outcome.error);
  } catch (const SunError& error) {
    result.error = error;
  }
  return result;
}

void Driver::compileFile(const std::string& filename) {
  std::filesystem::path filePath = std::filesystem::absolute(filename);
  std::string baseDirPath = filePath.parent_path().string();
  std::string canonical = std::filesystem::canonical(filePath).string();

  std::ifstream file(filename);
  if (!file.is_open()) {
    sun::support::messageStream("error")
        << "Could not open file '" << sun::support::displayPath(filename)
        << "'\n";
    return;
  }
  std::stringstream buffer;
  buffer << file.rdbuf();
  std::string source = buffer.str();

  // First parse to check for manifest
  auto preParser = Parser::createStringParser(source);
  preParser.setFilePath(canonical);
  auto preAst = preParser.parseProgram();

  std::vector<std::string> sunFiles;
  std::vector<MoonImport> moonImports = moonImports_;
  std::vector<std::string> protoFiles = protoFiles_;

  if (const auto* manifest = ManifestProcessor::findManifest(*preAst)) {
    // Manifest found - collect all dependencies. The module's triple picks
    // which target: blocks apply (the host's for JIT execution).
    auto resolved = ManifestProcessor::process(
        *manifest, baseDirPath, ctx->mainModule->getTargetTriple());
    sunFiles = std::move(resolved.sunFiles);
    moonImports.insert(moonImports.end(), resolved.moonImports.begin(),
                       resolved.moonImports.end());
    protoFiles.insert(protoFiles.end(), resolved.protoFiles.begin(),
                      resolved.protoFiles.end());
    manifestArchivePaths_.clear();
    for (auto& archive : resolved.nativeArchives) {
      manifestArchivePaths_.push_back(std::move(archive.path));
    }
    // test_files are part of the program only when building the test binary
    hasTests_ |= !resolved.testSunFiles.empty();
    if (testHandling_ == TestHandling::Compile) {
      sunFiles.insert(sunFiles.end(), resolved.testSunFiles.begin(),
                      resolved.testSunFiles.end());
    }
  }

  // Add the entrypoint file itself
  sunFiles.insert(sunFiles.begin(), canonical);

  // Analyze all source files in one compilation session.
  compileFiles(sunFiles, moonImports, protoFiles);
}

void Driver::parseSynthesizedProtoModules(
    const std::vector<sun::moon_bundling::SynthesizedProtoModule>& protoModules,
    BlockExprAST& program) {
  for (const auto& synthesized : protoModules) {
    // Registered under its pseudo-path so diagnostics cite the .proto and
    // show the synthesized source line
    SourceManager::instance().addSource(synthesized.pseudoPath,
                                        synthesized.sunSource);
    if (dumpProtoSun_) {
      llvm::outs() << "// ==== " << synthesized.pseudoPath << " ====\n"
                   << synthesized.sunSource << "\n";
    }
    auto parser = Parser::createStringParser(synthesized.sunSource);
    parser.setFilePath(synthesized.pseudoPath);
    auto blockAst = parser.parseProgram();
    if (!blockAst) {
      throw SunError(
          SunError::Kind::Parse,
          "Failed to parse synthesized module for " + synthesized.pseudoPath);
    }
    sun::parsing::attachDocComments(*blockAst, synthesized.sunSource);
    program.addExpression(std::move(blockAst));
  }
}

std::unique_ptr<BlockExprAST> Driver::parseSourceFiles(
    const std::vector<std::string>& sourceFiles,
    const std::vector<std::string>& protoFiles,
    const std::map<std::string, std::string>& sourceOverrides,
    const std::vector<sun::moon_bundling::SynthesizedProtoModule>&
        protoModules) {
  groupModuleInitializers_ = true;
  if (sourceFiles.empty()) {
    throw SunError(SunError::Kind::Parse, "No source files specified");
  }

  ctx->mainModule->setSourceFileName(
      std::filesystem::canonical(sourceFiles.front()).string());
  generateCBindings(
      std::filesystem::absolute(sourceFiles.front()).parent_path().string(),
      ctx->mainModule->getTargetTriple());

  auto program = std::make_unique<BlockExprAST>();
  program->setKind(sun::ast::BlockKind::Module);
  program->mutableBody().reserve(sourceFiles.size());

  for (const auto& filename : sourceFiles) {
    std::filesystem::path filePath = std::filesystem::absolute(filename);
    std::string canonical = std::filesystem::canonical(filePath).string();

    std::string source;
    auto override = sourceOverrides.find(canonical);
    if (override != sourceOverrides.end()) {
      source = override->second;
    } else {
      std::ifstream file(filename);
      if (!file.is_open()) {
        throw SunError(SunError::Kind::Parse,
                       "Could not open file '" + filename + "'");
      }
      std::stringstream buffer;
      buffer << file.rdbuf();
      source = buffer.str();
    }

    // Register source for error reporting
    SourceManager::instance().addSource(canonical, source);

    // Parse independently; the driver loads dependencies for the whole program.
    auto parser = Parser::createStringParser(source);
    parser.setFilePath(canonical);

    auto blockAst = parser.parseProgram();
    if (!blockAst) {
      throw SunError(SunError::Kind::Parse, "Failed to parse " + filename);
    }
    sun::parsing::attachDocComments(*blockAst, source);
    program->addExpression(std::move(blockAst));
  }

  // Native protobuf import: each .proto becomes ordinary Sun source, parsed
  // like any other file so the program AST (and everything after it) sees
  // normal code
  const auto importedModules =
      sun::moon_bundling::ProtoImporter::importAll(protoFiles, baseDir);
  parseSynthesizedProtoModules(importedModules, *program);
  parseSynthesizedProtoModules(protoModules, *program);

  return program;
}

Driver::CompilationOutput Driver::compileFiles(
    const std::vector<std::string>& sourceFiles,
    const std::vector<MoonImport>& moonImports,
    const std::vector<std::string>& protoFiles,
    const std::map<std::string, std::string>& sourceOverrides,
    const std::vector<sun::moon_bundling::SynthesizedProtoModule>&
        protoModules) {
  auto program = parseSourceFiles(sourceFiles, protoFiles, sourceOverrides,
                                  protoModules);
  auto stubParser = Parser::createStringParser("");
  moonImports_ = moonImports;
  return compileAst(std::move(program), stubParser, false);
}

SunValue Driver::executeFiles(const std::vector<std::string>& sourceFiles,
                              const std::vector<MoonImport>& moonImports,
                              int argc, char** argv,
                              const std::vector<std::string>& protoFiles) {
  auto program = parseSourceFiles(sourceFiles, protoFiles, {});
  auto stubParser = Parser::createStringParser("");
  moonImports_ = moonImports;
  auto output = compileAst(std::move(program), stubParser, true);
  if (!output.semanticUnit) {
    return VoidValue{};
  }
  return executeJITModule(argc, argv);
}

}  // namespace sun::driver
