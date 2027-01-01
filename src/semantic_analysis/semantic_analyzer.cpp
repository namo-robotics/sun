/** @file Coordinates semantic analysis and returns retained checking decisions.
 */
#include "semantic_analysis/semantic_analyzer.h"

#include <memory>
#include <set>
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
#include "semantic_analysis/constants/constant_evaluator.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/globals.h"
#include "semantic_analysis/passes/body_analysis_pass.h"
#include "semantic_analysis/passes/declaration_identity_pass.h"
#include "semantic_analysis/passes/declaration_naming_pass.h"
#include "semantic_analysis/passes/field_initializer_preparation_pass.h"
#include "semantic_analysis/passes/global_initialization_planning_pass.h"
#include "semantic_analysis/passes/global_registration_pass.h"
#include "semantic_analysis/passes/import_completion_pass.h"
#include "semantic_analysis/passes/import_dependency_validation_pass.h"
#include "semantic_analysis/passes/import_library_declarations_pass.h"
#include "semantic_analysis/passes/import_traversal.h"
#include "semantic_analysis/passes/type_registration_pass.h"
#include "semantic_analysis/persistent_id.h"
#include "support/error.h"
#include "support/timing/timing_stage.h"
#include "types/type.h"

/** Coordinates semantic analysis and returns retained checking decisions. */
namespace sun::semantic_analysis {

std::unique_ptr<const ProgramAnalysisResult> SemanticAnalyzer::runPhase(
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
      evaluateConstants(block);
      break;
    }
    case SemanticAnalysisPhase::AnalyzeBodies: {
      support::TimingStage timing(
          support::timing_stages::SemanticAnalyzeBodies);
      genericSpecializer_.analyzeQueuedSpecializations(*this);
      break;
    }
    case SemanticAnalysisPhase::CheckLibraryAssertions: {
      support::TimingStage timing(
          support::timing_stages::SemanticCheckLibraryAssertions);
      checkLibraryAssertions(block);
      break;
    }
    case SemanticAnalysisPhase::FinishAnalysis: {
      support::TimingStage timing(
          support::timing_stages::SemanticFinishAnalysis);
      // Expanded interface defaults retain derived identities in exports.
      PersistentDeclarationId::assignOriginals(
          block, state_.declarationRegistry(), artifactHash);
      analysisResult_->facts = state_.expressionFacts();
      analysisResult_->recordNominalBorrowCompatibility();
      analysisResult_->complete = true;
      return std::move(analysisResult_);
    }
    case SemanticAnalysisPhase::OutsideProgramAnalysis:
      support::logAndThrowError(
          "Internal error: OutsideProgramAnalysis is not an executable phase");
  }
  return nullptr;
}

