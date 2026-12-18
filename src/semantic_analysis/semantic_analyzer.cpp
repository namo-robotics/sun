/** @file Coordinate whole-program and on-demand semantic analysis. */
#include "semantic_analysis/semantic_analyzer.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>

#include "ast.h"
#include "ast/ast_children.h"
#include "ast/binary_expr_ast.h"
#include "ast/call_expr_ast.h"
#include "ast/compound_assignment_ast.h"
#include "ast/function_ast.h"
#include "ast/generic_call_ast.h"
#include "ast/number_expr_ast.h"
#include "ast/return_expr_ast.h"
#include "ast/unary_expr_ast.h"
#include "ast/variable_assignment_ast.h"
#include "ast/variable_creation_ast.h"
#include "ast/variable_reference_ast.h"
#include "intrinsics/intrinsic.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/passes/body_analysis_pass.h"
#include "semantic_analysis/passes/declaration_identity_pass.h"
#include "semantic_analysis/passes/declaration_naming_pass.h"
#include "semantic_analysis/passes/field_initializer_preparation_pass.h"
#include "semantic_analysis/passes/global_initializer_evaluation_pass.h"
#include "semantic_analysis/passes/global_registration_pass.h"
#include "semantic_analysis/passes/import_completion_pass.h"
#include "semantic_analysis/passes/import_dependency_validation_pass.h"
#include "semantic_analysis/passes/import_library_declarations_pass.h"
#include "semantic_analysis/passes/import_traversal.h"
#include "semantic_analysis/passes/type_registration_pass.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/symbol_names.h"
#include "semantic_analysis/type_analysis/type_traits.h"
#include "support/error.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

void SemanticAnalyzer::analyzePreparedProgram(
    ast::BlockExprAST& block, const std::string& artifactHash) try {
  prepareDeclarations(block, artifactHash);
  resolveTypesAndSignatures(block);
  prepareConstructionInputs(block);
  builder().beginDeclarationsConstruction(block);
  analyzeBodies(block);
  evaluateGlobalInitializers(block);
} catch (...) {
  generics_.discardPendingBodies();
  throw;
}

void SemanticAnalyzer::prepareImports(sun::ast::BlockExprAST& block) {
  /** Import preparation reuses analysis routines that invoke the builder;
   * defer semantic construction until imported contracts are resolved. */
  const auto enabled = builder().setConstructionEnabled(false);
  auto restore =
      llvm::make_scope_exit([&] { builder().setConstructionEnabled(enabled); });
  const auto imports = passes::collectMoonScopeASTs(block);

  auto& registry = ctx_.state().declarationRegistry;
  passes::ImportLibraryDeclarationsPass(registry).run(imports);
  passes::ImportDependencyValidationPass(ctx_).run(imports);
  passes::FieldInitializerPreparationPass().run(imports);
  passes::DeclarationIdentityPass(registry, ctx_.state().prototypes)
      .run(imports);
  for (const auto* moon : imports) {
    builder().addImportedRoot(registry.getDeclarationId(*moon));
  }
  passes::DeclarationNamingPass(ctx_.expressionFacts())
      .run(imports, ctx_.getCurrentScopePath());
  passes::TypeRegistrationPass(ctx_).run(imports);
  collector_.run(imports);
  passes::ImportCompletionPass(*this).run(imports);
}

void SemanticAnalyzer::prepareDeclarations(sun::ast::BlockExprAST& block,
                                           const std::string& artifactHash) {
  auto& registry = ctx_.state().declarationRegistry;
  passes::FieldInitializerPreparationPass().run(block,
                                                /*skipImportedMoons=*/true);
  passes::DeclarationIdentityPass(registry, ctx_.state().prototypes)
      .run(block, /*skipImportedMoons=*/true);
  PersistentDeclarationId::assignOriginals(block, registry, artifactHash);
  passes::DeclarationNamingPass(ctx_.expressionFacts())
      .run(block, ctx_.getCurrentScopePath(), ctx_.isAtModuleLevel(),
           /*skipImportedMoons=*/true);
  passes::GlobalRegistrationPass(registry, ctx_.expressionFacts()).run(block);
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
  passes::GlobalInitializerEvaluationPass(ctx_.state().declarationRegistry,
                                          ctx_.expressionFacts(),
                                          ctx_.state().prototypes)
      .run(block, [this](const ast::VariableCreationAST& variable,
                         const constants::GlobalInitRecord& decision) {
        builder().constructGlobalInitialization(variable, decision);
      });
}

void SemanticAnalyzer::prepareGenerated(const ExprAST& expression,
                                        DeclarationId owner,
                                        const ExprAST* origin) {
  auto& registry = ctx_.state().declarationRegistry;
  passes::DeclarationIdentityPass(registry, ctx_.state().prototypes)
      .run(
          expression, owner,
          owner ? registry.getDeclarationRecord(owner).module : DeclarationId{},
          origin);
}

void SemanticAnalyzer::prepareGenerated(ExprAST& expression,
                                        const std::vector<std::string>& scope,
                                        DeclarationId owner,
                                        const ExprAST* origin) {
  prepareGenerated(expression, owner, origin);
  passes::DeclarationNamingPass(ctx_.expressionFacts())
      .run(expression, scope, false);
}

void SemanticAnalyzer::analyzeTemplateBody(ast::FunctionAST& function) {
  const auto enabled = builder().setConstructionEnabled(false);
  /** Restore output even when template checking reports a diagnostic. */
  auto restore =
      llvm::make_scope_exit([&] { builder().setConstructionEnabled(enabled); });
  bodies_.analyzeFunction(function);
}

}  // namespace sun::semantic_analysis
