/** @file Coordinate whole-program and on-demand semantic analysis. */
#include "semantic_analysis/semantic_analyzer.h"

#include <memory>
#include <string>
#include <vector>

#include "ast/block_expr_ast.h"
#include "ast/function_ast.h"
#include "ast/variable_creation_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_id.h"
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
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "support/error.h"
#include "support/timing/timing_stage.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

std::unique_ptr<const program::SemanticUnit> SemanticAnalyzer::runPhase(
    SemanticAnalysisPhase phase, ast::BlockExprAST& block,
    const std::string& artifactHash) {
  const auto previous = phase_;
  auto restore = llvm::make_scope_exit([&] { phase_ = previous; });
  phase_ = phase;
  switch (phase) {
    case SemanticAnalysisPhase::PrepareImports: {
      support::TimingStage timing(support::timing_stages::SemanticImports);
      prepareImports(block);
      break;
    }
    case SemanticAnalysisPhase::RegisterDeclarations: {
      support::TimingStage timing(support::timing_stages::SemanticDeclarations);
      prepareDeclarations(block, artifactHash);
      break;
    }
    case SemanticAnalysisPhase::ResolveTypesAndSignatures: {
      support::TimingStage timing(support::timing_stages::SemanticSignatures);
      resolveTypesAndSignatures(block);
      break;
    }
    case SemanticAnalysisPhase::PrepareConstructionInputs: {
      support::TimingStage timing(
          support::timing_stages::SemanticConstructionInputs);
      prepareConstructionInputs(block);
      break;
    }
    case SemanticAnalysisPhase::ConstructDeclarations: {
      support::TimingStage timing(
          support::timing_stages::SemanticDeclarationConstruction);
      builder().beginDeclarationsConstruction(block);
      break;
    }
    case SemanticAnalysisPhase::AnalyzeBodies: {
      support::TimingStage timing(support::timing_stages::SemanticBodies);
      analyzeBodies(block);
      break;
    }
    case SemanticAnalysisPhase::EvaluateGlobalInitializers: {
      support::TimingStage timing(support::timing_stages::SemanticInitializers);
      evaluateGlobalInitializers(block);
      break;
    }
    case SemanticAnalysisPhase::PublishProgram: {
      support::TimingStage timing(support::timing_stages::SemanticPublication);
      // Expanded interface defaults retain derived identities in exports.
      PersistentDeclarationId::assignOriginals(
          block, ctx_.state().declarationRegistry, artifactHash);
      return builder().finishProgramConstruction();
    }
    case SemanticAnalysisPhase::OutsideProgramAnalysis:
      support::logAndThrowError(
          "Internal error: OutsideProgramAnalysis is not an executable phase");
  }
  return nullptr;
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
  declarations_.collectDeclarations(imports);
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
  declarations_.collectDeclarations(block);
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

void SemanticAnalyzer::requireBodyAnalysisAllowed(
    const ast::ExprAST& expression) const {
  if (ctx_.isCollectingDeclarations()) {
    support::logAndThrowError(
        "Internal error: cannot analyze a body while collecting declarations",
        expression.getLocation());
  }
  if (phase_ != SemanticAnalysisPhase::AnalyzeBodies &&
      phase_ != SemanticAnalysisPhase::OutsideProgramAnalysis) {
    support::logAndThrowError(
        "Internal error: cannot analyze a body in this semantic phase",
        expression.getLocation());
  }
}

void SemanticAnalyzer::analyzeTemplateBody(ast::FunctionAST& function) {
  // Import preparation needs signatures, not another check of retained bodies.
  // Specialization clones and checks those bodies with concrete type arguments.
  if (phase_ == SemanticAnalysisPhase::PrepareImports && ctx_.isInMoonScope()) {
    return;
  }
  const auto enabled = builder().setConstructionEnabled(false);
  /** Restore output even when template checking reports a diagnostic. */
  auto restore =
      llvm::make_scope_exit([&] { builder().setConstructionEnabled(enabled); });
  bodies_.analyzeFunction(function);
}

}  // namespace sun::semantic_analysis