void SemanticAnalyzer::importMoonLibraries(sun::ast::BlockExprAST& block) {
  /** Moon-library importing resolves contracts without selecting unused bodies
   * for later semantic output. */
  const auto enabled = analysisResult().setRecordingEnabled(false);
  auto restore = llvm::make_scope_exit(
      [&] { analysisResult().setRecordingEnabled(enabled); });
  const auto moonLibraries = passes::collectMoonScopeASTs(block);

  auto& registry = state_.declarationRegistry();
  passes::ImportLibraryDeclarationsPass(registry).run(moonLibraries);
  passes::ImportDependencyValidationPass(state_).run(moonLibraries);
  passes::FieldInitializerPreparationPass().run(moonLibraries);
  passes::DeclarationIdentityPass(state_.prepareAnalysisSession())
      .run(moonLibraries);
  for (const auto* moon : moonLibraries) {
    analysisResult().addImportedRoot(registry.getDeclarationId(*moon));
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
  auto& registry = state_.declarationRegistry();
  passes::FieldInitializerPreparationPass().run(block,
                                                /*skipImportedMoons=*/true);
  passes::DeclarationIdentityPass(state_.prepareAnalysisSession())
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
  AnalysisContext::CollectDeclarationsGuard collection(state_);
  declarationAnalyzer_.bindUsingStatements(block);
}

void SemanticAnalyzer::mergePartialClasses(sun::ast::BlockExprAST& block) {
  AnalysisContext::CollectDeclarationsGuard collection(state_);
  declarationAnalyzer_.mergePartialClasses(block);
}

void SemanticAnalyzer::collectDeclarations(sun::ast::BlockExprAST& block) {
  declarationAnalyzer_.collectDeclarations(block);
}

void SemanticAnalyzer::evaluateConstants(ast::BlockExprAST& block) {
  declarationAnalyzer_.resolvePendingDeclarations();
  if (declarationAnalyzer_.pendingDeclarationCount() != 0) {
    support::logAndThrowError(
        "Constant evaluation left unresolved declarations");
  }
  /** Check and evaluate each initializer in its definition environment. */
  forEachGlobalDeclaration(block, [&](const ast::VariableCreationAST& global) {
    if (!global.isPrecompiled()) {
      const auto id = state_.declarationRegistry().getDeclarationId(global);
      AnalysisContext::DeclarationScopeGuard definitionScope(state_, id);
      declarationAnalyzer_.analyzeVariableCreation(
          const_cast<ast::VariableCreationAST&>(global));
    }
    evaluateDeclarationConstant(global);
  });
  const passes::GlobalInitializationPlanningPass planning(
      state_.analysisSession(), state_.expressionFacts());
  analysisResult().globals = planning.run(block);
}

void SemanticAnalyzer::prepareGenerated(const ExprAST& expression,
                                        DeclarationId owner,
                                        const ExprAST* origin) {
  auto& registry = state_.declarationRegistry();
  state_.registerGeneratedDeclarations(expression, owner, origin);
  if (const auto id = registry.getDeclarationId(expression)) {
    state_.registerDeclarationDefinitionScope(id, &state_.currentScope());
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
  return constants::ConstantEvaluator(state_, std::move(prepareBody))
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
  AnalysisContext::DeclarationScopeGuard definitionScope(state_, id);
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
  const auto enabled = analysisResult().setRecordingEnabled(false);
  /** Restore output even when template checking reports a diagnostic. */
  auto restore = llvm::make_scope_exit(
      [&] { analysisResult().setRecordingEnabled(enabled); });
  bodyAnalyzer_.analyzeFunction(function);
}

void SemanticAnalyzer::analyzeExpr(sun::ast::ExprAST& expr,
                                   sun::types::TypePtr expectedType) {
  AnalysisContext::SourceFileGuard sourceFile(state_, expr.getSourceFileId());
  AnalysisContext::LocationGuard location(state_, expr.getLocation());
  passes::assignLocalDeclarationName(state_.declarationNames(), expr,
                                     state_.getCurrentScopePath());
  if (!declarationAnalyzer_.tryAnalyzeDeclaration(expr) &&
      !bodyAnalyzer_.tryAnalyzeStatement(expr, expectedType)) {
    expressionAnalyzer_.analyzeExpression(expr, expectedType);
  }
}

void SemanticAnalyzer::retainSessionWork() {
  requirePreparedProgram(state_.analysisSession());
  auto& session = *state_.analysisSession_;
  analysisResult_->facts = std::move(state_.expressionFacts_);
  session.retainCheckedWork(std::move(analysisResult_), *preparedProgram_,
                            std::move(preparedArtifactHash_),
                            std::move(state_.prerequisiteBodies_),
                            std::move(analyzedSourceModules_));
  preparedProgram_ = nullptr;
}

void SemanticAnalyzer::resumeSessionWork() {
  auto& session = *state_.analysisSession_;
  analysisResult_ = session.takeCheckedWork();
  state_.expressionFacts_ = std::move(analysisResult_->facts);
  state_.prerequisiteBodies_ = session.prerequisiteBodies();
  analyzedSourceModules_ = session.analyzedSourceModules();
  preparedProgram_ = &session.preparedSource();
  preparedArtifactHash_ = session.artifactHash();
}

SemanticAnalyzer::~SemanticAnalyzer() {
  genericSpecializer_.releaseBodyClaims(state_);
  if (preparedProgram_) {
    genericSpecializer_.discardQueuedSpecializations();
  }
}

void SemanticAnalyzer::resetAnalysisResult() {
  preparedProgram_ = nullptr;
  preparedArtifactHash_.clear();
  analyzedSourceModules_.clear();
  genericSpecializer_.discardQueuedSpecializations();
  analysisResult_ =
      std::make_unique<ProgramAnalysisResult>(state_.analysisSession_);
}

AnalysisOutcome<std::shared_ptr<const AnalysisSession>>
SemanticAnalyzer::prepareAnalysisSession(ast::BlockExprAST& block,
                                         const std::string& artifactHash,
                                         bool groupModuleInitializers) {
  if (analysisResult().isRecordingEnabled()) {
    support::logAndThrowError("Cannot nest semantic unit construction");
  }
  state_.prepareAnalysisSession().groupModuleInitializers =
      groupModuleInitializers;
  analysisResult().setRecordingEnabled(true);
  analysisResult().source = &block;
  auto resetOnFailure = llvm::make_scope_exit([&] { resetAnalysisResult(); });
  try {
    runPhase(SemanticAnalysisPhase::ImportMoonLibraries, block, artifactHash);
    runPhase(SemanticAnalysisPhase::RegisterDeclarations, block, artifactHash);
    runPhase(SemanticAnalysisPhase::BindUsingStatements, block, artifactHash);
    runPhase(SemanticAnalysisPhase::MergePartialClasses, block, artifactHash);
    runPhase(SemanticAnalysisPhase::CollectDeclarations, block, artifactHash);
    runPhase(SemanticAnalysisPhase::EvaluateConstants, block, artifactHash);
    state_.prepareAnalysisSession().prepareSourceModules(block);
    state_.finishDeclarationPreparation();
    preparedArtifactHash_ = artifactHash;
    preparedProgram_ = &block;
    resetOnFailure.release();
    return {.result = state_.analysisSession_};
  } catch (const support::SunError& error) {
    analysisResult_->facts = state_.expressionFacts();
    return {.partial = std::move(analysisResult_), .error = error};
  }
}

void SemanticAnalyzer::requirePreparedProgram(
    const AnalysisSession& analysisSession) const {
  if (&analysisSession != &state_.analysisSession()) {
    support::logAndThrowError(
        "Prepared program interface belongs to another analysis session");
  }
  if (!preparedProgram_ || !analysisResult_->isRecordingEnabled() ||
      !analysisSession.isDeclarationPreparationFinished()) {
    support::logAndThrowError(
        "Program analysis requires an unconsumed prepared program interface");
  }
}

AnalysisOutcome<> SemanticAnalyzer::analyzeModule(
    const AnalysisSession& analysisSession, DeclarationId module) {
  requirePreparedProgram(analysisSession);
  analysisSession.getSourceModuleFragments(module);
  if (state_.phase_ != SemanticAnalysisPhase::OutsideProgramAnalysis) {
    support::logAndThrowError("Cannot nest source module analysis");
  }
  if (analyzedSourceModules_.contains(module)) {
    support::logAndThrowError("Source module has already been analyzed");
  }
  const auto previous = state_.phase_;
  auto restorePhase = llvm::make_scope_exit([&] { state_.phase_ = previous; });
  state_.phase_ = SemanticAnalysisPhase::AnalyzeBodies;
  support::TimingStage timing(support::timing_stages::SemanticAnalyzeBodies);
  auto resetOnFailure = llvm::make_scope_exit([&] { resetAnalysisResult(); });
  try {
    genericSpecializer_.analyzeQueuedSpecializations(*this, module);
    passes::BodyAnalysisPass(*this).run(analysisSession, module);
    genericSpecializer_.analyzeQueuedSpecializations(*this, module);
    genericSpecializer_.analyzeRequestedSpecializations(*this);
    analyzedSourceModules_.insert(module);
    resetOnFailure.release();
    return {};
  } catch (const support::SunError& error) {
    analysisResult_->facts = state_.expressionFacts();
    return {.partial = std::move(analysisResult_), .error = error};
  }
}

AnalysisOutcome<std::unique_ptr<const ProgramAnalysisResult>>
SemanticAnalyzer::finishProgram(const AnalysisSession& analysisSession) {
  requirePreparedProgram(analysisSession);
  for (const auto module : analysisSession.getSourceModuleIds()) {
    if (!analyzedSourceModules_.contains(module)) {
      support::logAndThrowError(
          "Cannot finish program before every source module is analyzed");
    }
  }
  auto reset = llvm::make_scope_exit([&] { resetAnalysisResult(); });
  auto& block = *preparedProgram_;
  const auto& artifactHash = preparedArtifactHash_;
  try {
    if (genericSpecializer_.hasQueuedSpecializations()) {
      runPhase(SemanticAnalysisPhase::AnalyzeBodies, block, artifactHash);
    }
    runPhase(SemanticAnalysisPhase::CheckLibraryAssertions, block,
             artifactHash);
    if (genericSpecializer_.hasQueuedSpecializations()) {
      runPhase(SemanticAnalysisPhase::AnalyzeBodies, block, artifactHash);
    }
    std::set<const ast::VariableCreationAST*> plannedGlobals;
    for (const auto& initialization : analysisResult().globals) {
      plannedGlobals.insert(initialization.first);
    }
    /** Completion verifies coverage without reevaluating or reordering globals. */
    forEachGlobalDeclaration(block, [&](const ast::VariableCreationAST& global) {
      if (!plannedGlobals.contains(&global)) {
        support::logAndThrowError(
            "Global initializer was not included in preparation: '" +
                global.getName() + "'",
            global.getLocation());
      }
    });
    return {.result = runPhase(SemanticAnalysisPhase::FinishAnalysis, block,
                               artifactHash)};
  } catch (const support::SunError& error) {
    analysisResult_->facts = state_.expressionFacts();
    return {.partial = std::move(analysisResult_), .error = error};
  }
}

AnalysisOutcome<std::unique_ptr<const ProgramAnalysisResult>>
SemanticAnalyzer::analyzeProgram(ast::BlockExprAST& block,
                                 const std::string& artifactHash) {
  auto preparation = prepareAnalysisSession(
      block, artifactHash, state_.analysisSession().groupModuleInitializers);
  if (!preparation.hasSucceeded()) {
    return {.partial = std::move(preparation.partial),
            .error = std::move(preparation.error)};
  }
  const auto prepared = std::move(preparation.result);
  for (const auto module : prepared->getSourceModuleIds()) {
    auto outcome = analyzeModule(*prepared, module);
    if (!outcome.hasSucceeded()) {
      return {.partial = std::move(outcome.partial),
              .error = std::move(outcome.error)};
    }
  }
  return finishProgram(*prepared);
}

void SemanticAnalyzer::checkLibraryAssertions(const ast::BlockExprAST& block,
                                              bool inImportedLibrary) {
  for (const auto& expression : block.getBody()) {
    if (const auto* moon =
            dynamic_cast<const ast::MoonScopeAST*>(expression.get())) {
      auto* scope = state_.lookupModuleScope(
          state_.declarationRegistry().getDeclarationId(*moon));
      AnalysisContext::ScopeSwitchGuard restore(state_, scope);
      checkLibraryAssertions(moon->getBody(),
                             inImportedLibrary || !moon->isOwnBundle());
    } else if (const auto* module =
                   dynamic_cast<const ast::ModuleAST*>(expression.get())) {
      auto* scope = state_.lookupModuleScope(
          state_.declarationRegistry().getDeclarationId(*module));
      AnalysisContext::ScopeSwitchGuard restore(state_, scope);
      checkLibraryAssertions(module->getBody(), inImportedLibrary);
    } else if (inImportedLibrary &&
               (expression->getType() == ast::ASTNodeType::CALL ||
                expression->getType() == ast::ASTNodeType::GENERIC_CALL)) {
      analyzeExpr(*expression);
    }
  }
}

}  // namespace sun::semantic_analysis
