/** @file Maintains frontend construction progress in its owning context. */
#include "semantic_analysis/analysis_state.h"

#include "ast/function_ast.h"
#include "ast/lambda_ast.h"
#include "semantic_analysis/lexical_scope.h"

/** Implements frontend class preparation without publishing mutable work. */
namespace sun::semantic_analysis {

AnalysisState::AnalysisState()
    : rootScope(std::make_unique<GlobalScope>(declarationRegistry, *types)) {
  rootScope->getOrCreateFileScope(0);
}

AnalysisState::~AnalysisState() = default;

const ast::PrototypeAST& AnalysisState::getDeclarationPrototype(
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

CallableInputs AnalysisState::getCallableSignature(
    DeclarationId id) const {
  if (isCallablePrepared(id)) {
    const auto& record =
        declarationRegistry.getDeclaredRecord<CallableDeclarationRecord>(id);
    const auto& type = types->getTypeRecord(record.type);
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

sun::types::TypePtr AnalysisState::getCallableType(
    DeclarationId id) const {
  const auto signature = getCallableSignature(id);
  return sun::types::Types::Function(signature.returnType, signature.paramTypes,
                                     signature.canThrow, signature.isCExtern);
}

void AnalysisState::registerDeclarationDefinitionScope(
    DeclarationId id, LexicalScope* definitionScope) {
  declarationRegistry.getDeclarationRecord(id);
  if (!definitionScope) {
    logAndThrowError("Declaration scope registration requires a scope");
  }
  // A partial-class method can originate in a different file from its class.
  // Retain that file without losing the enclosing class or parameter bindings.
  if (const auto* syntax = getDeclarationSyntax(id)) {
    const auto file = syntax->getSourceFileId();
    if (file && file != definitionScope->getSourceFileId()) {
      definitionScope = &definitionScope->getOrCreateFileScope(file);
    }
  }
  declarations[id].definitionScope = definitionScope;
}

LexicalScope* AnalysisState::getDeclarationDefinitionScope(
    DeclarationId id) const {
  auto* scope = getDeclarationConstruction(id).definitionScope;
  if (!scope) {
    logAndThrowError(
        "Internal error: declaration definition scope was not registered");
  }
  return scope;
}

LexicalScope* AnalysisState::getDeclarationParameterScope(
    DeclarationId id) const {
  auto* scope = getDeclarationConstruction(id).parameterScope;
  if (!scope) {
    logAndThrowError(
        "Internal error: declaration parameter scope was not prepared");
  }
  return scope;
}

LexicalScope* AnalysisState::prepareDeclarationParameterScope(
    DeclarationId id) {
  const auto& record = declarationRegistry.getDeclarationRecord(id);
  auto* definition = getDeclarationDefinitionScope(id);
  auto& construction = declarations.at(id);
  if (!construction.parameterScope) {
    auto parameters =
        std::make_shared<ParameterScope>(declarationRegistry, *types);
    parameters->parent = definition;
    construction.parameterScope = parameters.get();
    definition->children.push_back(std::move(parameters));
  }
  auto* scope = construction.parameterScope;
  for (const auto parameter : record.getLifetimeParameters()) {
    scope->lifetimeParameters.insert_or_assign(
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
    scope->lifetimeParameters.insert_or_assign(
        "this", LifetimeUse{LifetimeKind::Receiver, {}});
  }
  return scope;
}

ClassShapePreparationState AnalysisState::getClassShapePreparationState(
    DeclarationId id) const {
  declarationRegistry.getDeclarationRecord(id);
  const auto construction = classConstruction.find(id);
  return construction != classConstruction.end()
             ? construction->second.shapeState
             : ClassShapePreparationState::Unprepared;
}

bool AnalysisState::isClassShapePrepared(DeclarationId id) const {
  const auto state = getClassShapePreparationState(id);
  if (state == ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape preparation re-entered before completion");
  }
  if (state == ClassShapePreparationState::Failed) {
    logAndThrowError("Class shape preparation previously failed");
  }
  return state == ClassShapePreparationState::Ready;
}

bool AnalysisState::beginClassShapePreparation(DeclarationId id) {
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

void AnalysisState::completeClassShapePreparation(DeclarationId id) {
  if (getClassShapePreparationState(id) !=
      ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape completed without active preparation");
  }
  classConstruction.at(id).shapeState = ClassShapePreparationState::Ready;
}

void AnalysisState::failClassShapePreparation(DeclarationId id) {
  if (getClassShapePreparationState(id) !=
      ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape failed without active preparation");
  }
  classConstruction.at(id).shapeState = ClassShapePreparationState::Failed;
}

}  // namespace sun::semantic_analysis
