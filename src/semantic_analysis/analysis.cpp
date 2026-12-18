/** @file Coordinates semantic traversal and publishes the completed program. */

#include "ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/passes/declaration_naming_pass.h"
#include "semantic_analysis/program/builder/semantic_program_builder.h"
#include "semantic_analysis/semantic_analyzer.h"

/** Resolves declarations and constructs owned semantic operations. */
namespace sun::semantic_analysis {

void SemanticAnalyzer::analyzeExpr(sun::ast::ExprAST& expr,
                                   sun::types::TypePtr expectedType) {
  SemanticContext::SourceFileGuard sourceFile(ctx_, expr.getSourceFileId());
  SemanticContext::LocationGuard location(ctx_, expr.getLocation());
  passes::assignLocalDeclarationName(ctx_.expressionFacts(), expr,
                                     ctx_.getCurrentScopePath());
  if (!declarations_.tryAnalyzeDeclaration(expr) &&
      !bodies_.tryAnalyzeStatement(expr, expectedType)) {
    expressions_.analyzeExpression(expr, expectedType);
  }
}

std::unique_ptr<const program::SemanticProgram>
SemanticAnalyzer::analyzeProgram(
    ast::BlockExprAST& block, const std::string& artifactHash,
    std::unique_ptr<const program::SemanticSnapshot>* partial) {
  if (builder().constructionEnabled()) {
    support::logAndThrowError("Cannot nest semantic program construction");
  }
  builder_ = std::make_unique<program::SemanticProgramBuilder>(ctx_);
  builder().setConstructionEnabled(true);
  /** Release partial output after success or a diagnostic; do not retry
   * analysis. */
  auto reset = llvm::make_scope_exit([&] {
    generics_.discardPendingBodies();
    builder_ = std::make_unique<program::SemanticProgramBuilder>(ctx_);
  });
  if (partial) {
    partial->reset();
  }
  try {
    prepareImports(block);
    analyzePreparedProgram(block, artifactHash);
    // Expanded interface defaults retain derived identities in exported syntax.
    PersistentDeclarationId::assignOriginals(block, ctx_.state().declarationRegistry,
                                             artifactHash);
    return builder().finishProgramConstruction();
  } catch (...) {
    if (partial) {
      *partial = builder().takeConstructionSnapshot();
    }
    throw;
  }
}

}  // namespace sun::semantic_analysis
