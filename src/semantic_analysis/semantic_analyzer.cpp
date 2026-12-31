/** @file Coordinates semantic analysis and publishes completed programs. */
#include "semantic_analysis/semantic_analyzer.h"

#include <memory>
#include <string>
#include <vector>

#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/expr_ast.h"
#include "ast/function_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/variable_creation_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "moon_bundling/metadata_extractor.h"
#include "semantic_analysis/constants/constant_evaluator.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/globals.h"
#include "semantic_analysis/library_analysis_output.h"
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
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "support/error.h"
#include "support/timing/timing_stage.h"
#include "types/type.h"

/** Coordinates semantic analysis and publishes completed programs. */
namespace sun::semantic_analysis {

std::unique_ptr<const program::SemanticUnit> SemanticAnalyzer::runPhase(
    SemanticAnalysisPhase phase, ast::BlockExprAST& block,
    const std::string& artifactHash) {
  const auto previous = state_.phase_;
  auto restore = llvm::make_scope_exit([&] { state_.phase_ = previous; });
  state_.phase_ = phase;
  switch (phase) {
    case SemanticAnalysisPhase::ImportMoonLibraries: {
      support::TimingStage timing(
          support::timing_stages::SemanticImportMoonLibraries);
      importMoonLibraries(block);
      break;
    }
    case SemanticAnalysisPhase::RegisterDeclarations: {
      support::TimingStage timing(
          support::timing_stages::SemanticRegisterDeclarations);
      registerDeclarations(block, artifactHash);
      break;
    }
    case SemanticAnalysisPhase::BindUsingStatements: {
      support::TimingStage timing(
          support::timing_stages::SemanticBindUsingStatements);
      bindUsingStatements(block);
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
    case SemanticAnalysisPhase::CheckLibraryAssertions: {
      support::TimingStage timing(
          support::timing_stages::SemanticCheckLibraryAssertions);
      checkLibraryAssertions(block);
      break;
    }
    case SemanticAnalysisPhase::PublishProgram: {
      support::TimingStage timing(
          support::timing_stages::SemanticPublishProgram);
      // Expanded interface defaults retain derived identities in exports.
      PersistentDeclarationId::assignOriginals(
          block, state_.prepareProgramInterface().declarationRegistry,
          artifactHash);
      return builder().finishProgramConstruction();
    }
    case SemanticAnalysisPhase::OutsideProgramAnalysis:
      support::logAndThrowError(
          "Internal error: OutsideProgramAnalysis is not an executable phase");
  }
  return nullptr;
}

void SemanticAnalyzer::importMoonLibraries(sun::ast::BlockExprAST& block) {
  /** Moon-library importing reuses analysis routines that invoke the builder;
   * defer semantic construction until imported contracts are resolved. */
  const auto enabled = builder().setConstructionEnabled(false);
  auto restore =
      llvm::make_scope_exit([&] { builder().setConstructionEnabled(enabled); });
  const auto moonLibraries = passes::collectMoonScopeASTs(block);

  auto& registry = state_.prepareProgramInterface().declarationRegistry;
  passes::ImportLibraryDeclarationsPass(registry).run(moonLibraries);
  passes::ImportDependencyValidationPass(state_).run(moonLibraries);
  passes::FieldInitializerPreparationPass().run(moonLibraries);
  passes::DeclarationIdentityPass(state_.prepareProgramInterface())
      .run(moonLibraries);
  for (const auto* moon : moonLibraries) {
    builder().addImportedRoot(registry.getDeclarationId(*moon));
  }
  passes::DeclarationNamingPass(state_.declarationNames())
      .run(moonLibraries, state_.getCurrentScopePath());
  passes::TypeRegistrationPass(state_).run(moonLibraries);
  passes::forEachImportedBody(
      moonLibraries, state_,
      [this](ast::BlockExprAST& body) { bindUsingStatements(body); });
  passes::forEachImportedBody(
      moonLibraries, state_,
      [this](ast::BlockExprAST& body) { mergePartialClasses(body); });
  declarationAnalyzer_.collectDeclarations(moonLibraries);
  passes::ImportCompletionPass(*this).run(moonLibraries);
}

void SemanticAnalyzer::registerDeclarations(sun::ast::BlockExprAST& block,
                                            const std::string& artifactHash) {
  auto& registry = state_.prepareProgramInterface().declarationRegistry;
  passes::FieldInitializerPreparationPass().run(block,
                                                /*skipImportedMoons=*/true);
  passes::DeclarationIdentityPass(state_.prepareProgramInterface())
      .run(block, /*skipImportedMoons=*/true);
  PersistentDeclarationId::assignOriginals(block, registry, artifactHash);
  passes::DeclarationNamingPass(state_.declarationNames())
      .run(block, state_.getCurrentScopePath(), state_.isAtModuleLevel(),
           /*skipImportedMoons=*/true);
  passes::GlobalRegistrationPass(registry, state_.declarationNames())
      .run(block);
  passes::TypeRegistrationPass(state_).run(block);
}

void SemanticAnalyzer::bindUsingStatements(sun::ast::BlockExprAST& block) {
  AnalysisState::CollectDeclarationsGuard collection(state_);
  declarationAnalyzer_.bindUsingStatements(block);
}

void SemanticAnalyzer::mergePartialClasses(sun::ast::BlockExprAST& block) {
  AnalysisState::CollectDeclarationsGuard collection(state_);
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
  state_.prepareProgramInterface().finishDeclarationPreparation();
  genericSpecializer_.analyzeQueuedSpecializations(*this);
  passes::BodyAnalysisPass(*this).run(block);
  genericSpecializer_.analyzeQueuedSpecializations(*this);
}

void SemanticAnalyzer::evaluateGlobalInitializers(
    sun::ast::BlockExprAST& block) {
  passes::GlobalInitializerEvaluationPass(state_).run(
      block, [this](const ast::VariableCreationAST& variable,
                    const constants::GlobalInitRecord& decision) {
        builder().constructGlobalInitialization(variable, decision);
      });
}

void SemanticAnalyzer::prepareGenerated(const ExprAST& expression,
                                        DeclarationId owner,
                                        const ExprAST* origin) {
  auto& registry = state_.prepareProgramInterface().declarationRegistry;
  passes::DeclarationIdentityPass(state_.prepareProgramInterface())
      .run(
          expression, owner,
          owner ? registry.getDeclarationRecord(owner).module : DeclarationId{},
          origin);
  if (const auto id = registry.getDeclarationId(expression)) {
    state_.prepareProgramInterface().registerDeclarationDefinitionScope(
        id, &state_.currentScope());
  }
}

void SemanticAnalyzer::prepareGenerated(ExprAST& expression,
                                        const std::vector<std::string>& scope,
                                        DeclarationId owner,
                                        const ExprAST* origin) {
  prepareGenerated(expression, owner, origin);
  passes::DeclarationNamingPass(state_.declarationNames())
      .run(expression, scope, false);
}

void SemanticAnalyzer::requireBodyAnalysisAllowed(
    const ast::ExprAST& expression) const {
  if (state_.isCollectingDeclarations()) {
    support::logAndThrowError(
        "Internal error: cannot analyze a body while collecting declarations",
        expression.getLocation());
  }
  if (state_.phase_ != SemanticAnalysisPhase::AnalyzeBodies &&
      state_.phase_ != SemanticAnalysisPhase::EvaluateConstants &&
      state_.phase_ != SemanticAnalysisPhase::OutsideProgramAnalysis) {
    support::logAndThrowError(
        "Internal error: cannot analyze a body in this semantic phase",
        expression.getLocation());
  }
}

const constants::GlobalInitRecord&
SemanticAnalyzer::evaluateDeclarationConstant(
    const ast::VariableCreationAST& global) {
  std::function<void(const ast::FunctionAST&)> prepareBody;
  if (state_.phase_ == SemanticAnalysisPhase::EvaluateConstants) {
    prepareBody = [this](const ast::FunctionAST& function) {
      analyzePrerequisiteBody(function);
    };
  }
  return constants::ConstantEvaluator(state_.prepareProgramInterface(),
                                      state_.expressionFacts(),
                                      std::move(prepareBody))
      .evaluateGlobalInitializer(global);
}

void SemanticAnalyzer::analyzePrerequisiteBody(
    const ast::FunctionAST& function) {
  if (state_.expressionFacts().get(function)) {
    return;
  }
  if (!state_.prerequisiteBodiesInProgress_.insert(&function).second) {
    support::logAndThrowError(
        "Compile-time declaration dependency cycle through function '" +
            function.getProto().getName() + "'",
        function.getLocation());
  }
  auto restore = llvm::make_scope_exit(
      [&] { state_.prerequisiteBodiesInProgress_.erase(&function); });
  support::TimingStage timing(
      support::timing_stages::SemanticAnalyzePrerequisiteBodies);
  const auto id = state_.declarationRegistry().getDeclarationId(function);
  AnalysisState::DeclarationScopeGuard definitionScope(state_, id);
  const auto currentClass = state_.getCurrentClass();
  state_.setCurrentClass(nullptr);
  auto restoreClass =
      llvm::make_scope_exit([&] { state_.setCurrentClass(currentClass); });
  declarationAnalyzer_.resolvePendingDeclaration(id);
  analyzeExpr(const_cast<ast::FunctionAST&>(function));
  state_.prerequisiteBodies_.insert(&function);
}

void SemanticAnalyzer::analyzeTemplateBody(ast::FunctionAST& function) {
  // Moon-library importing needs signatures, not another check of retained
  // bodies. Specialization clones and checks those bodies with concrete type
  // arguments.
  if (state_.phase_ == SemanticAnalysisPhase::ImportMoonLibraries &&
      state_.isInMoonScope()) {
    return;
  }
  const auto enabled = builder().setConstructionEnabled(false);
  /** Restore output even when template checking reports a diagnostic. */
  auto restore =
      llvm::make_scope_exit([&] { builder().setConstructionEnabled(enabled); });
  bodyAnalyzer_.analyzeFunction(function);
}

void SemanticAnalyzer::analyzeExpr(sun::ast::ExprAST& expr,
                                   sun::types::TypePtr expectedType) {
  AnalysisState::SourceFileGuard sourceFile(state_, expr.getSourceFileId());
  AnalysisState::LocationGuard location(state_, expr.getLocation());
  passes::assignLocalDeclarationName(state_.declarationNames(), expr,
                                     state_.getCurrentScopePath());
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
  builder().setConstructionEnabled(true);
  /** Release partial output after success or a diagnostic; do not retry
   * analysis. */
  auto reset = llvm::make_scope_exit([&] {
    genericSpecializer_.discardQueuedSpecializations();
    builder_ = std::make_unique<program::SemanticUnitBuilder>(state_);
  });
  if (partial) {
    partial->reset();
  }
  try {
    runPhase(SemanticAnalysisPhase::ImportMoonLibraries, block, artifactHash);
    runPhase(SemanticAnalysisPhase::RegisterDeclarations, block, artifactHash);
    runPhase(SemanticAnalysisPhase::BindUsingStatements, block, artifactHash);
    runPhase(SemanticAnalysisPhase::MergePartialClasses, block, artifactHash);
    runPhase(SemanticAnalysisPhase::CollectDeclarations, block, artifactHash);
    runPhase(SemanticAnalysisPhase::EvaluateConstants, block, artifactHash);
    runPhase(SemanticAnalysisPhase::AnalyzeBodies, block, artifactHash);
    runPhase(SemanticAnalysisPhase::EvaluateGlobalInitializers, block,
             artifactHash);
    runPhase(SemanticAnalysisPhase::CheckLibraryAssertions, block,
             artifactHash);
    return runPhase(SemanticAnalysisPhase::PublishProgram, block, artifactHash);
  } catch (...) {
    genericSpecializer_.discardQueuedSpecializations();
    if (partial) {
      *partial = builder().takeConstructionSnapshot();
    }
    throw;
  }
}

LibraryAnalysisOutput SemanticAnalyzer::analyzeLibrary(
    ast::BlockExprAST& block, const std::string& artifactHash) {
  LibraryAnalysisOutput output;
  output.program = analyzeProgram(block, artifactHash);
  output.syntaxMetadata = moon_bundling::prepareLibraryMetadata(
      block, state_, *output.program, artifactHash);
  return output;
}

void SemanticAnalyzer::checkLibraryAssertions(const ast::BlockExprAST& block,
                                              bool inImportedLibrary) {
  for (const auto& expression : block.getBody()) {
    if (const auto* moon =
            dynamic_cast<const ast::MoonScopeAST*>(expression.get())) {
      auto* scope = state_.lookupModuleScope(
          state_.declarationRegistry().getDeclarationId(*moon));
      AnalysisState::ScopeSwitchGuard restore(state_, scope);
      checkLibraryAssertions(moon->getBody(),
                             inImportedLibrary || !moon->isOwnBundle());
    } else if (const auto* module =
                   dynamic_cast<const ast::ModuleAST*>(expression.get())) {
      auto* scope = state_.lookupModuleScope(
          state_.declarationRegistry().getDeclarationId(*module));
      AnalysisState::ScopeSwitchGuard restore(state_, scope);
      checkLibraryAssertions(module->getBody(), inImportedLibrary);
    } else if (inImportedLibrary &&
               (expression->getType() == ast::ASTNodeType::CALL ||
                expression->getType() == ast::ASTNodeType::GENERIC_CALL)) {
      analyzeExpr(*expression);
    }
  }
}

}  // namespace sun::semantic_analysis
