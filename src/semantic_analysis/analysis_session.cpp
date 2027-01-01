/** @file Maintains session-owned construction inputs and completed constants.
 */
#include "semantic_analysis/analysis_session.h"

#include "ast/block_expr_ast.h"
#include "ast/function_ast.h"
#include "ast/lambda_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/error.h"

/** Maintains shared preparation state for semantic analysis. */
namespace sun::semantic_analysis {

const std::shared_ptr<const ProgramInterface>&
AnalysisSession::programInterface() const {
  if (!interface_) {
    logAndThrowError("Analysis session has no prepared program interface");
  }
  return interface_;
}

void AnalysisSession::publishInterface(
    std::shared_ptr<const ProgramInterface> interface) {
  if (!interface || interface_ || !isDeclarationPreparationFinished() ||
      interface->declarations().getSessionIdentity() !=
          declarationRegistry.getSessionIdentity()) {
    logAndThrowError(
        "Cannot publish an unrelated or repeated program interface");
  }
  interface_ = std::move(interface);
}

void AnalysisSession::retainCheckedWork(
    std::unique_ptr<ProgramAnalysisResult> checked, ast::BlockExprAST& source,
    std::string artifactHash, std::set<const ast::FunctionAST*> prerequisites,
    std::set<DeclarationId> modules) {
  if (!checked || checked->session.get() != this || retainedResults_) {
    logAndThrowError("Retained checking work must have exclusive ownership");
  }
  checked->session.reset();
  retainedResults_ = std::move(checked);
  retainedPrerequisiteBodies_ = std::move(prerequisites);
  analyzedSourceModules_ = std::move(modules);
  source_ = &source;
  artifactHash_ = std::move(artifactHash);
}

std::unique_ptr<ProgramAnalysisResult> AnalysisSession::takeCheckedWork() {
  if (!retainedResults_) {
    logAndThrowError("Analysis session has no available serial task state");
  }
  retainedResults_->session = shared_from_this();
  return std::move(retainedResults_);
}

std::unique_ptr<const ModuleAnalysisResult>
AnalysisSession::extractModuleResult(DeclarationId module) {
  auto checked = takeCheckedWork();
  auto restoreWork = llvm::make_scope_exit([&] {
    checked->session.reset();
    retainedResults_ = std::move(checked);
  });
  checked->recordNominalBorrowCompatibility();
  return checked->extractModuleResult(module);
}

ast::BlockExprAST& AnalysisSession::preparedSource() const {
  if (!source_) {
    logAndThrowError("Analysis session has no prepared source");
  }
  return *source_;
}

AnalysisOutcome<std::unique_ptr<const ProgramAnalysisResult>>
AnalysisSession::finalizeProgramAnalysis() {
  // Check coverage before claiming retained work so an omitted task can run.
  for (const auto module : programInterface()->getSourceModuleIds()) {
    if (!analyzedSourceModules_.contains(module)) {
      logAndThrowError(
          "Cannot finish program before every source module is analyzed");
    }
  }
  SemanticAnalyzer checker(shared_from_this());
  checker.resumeSessionWork();
  return checker.finishProgram(*this);
}

const constants::GlobalInitRecord* AnalysisSession::getGlobalInitializer(
    const ast::ExprAST& global) const {
  const auto found =
      globalInitializers_.find(declarationRegistry.getDeclarationId(global));
  return found == globalInitializers_.end() ? nullptr : &found->second;
}

const constants::GlobalInitRecord& AnalysisSession::cacheGlobalInitializer(
    const ast::ExprAST& global, constants::GlobalInitRecord record) {
  const auto declaration = declarationRegistry.getDeclarationId(global);
  if (!declaration) {
    sun::support::logAndThrowError(
        "Cannot cache an initializer without a declaration local ID");
  }
  return globalInitializers_.try_emplace(declaration, std::move(record))
      .first->second;
}

AnalysisSession::AnalysisSession()
    : rootScope(std::make_unique<GlobalScope>(*this)) {
  prepareFileScope(0);
}

AnalysisSession::~AnalysisSession() = default;

void AnalysisSession::prepareSourceModules(const ast::BlockExprAST& block) {
  if (isDeclarationPreparationFinished()) {
    logAndThrowError("Cannot index source modules after preparation");
  }
  std::vector<DeclarationId> modules;
  std::map<DeclarationId, std::vector<SourceModuleFragment>> fragments;
  /** Retain namespace boundaries without descending into callable bodies. */
  const auto visit = [&](auto&& self, const ast::BlockExprAST& body,
                         DeclarationId module, const ast::ExprAST* boundary,
                         sun::support::SourceFileId file) -> void {
    auto [entry, inserted] = fragments.try_emplace(module);
    if (inserted) {
      modules.push_back(module);
    }
    entry->second.push_back({&body, boundary, file});
    for (const auto& expression : body.getBody()) {
      const auto sourceFile =
          expression->getSourceFileId() ? expression->getSourceFileId() : file;
      if (expression->getType() == ast::ASTNodeType::SOURCE_FILE) {
        self(self, static_cast<const ast::BlockExprAST&>(*expression), module,
             expression.get(), sourceFile);
      } else if (const auto* nested =
                     dynamic_cast<const ast::ModuleAST*>(expression.get())) {
        const auto id = declarationRegistry.getDeclarationId(*nested);
        if (!id) {
          logAndThrowError("Source module has no registered local ID");
        }
        self(self, nested->getBody(), id, nested, sourceFile);
      } else if (const auto* moon =
                     dynamic_cast<const ast::MoonScopeAST*>(expression.get());
                 moon && moon->isOwnBundle()) {
        const auto id = moon->getContentHash().empty()
                            ? module
                            : declarationRegistry.getDeclarationId(*moon);
        self(self, moon->getBody(), id, moon, sourceFile);
      }
    }
  };
  visit(visit, block, getGlobalModuleId(), nullptr, block.getSourceFileId());
  sourceModuleIds_ = std::move(modules);
  sourceModules_ = std::move(fragments);
}

const std::vector<DeclarationId>& AnalysisSession::getSourceModuleIds() const {
  if (!isDeclarationPreparationFinished()) {
    logAndThrowError("Source modules require a prepared program interface");
  }
  return sourceModuleIds_;
}

const std::vector<SourceModuleFragment>&
AnalysisSession::getSourceModuleFragments(DeclarationId module) const {
  if (!isDeclarationPreparationFinished()) {
    logAndThrowError("Source modules require a prepared program interface");
  }
  const auto found = sourceModules_.find(module);
  if (found == sourceModules_.end()) {
    logAndThrowError("Module local ID is not a prepared source module");
  }
  return found->second;
}

void AnalysisSession::finishDeclarationPreparation() {
  if (declarationRegistry.isRegistrationFrozen()) {
    return;
  }
  declarationRegistry.validateDeclarationPreparation();
  rootScope->freezeLookupBindings();
  declarationRegistry.freezeRegistration();
}

FileScope& AnalysisSession::prepareFileScope(sun::support::SourceFileId file) {
  if (const auto found = fileScopes_.find(file); found != fileScopes_.end()) {
    return *found->second;
  }
  if (rootScope->areLookupBindingsFrozen()) {
    logAndThrowError(
        "Cannot create a file scope after lookup bindings are frozen");
  }
  auto scope = std::make_shared<FileScope>(declarationRegistry, *types, file);
  scope->scopeName = "file " + std::to_string(file);
  rootScope->retainChild(scope);
  fileScopes_.emplace(file, scope.get());
  return *scope;
}

FileScope& AnalysisSession::getFileScope(
    sun::support::SourceFileId file) const {
  const auto found = fileScopes_.find(file);
  if (found == fileScopes_.end()) {
    logAndThrowError("File scope has not been prepared");
  }
  return *found->second;
}

ModuleScope* AnalysisSession::findModuleFragment(
    DeclarationId module, sun::support::SourceFileId file) const {
  const auto found = moduleFragments_.find(module);
  if (found == moduleFragments_.end()) {
    return nullptr;
  }
  const auto fragment = found->second.find(file);
  return fragment == found->second.end() ? nullptr : fragment->second;
}

ModuleScope* AnalysisSession::findModuleFragmentForLookup(
    DeclarationId module, sun::support::SourceFileId file) const {
  const auto found = moduleFragments_.find(module);
  if (found == moduleFragments_.end() || found->second.empty()) {
    return nullptr;
  }
  const auto fragment = found->second.find(file);
  return (fragment == found->second.end() ? found->second.begin() : fragment)
      ->second;
}

ModuleScope* AnalysisSession::findModuleFragmentByPath(
    const std::string& path) const {
  const auto found = namedModuleFragments_.find(path);
  return found == namedModuleFragments_.end() ? nullptr : found->second;
}

void AnalysisSession::registerModuleFragment(ModuleScope& fragment,
                                             const std::string& path) {
  if (rootScope->areLookupBindingsFrozen()) {
    logAndThrowError(
        "Cannot index a module fragment after lookup bindings are frozen");
  }
  auto& files = moduleFragments_[fragment.declarationId];
  const auto [entry, inserted] =
      files.try_emplace(fragment.sourceFileId, &fragment);
  if (!inserted && entry->second != &fragment) {
    logAndThrowError("A module fragment already exists for this source file");
  }
  namedModuleFragments_[path] = &fragment;
}

ModuleScope& AnalysisSession::getModuleFragment(
    DeclarationId module, sun::support::SourceFileId file) const {
  if (auto* fragment = findModuleFragment(module, file)) {
    return *fragment;
  }
  logAndThrowError(
      "Module fragment has not been prepared for the requested file");
}

ModuleScope& AnalysisSession::prepareModuleFragment(
    LexicalScope& scope, sun::support::SourceFileId file) {
  if (scope.getType() != ScopeType::Module) {
    logAndThrowError("Module fragment preparation requires a module scope");
  }
  auto& module = static_cast<ModuleScope&>(scope);
  if (auto* fragment = findModuleFragment(module.declarationId, file)) {
    return *fragment;
  }
  if (module.areLookupBindingsFrozen() ||
      rootScope->areLookupBindingsFrozen()) {
    logAndThrowError(
        "Cannot create a module fragment after lookup bindings are frozen");
  }
  auto* enclosing = module.parent;
  if (enclosing->getType() == ScopeType::Module) {
    enclosing = &prepareModuleFragment(*enclosing, file);
  } else {
    enclosing = &prepareFileScope(file);
  }
  auto& fragment =
      enclosing->declareModule(module.scopeName, module.declarationId);
  fragment.scopePath = module.scopePath;
  fragment.qualifiedName = module.qualifiedName;
  fragment.isEmbeddedDependency = module.isEmbeddedDependency;
  return fragment;
}

LexicalScope& AnalysisSession::prepareMemberDefinitionScope(
    LexicalScope& scope, sun::support::SourceFileId file) {
  if (scope.getSourceFileId() == file) {
    return scope;
  }
  std::shared_ptr<LexicalScope> retained;
  switch (scope.getType()) {
    case ScopeType::Global:
    case ScopeType::File:
      return prepareFileScope(file);
    case ScopeType::Module:
      return prepareModuleFragment(scope, file);
    case ScopeType::Class: {
      auto member = std::make_shared<ClassScope>(declarationRegistry, *types);
      member->classBaseName = static_cast<ClassScope&>(scope).classBaseName;
      retained = std::move(member);
      break;
    }
    case ScopeType::Interface: {
      auto member =
          std::make_shared<InterfaceScope>(declarationRegistry, *types);
      member->interfaceBaseName =
          static_cast<InterfaceScope&>(scope).interfaceBaseName;
      retained = std::move(member);
      break;
    }
    case ScopeType::Parameters: {
      const auto& source = *scope.asParameters();
      auto parameters =
          std::make_shared<ParameterScope>(declarationRegistry, *types);
      for (const auto& [name, type] : source.getTypeParameters()) {
        parameters->declareTypeParameter(name, type);
      }
      for (const auto& [name, lifetime] : source.getLifetimeParameters()) {
        parameters->declareLifetimeParameter(name, lifetime);
      }
      retained = std::move(parameters);
      break;
    }
    default:
      logAndThrowError(
          "Partial-member preparation requires a class or parameter scope");
  }
  auto& parent = prepareMemberDefinitionScope(*scope.parent, file);
  retained->scopeName = scope.scopeName;
  retained->scopePath = scope.scopePath;
  parent.retainChild(retained);
  return *retained;
}

const ast::PrototypeAST& AnalysisSession::getDeclarationPrototype(
    DeclarationId id) const {
  const auto* syntax = getDeclarationSyntax(id);
  if (const auto* function = dynamic_cast<const ast::FunctionAST*>(syntax)) {
    return function->getProto();
  }
  if (const auto* lambda = dynamic_cast<const ast::LambdaAST*>(syntax)) {
    return lambda->getProto();
  }
  if (const auto* prototype =
          getDeclarationConstruction(id).intrinsicPrototype) {
    return *prototype;
  }
  logAndThrowError("Callable declaration has no registered prototype");
}

CallableInputs AnalysisSession::getCallableSignature(DeclarationId id) const {
  if (isCallablePrepared(id)) {
    const bool fromInterface =
        interface_ && interface_->declarations().contains(id) &&
        interface_->declarations().getDeclarationRecord(id).getType();
    const auto& contracts =
        fromInterface ? interface_->declarations() : declarationRegistry;
    const auto& record =
        contracts.getDeclaredRecord<CallableDeclarationRecord>(id);
    const auto& type = fromInterface ? interface_->getType(record.type)
                                     : types->getTypeRecord(record.type);
    CallableInputs result;
    result.declarationId = id;
    result.returnType = types->getFrontendType(
        type.result, record.lifetimes.results.empty()
                         ? LifetimeContract{}
                         : record.lifetimes.results.front());
    for (size_t i = 0; i < type.parameters.size(); ++i) {
      result.paramTypes.push_back(types->getFrontendType(
          type.parameters[i], i < record.lifetimes.parameters.size()
                                  ? record.lifetimes.parameters[i]
                                  : LifetimeContract{}));
    }
    result.canThrow = type.canThrow;
    result.isCVariadic = type.isCVariadic;
    result.isCExtern = record.definition == DefinitionKind::Foreign;
    result.captures = getCallableCaptures(id);
    result.qualifiedName = record.qualifiedName.empty()
                               ? QualifiedName({}, record.name)
                               : record.qualifiedName;
    result.visibility = record.visibility;
    result.isForwardDeclaration = record.isForwardDeclaration;
    return result;
  }
  const auto& prototype = getDeclarationPrototype(id);
  if (!hasCallableReturnType(id) || !hasCallableParamTypes(id)) {
    logAndThrowError(
        "Callable signature is not prepared for '" + prototype.getName() + "'",
        prototype.getLocation());
  }
  CallableInputs result;
  result.declarationId = id;
  result.returnType = getCallableReturnType(id);
  result.paramTypes = getCallableParamTypes(id);
  if (hasCallableVariadicTypes(id)) {
    const auto& pack = getCallableVariadicTypes(id);
    result.paramTypes.insert(result.paramTypes.end(), pack.begin(), pack.end());
  }
  result.captures = getCallableCaptures(id);
  result.qualifiedName = getDeclarationName(id);
  result.canThrow = prototype.canThrow();
  result.isCVariadic = prototype.isCVariadic();
  if (const auto* function = getDeclarationSyntax<ast::FunctionAST>(id)) {
    result.isCExtern = function->isCExtern();
    const auto owner = declarationRegistry.getDeclarationRecord(id).owner;
    const bool member = owner && (declarationRegistry.getSourceKind(owner) ==
                                      DeclarationKind::Class ||
                                  declarationRegistry.getSourceKind(owner) ==
                                      DeclarationKind::Interface);
    result.isForwardDeclaration = !member && function->isExtern() &&
                                  !function->isCExtern() &&
                                  !function->isPrecompiled();
    result.visibility = function->getVisibility();
  }
  return result;
}

sun::types::TypePtr AnalysisSession::getCallableType(DeclarationId id) const {
  const auto signature = getCallableSignature(id);
  return sun::types::Types::Function(signature.returnType, signature.paramTypes,
                                     signature.canThrow, signature.isCExtern);
}

void AnalysisSession::registerDeclarationDefinitionScope(
    DeclarationId id, LexicalScope* definitionScope) {
  declarationRegistry.getDeclarationRecord(id);
  if (!definitionScope) {
    logAndThrowError("Declaration scope registration requires a scope");
  }
  auto& construction = declarations[id];
  auto* origin = definitionScope;
  // Partial members keep their own file's imports and their class parameters.
  if (const auto* syntax = getDeclarationSyntax(id)) {
    const auto file = syntax->getSourceFileId();
    if (file && file != definitionScope->getSourceFileId()) {
      if (construction.definitionScopeOrigin == origin &&
          construction.definitionScope &&
          construction.definitionScope->getSourceFileId() == file) {
        return;
      }
      definitionScope = &prepareMemberDefinitionScope(*definitionScope, file);
    }
  }
  construction.definitionScopeOrigin = origin;
  construction.definitionScope = definitionScope;
}

LexicalScope* AnalysisSession::getDeclarationDefinitionScope(
    DeclarationId id) const {
  auto* scope = getDeclarationConstruction(id).definitionScope;
  if (!scope) {
    logAndThrowError(
        "Internal error: declaration definition scope was not registered");
  }
  return scope;
}

ParameterScope* AnalysisSession::getDeclarationParameterScope(
    DeclarationId id) const {
  auto* scope = getDeclarationConstruction(id).parameterScope;
  if (!scope) {
    logAndThrowError(
        "Internal error: declaration parameter scope was not prepared");
  }
  return scope;
}

ParameterScope* AnalysisSession::prepareDeclarationParameterScope(
    DeclarationId id) {
  const auto& record = declarationRegistry.getDeclarationRecord(id);
  auto* definition = getDeclarationDefinitionScope(id);
  auto& construction = declarations.at(id);
  if (!construction.parameterScope) {
    auto parameters =
        std::make_shared<ParameterScope>(declarationRegistry, *types);
    definition->retainChild(parameters);
    construction.parameterScope = parameters.get();
  }
  auto* scope = construction.parameterScope;
  for (const auto parameter : record.getLifetimeParameters()) {
    scope->declareLifetimeParameter(
        declarationRegistry.getDeclarationRecord(parameter).name,
        LifetimeUse{LifetimeKind::Parameter, parameter});
  }
  const auto kind = record.getSourceKind();
  const auto ownerKind = record.owner
                             ? declarationRegistry.getSourceKind(record.owner)
                             : DeclarationKind::Module;
  if (kind == DeclarationKind::Class || kind == DeclarationKind::Interface ||
      ownerKind == DeclarationKind::Class ||
      ownerKind == DeclarationKind::Interface) {
    scope->declareLifetimeParameter("this",
                                    LifetimeUse{LifetimeKind::Receiver, {}});
  }
  return scope;
}

ClassShapePreparationState AnalysisSession::getClassShapePreparationState(
    DeclarationId id) const {
  declarationRegistry.getDeclarationRecord(id);
  const auto construction = classConstruction.find(id);
  return construction != classConstruction.end()
             ? construction->second.shapeState
             : ClassShapePreparationState::Unprepared;
}

bool AnalysisSession::isClassShapePrepared(DeclarationId id) const {
  const auto state = getClassShapePreparationState(id);
  if (state == ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape preparation re-entered before completion");
  }
  if (state == ClassShapePreparationState::Failed) {
    logAndThrowError("Class shape preparation previously failed");
  }
  return state == ClassShapePreparationState::Ready;
}

bool AnalysisSession::beginClassShapePreparation(DeclarationId id) {
  if (declarationRegistry.getDeclarationRecord(id).getKind() !=
      DeclarationKind::Class) {
    logAndThrowError("Class shape preparation requires a class declaration");
  }
  if (isClassShapePrepared(id)) {
    return false;
  }
  classConstruction[id].shapeState = ClassShapePreparationState::Preparing;
  return true;
}

void AnalysisSession::completeClassShapePreparation(DeclarationId id) {
  if (getClassShapePreparationState(id) !=
      ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape completed without active preparation");
  }
  classConstruction.at(id).shapeState = ClassShapePreparationState::Ready;
}

void AnalysisSession::failClassShapePreparation(DeclarationId id) {
  if (getClassShapePreparationState(id) !=
      ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape failed without active preparation");
  }
  classConstruction.at(id).shapeState = ClassShapePreparationState::Failed;
}

}  // namespace sun::semantic_analysis
