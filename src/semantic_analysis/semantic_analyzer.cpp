/** @file Coordinate whole-program and on-demand semantic analysis. */
#include "semantic_analysis/semantic_analyzer.h"

#include "semantic_analysis/passes/body_analysis_pass.h"
#include "semantic_analysis/passes/declaration_identity_pass.h"
#include "semantic_analysis/passes/declaration_naming_pass.h"
#include "semantic_analysis/passes/field_initializer_preparation_pass.h"
#include "semantic_analysis/passes/global_initializer_evaluation_pass.h"
#include "semantic_analysis/passes/global_registration_pass.h"
#include "semantic_analysis/passes/import_completion_pass.h"
#include "semantic_analysis/passes/import_dependency_validation_pass.h"
#include "semantic_analysis/passes/import_library_declarations_pass.h"
#include "semantic_analysis/passes/type_registration_pass.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

void SemanticAnalyzer::analyzeProgram(
    sun::ast::BlockExprAST& block,
    const std::function<void()>& declarationsReady) try {
  prepareImports(block);
  prepareDeclarations(block, declarationsReady);
  resolveTypesAndSignatures(block);
  analyzeBodies(block);
  evaluateGlobalInitializers(block);
} catch (...) {
  generics_.discardPendingBodies();
  throw;
}

void SemanticAnalyzer::prepareImports(sun::ast::BlockExprAST& block) {
  std::vector<sun::ast::MoonScopeAST*> imports;
  for (const auto& expr : block.getBody()) {
    if (sun::ast::isImportedMoon(*expr)) {
      imports.push_back(static_cast<sun::ast::MoonScopeAST*>(expr.get()));
    }
  }

  auto& table = ctx_.results().declarations;
  passes::ImportLibraryDeclarationsPass(table).run(imports);
  passes::ImportDependencyValidationPass(ctx_).run(imports);
  passes::FieldInitializerPreparationPass().run(imports);
  passes::DeclarationIdentityPass(table).run(imports);
  passes::DeclarationNamingPass().run(imports, ctx_.getCurrentScopePath());
  passes::TypeRegistrationPass(ctx_).run(imports);
  collector_.run(imports);
  passes::ImportCompletionPass(*this).run(imports);
  generics_.analyzePendingBodies();
}

void SemanticAnalyzer::prepareDeclarations(
    sun::ast::BlockExprAST& block,
    const std::function<void()>& declarationsReady) {
  auto& table = ctx_.results().declarations;
  passes::FieldInitializerPreparationPass().run(block,
                                                /*skipImportedMoons=*/true);
  passes::DeclarationIdentityPass(table).run(block, /*skipImportedMoons=*/true,
                                             declarationsReady);
  passes::DeclarationNamingPass().run(block, ctx_.getCurrentScopePath(),
                                      ctx_.isAtModuleLevel(),
                                      /*skipImportedMoons=*/true);
  passes::GlobalRegistrationPass(table).run(block);
}

void SemanticAnalyzer::resolveTypesAndSignatures(
    sun::ast::BlockExprAST& block) {
  passes::TypeRegistrationPass(ctx_).run(block);
  collector_.run(block);
}

void SemanticAnalyzer::analyzeBodies(sun::ast::BlockExprAST& block) {
  generics_.analyzePendingBodies();
  passes::BodyAnalysisPass(*this).run(block);
  generics_.analyzePendingBodies();
}

void SemanticAnalyzer::evaluateGlobalInitializers(
    sun::ast::BlockExprAST& block) {
  passes::GlobalInitializerEvaluationPass(ctx_.results().declarations)
      .run(block);
}

void SemanticAnalyzer::prepareGenerated(const ExprAST& expression,
                                        DeclarationId owner,
                                        const ExprAST* origin) {
  auto& table = ctx_.results().declarations;
  passes::DeclarationIdentityPass(table).run(
      expression, owner, owner ? table.get(owner).module : DeclarationId{},
      origin);
}

void SemanticAnalyzer::prepareGenerated(ExprAST& expression,
                                        const std::vector<std::string>& scope,
                                        DeclarationId owner,
                                        const ExprAST* origin) {
  prepareGenerated(expression, owner, origin);
  passes::DeclarationNamingPass().run(expression, scope, false);
}

}  // namespace sun::semantic_analysis
