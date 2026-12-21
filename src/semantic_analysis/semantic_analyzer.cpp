/** @file Coordinate whole-program and on-demand semantic analysis. */
#include "semantic_analysis/semantic_analyzer.h"

#include <memory>
#include <string>
#include <vector>

#include "ast/block_expr_ast.h"
#include "ast/function_ast.h"
#include "ast/variable_creation_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/constants/constant_evaluator.h"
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
      support::TimingStage timing(
          support::timing_stages::SemanticPrepareImports);
      prepareImports(block);
      break;
    }
    case SemanticAnalysisPhase::RegisterDeclarations: {
      support::TimingStage timing(
          support::timing_stages::SemanticRegisterDeclarations);
      registerDeclarations(block, artifactHash);
      break;
    }
    case SemanticAnalysisPhase::BindImports: {
      support::TimingStage timing(support::timing_stages::SemanticBindImports);
      bindImports(block);
      break;
    }
    case SemanticAnalysisPhase::MergePartialClasses: {
      support::TimingStage timing(
          support::timing_stages::SemanticMergePartialClasses);
      mergePartialClasses(block);
      break;
    }
    case SemanticAnalysisPhase::CollectDeclarations: {
      support::TimingStage timing(
          support::timing_stages::SemanticCollectDeclarations);
      collectDeclarations(block);
      break;
    }
    case SemanticAnalysisPhase::EvaluateConstants: {
      support::TimingStage timing(
          support::timing_stages::SemanticEvaluateConstants);
      evaluateConstants();
      break;
    }
    case SemanticAnalysisPhase::AnalyzeBodies: {
      support::TimingStage timing(
          support::timing_stages::SemanticAnalyzeBodies);
      analyzeBodies(block);
      break;
    }
    case SemanticAnalysisPhase::EvaluateGlobalInitializers: {
      support::TimingStage timing(
          support::timing_stages::SemanticEvaluateGlobalInitializers);
      evaluateGlobalInitializers(block);
      break;
    }
    case SemanticAnalysisPhase::CheckImportedAssertions: {
      support::TimingStage timing(
          support::timing_stages::SemanticCheckImportedAssertions);
      checkImportedAssertions(block);
      break;
    }
    case SemanticAnalysisPhase::PublishProgram: {
      support::TimingStage timing(
          support::timing_stages::SemanticPublishProgram);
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
  passes::forEachImportedBody(
      imports, ctx_, [this](ast::BlockExprAST& body) { bindImports(body); });
  passes::forEachImportedBody(imports, ctx_, [this](ast::BlockExprAST& body) {
    mergePartialClasses(body);
  });
  declarationAnalyzer_.collectDeclarations(imports);
  passes::ImportCompletionPass(*this).run(imports);
}

void SemanticAnalyzer::registerDeclarations(sun::ast::BlockExprAST& block,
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
  passes::TypeRegistrationPass(ctx_).run(block);
}

void SemanticAnalyzer::bindImports(sun::ast::BlockExprAST& block) {
  SemanticContext::CollectDeclarationsGuard collection(ctx_);
  declarationAnalyzer_.bindImports(block);
}

void SemanticAnalyzer::mergePartialClasses(sun::ast::BlockExprAST& block) {
  SemanticContext::CollectDeclarationsGuard collection(ctx_);
  declarationAnalyzer_.mergePartialClasses(block);
}

void SemanticAnalyzer::collectDeclarations(sun::ast::BlockExprAST& block) {
  declarationAnalyzer_.collectDeclarations(block);
}

void SemanticAnalyzer::evaluateConstants() {
  declarationAnalyzer_.resolvePendingDeclarations();
  if (declarationAnalyzer_.pendingDeclarationCount() != 0) {
    support::logAndThrowError(
        "Constant evaluation left unresolved declarations");
  }
}

void SemanticAnalyzer::analyzeBodies(sun::ast::BlockExprAST& block) {
  genericSpecializer_.analyzePendingBodies();
  passes::BodyAnalysisPass(*this).run(block);
  genericSpecializer_.analyzePendingBodies();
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
  if (const auto* function = dynamic_cast<const ast::FunctionAST*>(&expression)) {
    ctx_.state().prototypes.get(function->getProto()).definitionScope =
        ctx_.scope();
  }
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
      phase_ != SemanticAnalysisPhase::EvaluateConstants &&
      phase_ != SemanticAnalysisPhase::OutsideProgramAnalysis) {
    support::logAndThrowError(
        "Internal error: cannot analyze a body in this semantic phase",
        expression.getLocation());
  }
}

const constants::GlobalInitRecord&
SemanticAnalyzer::evaluateDeclarationConstant(
    const ast::VariableCreationAST& global) {
  std::function<void(const ast::FunctionAST&)> prepareBody;
  if (phase_ == SemanticAnalysisPhase::EvaluateConstants) {
    prepareBody = [this](const ast::FunctionAST& function) {
      analyzePrerequisiteBody(function);
    };
  }
  return constants::ConstantEvaluator(
             ctx_.declarationRegistry(), ctx_.expressionFacts(),
             ctx_.state().prototypes, std::move(prepareBody))
      .evaluateGlobalInitializer(global);
}

void SemanticAnalyzer::analyzePrerequisiteBody(
    const ast::FunctionAST& function) {
  if (ctx_.expressionFacts().get(function)) {
    return;
  }
  if (!prerequisiteBodiesInProgress_.insert(&function).second) {
    support::logAndThrowError(
        "Compile-time declaration dependency cycle through function '" +
            function.getProto().getName() + "'",
        function.getLocation());
  }
  auto restore = llvm::make_scope_exit(
      [&] { prerequisiteBodiesInProgress_.erase(&function); });
  support::TimingStage timing(
      support::timing_stages::SemanticAnalyzePrerequisiteBodies);
  const auto id = ctx_.declarationRegistry().getDeclarationId(function);
  const auto module =
      ctx_.declarationRegistry().getDeclarationRecord(id).module;
  auto* scope = module ? ctx_.lookupModuleScope(module) : &ctx_.rootScope();
  SemanticContext::ScopeSwitchGuard definitionScope(ctx_, scope);
  SemanticContext::SourceFileGuard file(ctx_, function.getSourceFileId());
  SemanticContext::LifetimeScopeGuard lifetimes(ctx_, false, true);
  const auto currentClass = ctx_.getCurrentClass();
  ctx_.setCurrentClass(nullptr);
  auto restoreClass =
      llvm::make_scope_exit([&] { ctx_.setCurrentClass(currentClass); });
  declarationAnalyzer_.resolvePendingDeclaration(function);
  analyzeExpr(const_cast<ast::FunctionAST&>(function));
  prerequisiteBodies_.insert(&function);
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
  bodyAnalyzer_.analyzeFunction(function);
}

}  // namespace sun::semantic_analysis
