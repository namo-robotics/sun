/** @file Coordinates semantic traversal and publishes the completed program. */

#include <memory>
#include <string>

#include "ast/block_expr_ast.h"
#include "ast/expr_ast.h"
#include "ast/variable_creation_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/globals.h"
#include "semantic_analysis/passes/declaration_naming_pass.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/error.h"
#include "types/type.h"

/** Resolves declarations and constructs owned semantic operations. */
namespace sun::semantic_analysis {

void SemanticAnalyzer::analyzeExpr(sun::ast::ExprAST& expr,
                                   sun::types::TypePtr expectedType) {
  SemanticContext::SourceFileGuard sourceFile(ctx_, expr.getSourceFileId());
  SemanticContext::LocationGuard location(ctx_, expr.getLocation());
  passes::assignLocalDeclarationName(ctx_.expressionFacts(), expr,
                                     ctx_.getCurrentScopePath());
  if (!declarationAnalyzer_.tryAnalyzeDeclaration(expr) &&
      !bodyAnalyzer_.tryAnalyzeStatement(expr, expectedType)) {
    expressionAnalyzer_.analyzeExpression(expr, expectedType);
  }
}

std::unique_ptr<const program::SemanticUnit> SemanticAnalyzer::analyzeProgram(
    ast::BlockExprAST& block, const std::string& artifactHash,
    std::unique_ptr<const program::SemanticSnapshot>* partial) {
  if (builder().constructionEnabled()) {
    support::logAndThrowError("Cannot nest semantic unit construction");
  }
  builder_ = std::make_unique<program::SemanticUnitBuilder>(ctx_);
  builder().setConstructionEnabled(true);
  /** Release partial output after success or a diagnostic; do not retry
   * analysis. */
  auto reset = llvm::make_scope_exit([&] {
    genericSpecializer_.discardPendingBodies();
    builder_ = std::make_unique<program::SemanticUnitBuilder>(ctx_);
  });
  if (partial) {
    partial->reset();
  }
  try {
    runPhase(SemanticAnalysisPhase::PrepareImports, block, artifactHash);
    runPhase(SemanticAnalysisPhase::RegisterDeclarations, block, artifactHash);
    runPhase(SemanticAnalysisPhase::BindImports, block, artifactHash);
    runPhase(SemanticAnalysisPhase::MergePartialClasses, block, artifactHash);
    runPhase(SemanticAnalysisPhase::CollectDeclarations, block, artifactHash);
    runPhase(SemanticAnalysisPhase::EvaluateConstants, block, artifactHash);
    runPhase(SemanticAnalysisPhase::AnalyzeBodies, block, artifactHash);
    runPhase(SemanticAnalysisPhase::EvaluateGlobalInitializers, block,
             artifactHash);
    runPhase(SemanticAnalysisPhase::CheckImportedAssertions, block,
             artifactHash);
    return runPhase(SemanticAnalysisPhase::PublishProgram, block, artifactHash);
  } catch (...) {
    genericSpecializer_.discardPendingBodies();
    if (partial) {
      *partial = builder().takeConstructionSnapshot();
    }
    throw;
  }
}

}  // namespace sun::semantic_analysis
