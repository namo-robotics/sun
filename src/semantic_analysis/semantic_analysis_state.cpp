/** @file Maintains frontend construction progress in its owning context. */
#include "semantic_analysis/semantic_analysis_state.h"

#include "ast/function_ast.h"
#include "ast/lambda_ast.h"
#include "semantic_analysis/semantic_scope.h"

/** Implements frontend class preparation without publishing mutable work. */
namespace sun::semantic_analysis {
const ast::PrototypeAST& SemanticAnalysisState::getDeclarationPrototype(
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

CallableInputs SemanticAnalysisState::getCallableSignature(
    DeclarationId id) const {
  const auto& record = dynamic_cast<const CallableDeclarationRecord&>(
      declarationRegistry.getDeclarationRecord(id));
  if (declarationRegistry.getDeclarationState(id) == DeclarationState::Failed) {
    logAndThrowError("Callable declaration previously failed");
  }
  if (record.type) {
    if (!declarationRegistry.isDeclarationDeclared(id)) {
      logAndThrowError("Callable declaration is not ready");
    }
    const auto& type = types->getCanonicalType(record.type);
    CallableInputs result;
    result.declarationId = id;
    result.returnType = types->getFrontendType(
        type.result, record.lifetimes.results.empty()
                         ? LifetimeContract{}
                         : record.lifetimes.results.front());
    const size_t receiver =
        !record.parameters.empty() &&
        declarationRegistry.getDeclarationRecord(record.parameters.front())
                .name == "this";
    for (size_t i = receiver; i < type.parameters.size(); ++i) {
      result.paramTypes.push_back(types->getFrontendType(
          type.parameters[i], i < record.lifetimes.parameters.size()
                                  ? record.lifetimes.parameters[i]
                                  : LifetimeContract{}));
    }
    result.canThrow = type.canThrow;
    result.isCVariadic = type.isCVariadic;
    result.isCExtern = record.definition == DefinitionKind::Foreign;
    for (const auto& capture : record.captures) {
      using program::CaptureMode;
      const bool borrowed = capture.mode == CaptureMode::Borrow ||
                            capture.mode == CaptureMode::BorrowMutable;
      const auto captureType =
          borrowed ? types->getCanonicalType(capture.type).element
                   : capture.type;
      result.captures.push_back(
          {declarationRegistry.getDeclarationRecord(capture.declaration).name,
           types->getFrontendType(captureType),
           borrowed                            ? CaptureKind::Borrow
           : capture.mode == CaptureMode::Move ? CaptureKind::Owned
                                               : CaptureKind::ByValue,
           capture.isConst, capture.declaration});
    }
    if (getDeclarationSyntax(id) ||
        getDeclarationConstruction(id).intrinsicPrototype) {
      result.qualifiedName = getDeclarationName(id);
    } else {
      result.qualifiedName = QualifiedName({}, record.name);
    }
    if (const auto* function = getDeclarationSyntax<ast::FunctionAST>(id)) {
      result.visibility = function->getVisibility();
      const bool member =
          record.owner && (declarationRegistry.getSourceKind(record.owner) ==
                               DeclarationKind::Class ||
                           declarationRegistry.getSourceKind(record.owner) ==
                               DeclarationKind::Interface);
      result.isForwardDeclaration = !member && function->isExtern() &&
                                    !function->isCExtern() &&
                                    !function->isPrecompiled();
    }
    return result;
  }
  const auto& prototype = getDeclarationPrototype(id);
  const auto signature = getCallable(prototype);
  if (!signature.hasResolvedReturnType() ||
      !signature.hasResolvedParamTypes()) {
    logAndThrowError(
        "Callable signature is not prepared for '" + prototype.getName() + "'",
        prototype.getLocation());
  }
  CallableInputs result;
  result.declarationId = id;
  result.returnType = signature.getResolvedReturnType();
  result.paramTypes = signature.getResolvedParamTypes();
  if (signature.hasResolvedVariadicTypes()) {
    const auto& pack = signature.getResolvedVariadicTypes();
    result.paramTypes.insert(result.paramTypes.end(), pack.begin(), pack.end());
  }
  result.captures = signature.getCaptures();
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

sun::types::TypePtr SemanticAnalysisState::getCallableType(
    DeclarationId id) const {
  const auto signature = getCallableSignature(id);
  return sun::types::Types::Function(signature.returnType, signature.paramTypes,
                                     signature.canThrow, signature.isCExtern);
}

void SemanticAnalysisState::registerDeclarationDefinitionScope(
    DeclarationId id, SemanticScopeBase* definitionScope) {
  declarationRegistry.getDeclarationRecord(id);
  if (!definitionScope) {
    logAndThrowError("Declaration scope registration requires a scope");
  }
  declarations[id].definitionScope = definitionScope;
}

SemanticScopeBase* SemanticAnalysisState::getDeclarationDefinitionScope(
    DeclarationId id) const {
  auto* scope = getDeclarationConstruction(id).definitionScope;
  if (!scope) {
    logAndThrowError(
        "Internal error: declaration definition scope was not registered");
  }
  return scope;
}

ClassShapePreparationState SemanticAnalysisState::getClassShapePreparationState(
    DeclarationId id) const {
  declarationRegistry.getDeclarationRecord(id);
  const auto construction = classConstruction.find(id);
  return construction != classConstruction.end()
             ? construction->second.shapeState
             : ClassShapePreparationState::Unprepared;
}

bool SemanticAnalysisState::isClassShapePrepared(DeclarationId id) const {
  const auto state = getClassShapePreparationState(id);
  if (state == ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape preparation re-entered before completion");
  }
  if (state == ClassShapePreparationState::Failed) {
    logAndThrowError("Class shape preparation previously failed");
  }
  return state == ClassShapePreparationState::Ready;
}

bool SemanticAnalysisState::beginClassShapePreparation(DeclarationId id) {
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

void SemanticAnalysisState::completeClassShapePreparation(DeclarationId id) {
  if (getClassShapePreparationState(id) !=
      ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape completed without active preparation");
  }
  classConstruction.at(id).shapeState = ClassShapePreparationState::Ready;
}

void SemanticAnalysisState::failClassShapePreparation(DeclarationId id) {
  if (getClassShapePreparationState(id) !=
      ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape failed without active preparation");
  }
  classConstruction.at(id).shapeState = ClassShapePreparationState::Failed;
}

}  // namespace sun::semantic_analysis
