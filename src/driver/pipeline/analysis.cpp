/** Loads imports and performs semantic analysis. */
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "abi/abi_compatibility_checker.h"
#include "ast/ast_children.h"
#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/expr_ast.h"
#include "ast/function_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/variable_creation_ast.h"
#include "driver/driver.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/program_interface_preparer.h"
#include "semantic_analysis/module_analyzer.h"
#include "moon_bundling/library_cache.h"
#include "moon_bundling/metadata_extractor.h"
#include "moon_bundling/moon_import.h"
#include "parsing/lowering_pass.h"
#include "parsing/parser.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "serialization/ast_serializer.h"
#include "stdlib_support.h"
#include "support/content_hash.h"
#include "support/error.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_stage.h"

/** Short name for the centrally defined timing stages. */
namespace TimingStages = sun::support::timing_stages;

using sun::ast::ASTNodeType;
using sun::ast::BlockExprAST;
using sun::ast::ExprAST;
using sun::ast::FunctionAST;
using sun::ast::ModuleAST;
using sun::moon_bundling::LibraryCache;
using sun::moon_bundling::MoonImport;
using sun::parsing::Parser;
using sun::support::logAndThrowError;
using sun::support::TimingStage;

/** Coordinates compilation, dependency loading, linking, and execution. */
namespace sun::driver {

/**
 * Check if stdlib.moon is included in moon imports
 */
bool hasStdlibImport(const std::vector<MoonImport>& moonImports) {
  for (const auto& moonImport : moonImports) {
    // Check if the path ends with stdlib.moon
    if (moonImport.path.find("stdlib.moon") != std::string::npos) {
      return true;
    }
  }
  return false;
}

/**
 * Does this block declare `class String` directly inside `module std`?
 * Interpolation desugars to `std.String` and `std.HeapAllocator`, so the
 * stdlib's own sources satisfy it without importing stdlib.moon — which
 * they cannot do, being that library.
 */
bool declaresStdlibString(const BlockExprAST& block) {
  for (const auto& stmt : block.getBody()) {
    if (stmt && stmt->getType() == ASTNodeType::SOURCE_FILE &&
        declaresStdlibString(static_cast<const BlockExprAST&>(*stmt))) {
      return true;
    }
    if (!stmt || stmt->getType() != ASTNodeType::MODULE) {
      continue;
    }
    const auto& module = static_cast<const ModuleAST&>(*stmt);
    if (module.getName() != "std") {
      continue;
    }
    for (const auto& member : module.getBody().getBody()) {
      if (!member || member->getType() != ASTNodeType::CLASS_DEFINITION) {
        continue;
      }
      if (static_cast<const sun::ast::ClassDefinitionAST&>(*member).getName() ==
          "String") {
        return true;
      }
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// Moon import processing
// ---------------------------------------------------------------------------

/** The AST roots of imported Moons and the startup order of their importer. */
struct LoadedMoonImports {
  std::vector<std::unique_ptr<sun::ast::MoonScopeAST>> rootNodes;
  uint32_t staticInitOrder = 0;
};

/**
 * Collects AST roots and startup order from validated imports and retains their
 * readers for linking. Explicit scopes preserve manifest aliases. Embedded
 * scopes are deduplicated and hidden from source lookup.
 */
static LoadedMoonImports loadMoonImports(
    Parser& parser, const std::vector<MoonImport>& moonImports) {
  LoadedMoonImports imports;
  if (moonImports.empty()) {
    return imports;
  }

  // Resolve the complete graph before any bundle declarations enter the AST.
  std::vector<std::unique_ptr<sun::moon_bundling::MoonReader>> readers;
  std::vector<sun::moon_bundling::MoonReader*> snapshots;
  for (const auto& moonImport : moonImports) {
    readers.push_back(parser.openMoonImport(moonImport));
    snapshots.push_back(readers.back().get());
  }
  abi::AbiCompatibilityChecker::current().validateImports(snapshots,
                                                          parser.getFilePath());

  std::set<std::string> supplied;
  // Only identical artifacts share a scope. Explicit listings expose their
  // public names; different embedded revisions remain separate and hidden.
  for (size_t i = 0; i < moonImports.size(); ++i) {
    auto& reader = *readers[i];
    const auto& hash = reader.getLibrary().content_hash();
    supplied.insert(hash);
    imports.rootNodes.push_back(
        parser.collectMoonImport(moonImports[i], reader, hash));
  }
  for (size_t i = 0; i < moonImports.size(); ++i) {
    auto& reader = *readers[i];
    for (const auto& module : reader.getLibrary().modules()) {
      const auto& metadata = module.metadata();
      imports.staticInitOrder =
          std::max(imports.staticInitOrder, metadata.static_init_order() + 1);
      const auto& hash = metadata.content_hash();
      if (!supplied.insert(hash).second) {
        continue;
      }
      auto scope = parser.collectMoonImport(MoonImport(moonImports[i].path),
                                            reader, hash);
      scope->setEmbeddedDependency(true);
      imports.rootNodes.push_back(std::move(scope));
    }
  }
  for (auto& reader : readers) {
    LibraryCache::instance().addBundle(std::move(reader));
  }
  return imports;
}

/** Checks for module name collisions and prepends distinct Moon AST roots. */
static void prependMoonRootNodes(
    BlockExprAST& blockAst,
    std::vector<std::unique_ptr<sun::ast::MoonScopeAST>> rootNodes) {
  if (rootNodes.empty()) {
    return;
  }

  // Collect top-level module names from source files
  std::unordered_set<std::string> sourceModuleNames;
  const auto collectNames = [&](auto&& self, const BlockExprAST& block) -> void {
    for (const auto& statement : block.getBody()) {
      if (statement->getType() == ASTNodeType::SOURCE_FILE) {
        self(self, static_cast<const BlockExprAST&>(*statement));
      } else if (statement->getType() == ASTNodeType::MODULE) {
        sourceModuleNames.insert(
            static_cast<const ModuleAST&>(*statement).getName());
      }
    }
  };
  collectNames(collectNames, blockAst);

  // Collect, deduplicate, and check for collisions in one pass
  std::vector<std::unique_ptr<ExprAST>> distinctRootNodes;
  std::unordered_set<std::string> seenHashes;
  std::unordered_map<std::string, std::pair<std::string, std::string>>
      moduleProviders;  // module_name -> (moon_path, content_hash)

  for (auto& rootNode : rootNodes) {
    if (!rootNode) {
      continue;
    }

    auto& moonScope = *rootNode;
    const std::string& hash = moonScope.getContentHash();
    const std::string& moonPath = moonScope.getMoonPath();

    // Skip duplicate moons (same content hash)
    if (!seenHashes.insert(hash).second) {
      continue;
    }

    // Embedded dependency scopes supply identities, not source module names.
    if (moonScope.isEmbeddedDependency()) {
      distinctRootNodes.push_back(std::move(rootNode));
      continue;
    }
    // Check for module name collisions
    for (const auto& bodyExpr : moonScope.getBody().getBody()) {
      if (bodyExpr->getType() == ASTNodeType::MODULE) {
        auto& mod = static_cast<ModuleAST&>(*bodyExpr);
        const std::string& modName = mod.getName();

        // Check collision with source file modules
        if (sourceModuleNames.count(modName)) {
          logAndThrowError("Module name collision: module '" + modName +
                           "' from '" + moonPath +
                           "' conflicts with a module in the source files.");
        }

        // Check collision with other moon modules
        auto it = moduleProviders.find(modName);
        if (it != moduleProviders.end()) {
          if (it->second.second != hash) {
            logAndThrowError("Module name collision: module '" + modName +
                             "' is provided by both '" + it->second.first +
                             "' and '" + moonPath +
                             "'. Use module aliasing to resolve.");
          }
        } else {
          moduleProviders[modName] = {moonPath, hash};
        }
      }
    }

    distinctRootNodes.push_back(std::move(rootNode));
  }

  if (!distinctRootNodes.empty()) {
    blockAst.prependExpressions(std::move(distinctRootNodes));
  }
}

/**
 * Move everything the program declares itself (every top-level node that is
 * not an imported bundle's scope) into one MoonScopeAST for the bundle being
 * built, named by its `$hash$` prefix. Imported scopes stay where they are.
 */
static void wrapOwnBundle(BlockExprAST& blockAst,
                          const std::string& scopeName) {
  auto ownBody = std::make_unique<BlockExprAST>();
  std::vector<std::unique_ptr<ExprAST>> imported;
  for (auto& expr : blockAst.mutableBody()) {
    if (expr->getType() == ASTNodeType::MOON_SCOPE) {
      imported.push_back(std::move(expr));
    } else {
      ownBody->addExpression(std::move(expr));
    }
  }
  blockAst.mutableBody() = std::move(imported);
  blockAst.addExpression(
      sun::ast::MoonScopeAST::forOwnBundle(scopeName, std::move(ownBody)));
}

/**
 * Bind the program's own C externs to the archives the bundle being built
 * carries: an extern whose link name is a key of `renames` is emitted, and
 * recorded in the bundle's metadata, under the prefixed value. Imported
 * bundles' scopes are left alone; their externs were bound when they were
 * built. Link names no rename applies to are collected in `unmapped`.
 */
static void renameOwnExterns(BlockExprAST& block,
                             const std::map<std::string, std::string>& renames,
                             std::vector<std::string>& unmapped) {
  for (auto& stmt : block.mutableBody()) {
    if (!stmt) {
      continue;
    }
    switch (stmt->getType()) {
      case ASTNodeType::SOURCE_FILE:
        renameOwnExterns(static_cast<BlockExprAST&>(*stmt), renames, unmapped);
        break;
      case ASTNodeType::MODULE:
        renameOwnExterns(static_cast<ModuleAST&>(*stmt).mutableBody(), renames,
                         unmapped);
        break;
      case ASTNodeType::FUNCTION: {
        auto& func = static_cast<FunctionAST&>(*stmt);
        if (!func.isCExtern()) {
          break;
        }
        auto& proto = func.getProtoMut();
        auto it = renames.find(proto.getLinkName());
        if (it != renames.end()) {
          proto.setLinkName(it->second);
        } else {
          unmapped.push_back(proto.getLinkName());
        }
        break;
      }
      case ASTNodeType::VARIABLE_CREATION: {
        auto& variable = static_cast<sun::ast::VariableCreationAST&>(*stmt);
        if (!variable.isCExtern()) {
          break;
        }
        auto it = renames.find(variable.getLinkName());
        if (it != renames.end()) {
          variable.setLinkName(it->second);
        } else {
          unmapped.push_back(variable.getLinkName());
        }
        break;
      }
      default:
        break;
    }
  }
}

/**
 * Appends the serialized form of every statement the program wrote itself to
 * `out`. Blocks are flattened and imported moon scopes are skipped. Each
 * statement is prefixed with its length so neighbours cannot run together.
 */
static void appendOwnSourceBytes(const ExprAST& node,
                                 sun::serialization::ASTSerializer& serializer,
                                 std::string& out) {
  if (node.getType() == ASTNodeType::MOON_SCOPE) {
    return;
  }
  if (node.getType() == ASTNodeType::BLOCK ||
      node.getType() == ASTNodeType::SOURCE_FILE) {
    sun::ast::forEachChild(node, [&](const ExprAST& child) {
      appendOwnSourceBytes(child, serializer, out);
    });
    return;
  }
  auto bytes = serializer.serialize(node).SerializeAsString();
  out += std::to_string(bytes.size()) + ":" + bytes;
}

/**
 * Returns a hash that identifies a program by its own statements. Imported
 * moon scopes are left out because they already carry their own identity.
 */
static std::string computeOwnSourceHash(const BlockExprAST& blockAst) {
  sun::serialization::ASTSerializer serializer;
  std::string source;
  appendOwnSourceBytes(blockAst, serializer, source);
  return sun::support::blake3Hex(source);
}

std::unique_ptr<BlockExprAST> Driver::prepareProgramForAnalysis(
    std::unique_ptr<BlockExprAST>&& parsedAst, Parser& parser) {
  if (parsedAst->getType() == ASTNodeType::SOURCE_FILE) {
    auto program = std::make_unique<BlockExprAST>();
    program->setKind(sun::ast::BlockKind::Module);
    program->addExpression(std::move(parsedAst));
    parsedAst = std::move(program);
  }
  auto& blockAst = *parsedAst;
  // Lower the lossless parse tree into the core AST before semantic analysis
  sun::parsing::LoweringPass lowering;
  {
    TimingStage loweringTiming(TimingStages::Lowering);
    lowering.run(blockAst);
  }

  // Interpolation desugars to std.String / std.HeapAllocator, so those types
  // have to come from somewhere: an imported stdlib.moon, or — when
  // compiling the standard library itself — its own sources.
  if ((parser.usesStringInterpolation() || lowering.usedInterpolation()) &&
      !hasStdlibImport(moonImports_) && !declaresStdlibString(blockAst)) {
    logAndThrowError(
        "String interpolation requires the standard library. Add "
        "'moon \"stdlib.moon\"' to your manifest or use --moon stdlib.moon");
  }
  // Inject AST stubs from moon imports before semantic analysis
  {
    TimingStage moonImportsTiming(TimingStages::MoonImports);
    auto imports = loadMoonImports(parser, moonImports_);
    prependMoonRootNodes(blockAst, std::move(imports.rootNodes));
    staticInitOrder_ = imports.staticInitOrder;
  }

  // Bind the program's own C externs to the archives it carries before its
  // scope is wrapped and before metadata is extracted, so the bundle and its
  // importers agree on every symbol name.
  unmappedExternLinkNames_.clear();
  renameOwnExterns(blockAst, externRenames_, unmappedExternLinkNames_);

  // A bundle build compiles its own sources under the bundle's `$hash$`
  // scope, as a sibling of the imported bundles, so its names come out the
  // way importers will compute them.
  if (!ownBundleHash_.empty()) {
    wrapOwnBundle(blockAst, "$" + ownBundleHash_ + "$");
  }
  return std::move(parsedAst);
}

/** Run the legacy serial checking pipeline without constructing semantic
 * output. Module workers will use the same stage boundaries with independently
 * published results; this adapter retains the existing whole-program output
 * consumer.
 * @param source Prepared syntax retained by the driver.
 * @param session Shared registries and cached specialization work.
 * @param artifactHash Stable identity for this compilation.
 * @param groupInitializers Whether startup follows the input file list.
 * @return Checked results, or the failing stage's diagnostic and partial work.
 */
static semantic_analysis::AnalysisOutcome<
    std::unique_ptr<const semantic_analysis::ProgramAnalysisResult>>
analyzeProgram(
    BlockExprAST& source,
    const std::shared_ptr<semantic_analysis::AnalysisSession>& session,
    const std::string& artifactHash, bool groupInitializers) {
  auto preparation =
      semantic_analysis::ProgramInterfacePreparer(session).prepare(
          source, artifactHash, groupInitializers);
  if (!preparation.hasSucceeded()) {
    return {.partial = std::move(preparation.partial),
            .error = std::move(preparation.error)};
  }
  const auto interface = std::move(preparation.result);
  for (const auto module : interface->getSourceModuleIds()) {
    auto outcome =
        semantic_analysis::ModuleAnalyzer(interface, session, module).analyze();
    if (!outcome.hasSucceeded()) {
      return {.partial = std::move(outcome.partial),
              .error = std::move(outcome.error)};
    }
  }
  return session->finalizeProgramAnalysis();
}

semantic_analysis::AnalysisOutcome<Driver::CompilationOutput,
                                   semantic_analysis::program::SemanticSnapshot>
Driver::runSemanticAnalysis(BlockExprAST& blockAst,
                            std::shared_ptr<AnalysisSession> analysisSession) {
  if (!analysisSession) {
    analysisSession = std::make_shared<AnalysisSession>();
  }
  CompilationOutput result;
  result.staticInitOrder = staticInitOrder_;
  try {
    TimingStage semanticAnalysisTiming(TimingStages::SemanticAnalysis);
    const auto artifactHash = ownBundleHash_.empty()
                                  ? computeOwnSourceHash(blockAst)
                                  : ownBundleHash_;
    auto analysis = analyzeProgram(blockAst, analysisSession, artifactHash,
                                   groupModuleInitializers_);
    auto construction =
        semantic_analysis::program::SemanticUnitBuilder::constructProgram(
            std::move(analysis));
    if (!construction.hasSucceeded()) {
      return {.partial = std::move(construction.partial),
              .error = std::move(construction.error)};
    }
    result.semanticUnit = std::move(construction.result);
    if (!ownBundleHash_.empty()) {
      semantic_analysis::AnalysisContext metadataContext(analysisSession);
      result.libraryMetadata = moon_bundling::prepareLibraryMetadata(
          blockAst, metadataContext, *result.semanticUnit, artifactHash);
    }
  } catch (const support::SunError& error) {
    return {.error = error};
  }
  writeDebugScopes(*analysisSession);
  return {.result = std::move(result)};
}

}  // namespace sun::driver
