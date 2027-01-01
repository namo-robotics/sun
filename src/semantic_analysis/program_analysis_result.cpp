/** @file Retains checked source decisions without constructing semantic output.
 */
#include "semantic_analysis/program_analysis_result.h"

#include "ast/ast_children.h"
#include "semantic_analysis/type_registry.h"
#include "support/error.h"
#include "types/argument_compatibility.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/interface_type.h"
#include "types/reference_type.h"

/** Separates the recorded results of checking from semantic construction. */
namespace sun::semantic_analysis {
std::unique_ptr<const ModuleAnalysisResult>
ProgramAnalysisResult::extractModuleResult(DeclarationId module) const {
  if (!complete &&
      !analysisSession().analyzedSourceModules().contains(module)) {
    support::logAndThrowError(
        "Module results require completed program analysis or a completed "
        "source module");
  }
  const auto& fragments = analysisSession().getSourceModuleFragments(module);
  auto result = std::unique_ptr<ModuleAnalysisResult>(
      new ModuleAnalysisResult(module, session));
  auto& retained = result->checked_;
  std::set<const ast::ExprAST*> moduleSyntax;
  /** Retain only syntax within this module, excluding nested module boundaries. */
  const auto visit = [&](auto&& self, const ast::ExprAST& expression) -> void {
    switch (expression.getType()) {
      case ast::ASTNodeType::MODULE:
      case ast::ASTNodeType::MOON_SCOPE:
      case ast::ASTNodeType::SOURCE_FILE:
        return;
      default:
        break;
    }
    if (!moduleSyntax.insert(&expression).second) {
      return;
    }
    facts.copyExpression(expression, retained.facts);
    ast::forEachChild(expression,
                      [&](const ast::ExprAST& child) { self(self, child); });
  };
  for (const auto& fragment : fragments) {
    for (const auto& expression : fragment.body->getBody()) {
      visit(visit, *expression);
    }
  }
  /** Generated bodies follow their declaration owner rather than the requester. */
  const auto ownsDeclaration = [&](DeclarationId id) {
    return declarationRegistry().getDeclarationRecord(id).module == module;
  };
  for (const auto* function : functionOrder) {
    if (ownsDeclaration(declarationRegistry().getDeclarationId(*function))) {
      retained.functionOrder.push_back(function);
      visit(visit, *function);
    }
  }
  /** Copy typed decisions only when their syntax belongs to this result. */
  const auto copyDecisions = [&](const auto& original, auto& destination) {
    for (const auto& entry : original) {
      if (moduleSyntax.contains(entry.first)) {
        destination.insert(entry);
      }
    }
  };
  copyDecisions(operations, retained.operations);
  copyDecisions(patterns, retained.patterns);
  copyDecisions(iterationBindings, retained.iterationBindings);
  copyDecisions(lambdas, retained.lambdas);
  copyDecisions(functions, retained.functions);
  copyDecisions(fieldInitializations, retained.fieldInitializations);
  for (const auto& initialization : globals) {
    if (ownsDeclaration(
            declarationRegistry().getDeclarationId(*initialization.first))) {
      retained.globals.push_back(initialization);
    }
  }
  for (const auto id : selectedDeclarations) {
    if (ownsDeclaration(id)) {
      retained.selectedDeclarations.insert(id);
    }
  }
  for (const auto& entry : generatedStorage) {
    if (ownsDeclaration(entry.first.first)) {
      retained.generatedStorage.insert(entry);
    }
  }
  retained.importedRoots = importedRoots;
  retained.nominalBorrows = nominalBorrows;
  return result;
}

void ProgramAnalysisResult::recordNominalBorrowCompatibility() {
  std::vector<std::pair<program::TypeId, sun::types::TypePtr>> nominal;
  for (auto id : declarationRegistry().getDeclarationIds()) {
    const auto& record = declarationRegistry().getDeclarationRecord(id);
    if (!record.getType() || record.getTemplate()) {
      continue;
    }
    sun::types::TypePtr type;
    if (record.getKind() == DeclarationKind::Class) {
      type = types().findClass(id, DeclarationState::Registered);
    } else if (record.getKind() == DeclarationKind::Enum) {
      type = types().findEnum(id, DeclarationState::Registered);
    }
    if (type) {
      nominal.emplace_back(record.getType(), type);
    }
  }
  for (const auto& [source, from] : nominal) {
    for (const auto& [target, to] : nominal) {
      if (source != target && sun::types::referenceParameterAccepts(
                                  sun::types::ReferenceType(to, false), from)) {
        nominalBorrows.emplace(source.index(), target.index());
      }
    }
  }
}

void ProgramAnalysisResult::beginFunction(const ast::FunctionAST& function) {
  if (!recording_ || function.isPrecompiled() || function.isExtern()) {
    return;
  }
  if (functions.try_emplace(&function, false).second) {
    functionOrder.push_back(&function);
  }
  selectedDeclarations.insert(declarationRegistry().getDeclarationId(function));
}

void ProgramAnalysisResult::finishFunction(const ast::FunctionAST& function) {
  if (recording_ && functions.contains(&function)) {
    functions[&function] = true;
  }
}

bool ProgramAnalysisResult::needsSemanticBody(DeclarationId id) const {
  if (!recording_ || selectedDeclarations.contains(id)) {
    return true;
  }
  while (id) {
    if (importedRoots.contains(id)) {
      return false;
    }
    const auto& record = declarationRegistry().getDeclarationRecord(id);
    id = record.owner ? record.owner : record.module;
  }
  return true;
}

void ProgramAnalysisResult::recordBoundMethod(
    const ast::MemberAccessAST& member, const sun::types::ClassMethod& method,
    sun::types::TypePtr type) {
  if (!recording_) {
    return;
  }
  selectDeclaration(method.declarationId);
  selectType(type);
  operations.insert_or_assign(&member,
                              CheckedBoundMethod{&member, method, type});
}

void ProgramAnalysisResult::recordValue(const ast::GenericCallAST& call,
                                        DeclarationId target) {
  if (!recording_) {
    return;
  }
  selectDeclaration(target);
  operations.insert_or_assign(&call, CheckedGenericCall{&call, target});
}

void ProgramAnalysisResult::recordLoopConstruction(const ExprAST& expression,
                                                   const ExprAST* condition,
                                                   const ExprAST& body,
                                                   const ExprAST* step,
                                                   const ExprAST* initializer) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(
      &expression,
      CheckedLoop{&expression, condition, &body, step, initializer});
}

void ProgramAnalysisResult::recordLoopExit(const ExprAST& expression,
                                           bool isContinue) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&expression,
                              CheckedLoopExit{&expression, isContinue});
}

void ProgramAnalysisResult::recordBlock(const ast::BlockExprAST& block) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&block, CheckedBlock{&block});
}

void ProgramAnalysisResult::recordValue(const ast::ArrayLiteralAST& array,
                                        sun::types::TypePtr type) {
  if (!recording_) {
    return;
  }
  selectType(type);
  operations.insert_or_assign(&array, CheckedArrayLiteral{&array, type});
}

void ProgramAnalysisResult::recordIndex(const ast::IndexAST& index,
                                        sun::types::TypePtr type) {
  if (!recording_) {
    return;
  }
  selectType(type);
  operations.insert_or_assign(&index, CheckedIndex{&index, type});
}

void ProgramAnalysisResult::recordClassIndex(
    const ast::IndexAST& index, const sun::types::ClassMethod& getter,
    sun::types::TypePtr resultType) {
  if (!recording_) {
    return;
  }
  selectDeclaration(getter.declarationId);
  selectType(resultType);
  operations.insert_or_assign(&index,
                              CheckedClassIndex{&index, getter, resultType});
}

void ProgramAnalysisResult::recordIndexedAssignment(
    const ast::IndexedAssignmentAST& assignment, DeclarationId setter) {
  if (!recording_) {
    return;
  }
  selectDeclaration(setter);
  operations.insert_or_assign(&assignment,
                              CheckedIndexedAssignment{&assignment, setter});
}

void ProgramAnalysisResult::recordArrayQuery(const ast::CallExprAST& call,
                                             const ast::MemberAccessAST& member,
                                             sun::types::TypePtr arrayType) {
  if (!recording_) {
    return;
  }
  selectType(arrayType);
  operations.insert_or_assign(&call,
                              CheckedArrayQuery{&call, &member, arrayType});
}

void ProgramAnalysisResult::recordMatch(const ast::MatchExprAST& match,
                                        sun::types::TypePtr resultType) {
  if (!recording_) {
    return;
  }
  selectType(resultType);
  operations.insert_or_assign(&match, CheckedMatch{&match, resultType});
}

void ProgramAnalysisResult::recordUnsafe(const ast::UnsafeBlockAST& block) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&block, CheckedUnsafeBlock{&block});
}

void ProgramAnalysisResult::recordBranch(const ExprAST& expression,
                                         const ExprAST& condition,
                                         const ExprAST& thenArm,
                                         const ExprAST* elseArm,
                                         sun::types::TypePtr resultType) {
  if (!recording_) {
    return;
  }
  selectType(resultType);
  operations.insert_or_assign(
      &expression,
      CheckedBranch{&expression, &condition, &thenArm, elseArm, resultType});
}

void ProgramAnalysisResult::recordValue(const ast::BoolLiteralAST& literal) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&literal, CheckedBoolLiteral{&literal});
}

void ProgramAnalysisResult::recordValue(const ast::StringLiteralAST& literal) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&literal, CheckedStringLiteral{&literal});
}

void ProgramAnalysisResult::recordValue(const ast::NullLiteralAST& literal) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&literal, CheckedNullLiteral{&literal});
}

void ProgramAnalysisResult::recordValue(const ast::CharLiteralAST& literal) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&literal, CheckedCharLiteral{&literal});
}

void ProgramAnalysisResult::recordLiteral(const ast::NumberExprAST& literal,
                                          sun::types::TypePtr resolvedType) {
  if (!recording_) {
    return;
  }
  selectType(resolvedType);
  operations.insert_or_assign(&literal,
                              CheckedNumberLiteral{&literal, resolvedType});
}

void ProgramAnalysisResult::recordEnumValue(const ast::ExprAST& expression,
                                            sun::types::TypePtr type,
                                            uint64_t bits) {
  if (!recording_) {
    return;
  }
  selectType(type);
  operations.insert_or_assign(&expression,
                              CheckedEnumValue{&expression, type, bits});
}

void ProgramAnalysisResult::recordIterationConstruction(
    const sun::ast::ForInExprAST& loop, const sun::types::ClassMethod* factory,
    const sun::types::ClassMethod& next) {
  if (!recording_) {
    return;
  }
  if (factory) {
    selectDeclaration(factory->declarationId);
  }
  selectDeclaration(next.declarationId);
  operations.insert_or_assign(
      &loop,
      CheckedIteration{&loop, factory ? std::optional{*factory} : std::nullopt,
                       next});
}

void ProgramAnalysisResult::recordField(const sun::ast::ExprAST& expression,
                                        const sun::ast::ExprAST& object,
                                        const sun::types::ClassField& field) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&expression,
                              CheckedFieldAccess{&expression, &object, field});
}

void ProgramAnalysisResult::recordFieldStore(
    const sun::ast::MemberAssignmentAST& assignment,
    const sun::types::ClassField& field) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&assignment,
                              CheckedFieldStore{&assignment, field});
}

void ProgramAnalysisResult::recordStructLiteral(
    const sun::ast::StructLiteralAST& literal, sun::types::TypePtr type,
    const std::vector<const sun::types::ClassField*>& fields) {
  if (!recording_) {
    return;
  }
  selectType(type);
  std::vector<sun::types::ClassField> selectedFields;
  for (const auto* field : fields) {
    selectedFields.push_back(*field);
  }
  operations.insert_or_assign(
      &literal, CheckedStructLiteral{&literal, type, selectedFields});
}

void ProgramAnalysisResult::recordTypeDeclaration(
    const ast::DeclareTypeAST& declaration, sun::types::TypePtr type) {
  if (!recording_) {
    return;
  }
  selectType(type);
  operations.insert_or_assign(&declaration,
                              CheckedTypeDeclaration{&declaration, type});
}

void ProgramAnalysisResult::recordClass(
    const sun::ast::ExprAST& call,
    const std::vector<std::unique_ptr<sun::ast::ExprAST>>& sourceArguments,
    sun::types::TypePtr type, DeclarationId constructor) {
  if (!recording_) {
    return;
  }
  std::vector<const ast::ExprAST*> arguments;
  for (const auto& argument : sourceArguments) {
    arguments.push_back(argument.get());
  }
  operations.insert_or_assign(
      &call, CheckedClassConstruction{&call, arguments, type, constructor});
}

void ProgramAnalysisResult::recordEnum(const ast::CallExprAST& call,
                                       sun::types::TypePtr type,
                                       const sun::types::EnumVariant& variant) {
  if (!recording_) {
    return;
  }
  selectType(type);
  operations.insert_or_assign(&call,
                              CheckedEnumConstruction{&call, type, variant});
}

void ProgramAnalysisResult::recordEnumPattern(
    const ast::MatchArm& arm, sun::types::TypePtr type,
    const sun::types::EnumVariant& variant) {
  if (!recording_) {
    return;
  }
  selectType(type);
  patterns.insert_or_assign(arm.body.get(),
                            CheckedEnumPattern{&arm, type, variant});
}

void ProgramAnalysisResult::recordTypedPattern(
    const ast::MatchArm& arm, sun::types::TypePtr discriminant,
    sun::types::TypePtr bindingType) {
  if (!recording_) {
    return;
  }
  selectType(discriminant);
  selectType(bindingType);
  patterns.insert_or_assign(
      arm.body.get(), CheckedTypedPattern{&arm, discriminant, bindingType});
}

void ProgramAnalysisResult::recordRead(const ExprAST& expression,
                                       DeclarationId target) {
  if (!recording_) {
    return;
  }
  selectDeclaration(target);
  operations.insert_or_assign(&expression, CheckedRead{&expression, target});
}

void ProgramAnalysisResult::recordValue(const ast::BinaryExprAST& binary,
                                        sun::types::TypePtr resultType,
                                        bool unsignedOperation) {
  if (!recording_) {
    return;
  }
  selectType(resultType);
  operations.insert_or_assign(
      &binary, CheckedBinaryOperation{&binary, resultType, unsignedOperation});
}

void ProgramAnalysisResult::recordValue(const ast::UnaryExprAST& unary) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&unary, CheckedUnaryOperation{&unary});
}

void ProgramAnalysisResult::recordValue(const ast::GenericCallAST& call,
                                        sun::types::TypePtr resultType) {
  if (!recording_) {
    return;
  }
  selectType(resultType);
  operations.insert_or_assign(&call, CheckedBuiltinValue{&call, resultType});
}

void ProgramAnalysisResult::recordStaticPointerQuery(
    const ast::CallExprAST& call, const ast::MemberAccessAST& member,
    sun::types::TypePtr resultType) {
  if (!recording_) {
    return;
  }
  selectType(resultType);
  operations.insert_or_assign(
      &call, CheckedStaticPointerQuery{&call, &member, resultType});
}

void ProgramAnalysisResult::recordRawReference(const ast::GenericCallAST& call,
                                               sun::types::TypePtr resultType) {
  if (!recording_) {
    return;
  }
  selectType(resultType);
  operations.insert_or_assign(&call, CheckedRawReference{&call, resultType});
}

void ProgramAnalysisResult::recordRawMemory(const ast::GenericCallAST& call,
                                            sun::types::TypePtr resultType,
                                            sun::types::TypePtr elementType) {
  if (!recording_) {
    return;
  }
  selectType(resultType);
  selectType(elementType);
  operations.insert_or_assign(&call,
                              CheckedRawMemory{&call, resultType, elementType});
}

void ProgramAnalysisResult::recordTypeQuery(const ast::GenericCallAST& call,
                                            sun::types::TypePtr resultType,
                                            sun::types::TypePtr queriedType) {
  if (!recording_) {
    return;
  }
  selectType(resultType);
  selectType(queriedType);
  operations.insert_or_assign(&call,
                              CheckedTypeQuery{&call, resultType, queriedType});
}

void ProgramAnalysisResult::recordTypeTest(const ast::GenericCallAST& call,
                                           bool matches) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&call, CheckedTypeTest{&call, matches});
}

void ProgramAnalysisResult::recordScalarLifetime(
    const ast::GenericCallAST& call, sun::types::TypePtr storageType,
    DeclarationId constructor) {
  if (!recording_) {
    return;
  }
  selectType(storageType);
  selectDeclaration(constructor);
  operations.insert_or_assign(
      &call, CheckedScalarLifetime{&call, storageType, constructor});
}

void ProgramAnalysisResult::recordAlignedAllocation(
    const ast::GenericCallAST& call, sun::types::TypePtr resultType,
    sun::types::TypePtr storageType) {
  if (!recording_) {
    return;
  }
  selectType(resultType);
  selectType(storageType);
  operations.insert_or_assign(
      &call, CheckedAlignedAllocation{&call, resultType, storageType});
}

void ProgramAnalysisResult::recordRuntimeOperation(
    const ast::GenericCallAST& call, sun::types::TypePtr resultType,
    sun::types::TypePtr selectedType) {
  if (!recording_) {
    return;
  }
  selectType(resultType);
  selectType(selectedType);
  operations.insert_or_assign(
      &call, CheckedRuntimeOperation{&call, resultType, selectedType});
}

void ProgramAnalysisResult::recordIntrinsic(const ast::ExprAST& call,
                                            sun::types::TypePtr signature) {
  if (!recording_) {
    return;
  }
  selectType(signature);
  operations.insert_or_assign(&call, CheckedIntrinsic{&call, signature});
}

void ProgramAnalysisResult::recordDivisionOverflow(
    const ast::CallExprAST& call, sun::types::TypePtr operandType) {
  if (!recording_) {
    return;
  }
  selectType(operandType);
  operations.insert_or_assign(&call,
                              CheckedDivisionOverflow{&call, operandType});
}

void ProgramAnalysisResult::recordValue(const ast::CallExprAST& call,
                                        DeclarationId target,
                                        sun::types::TypePtr resultType) {
  if (!recording_) {
    return;
  }
  selectDeclaration(target);
  selectType(resultType);
  operations.insert_or_assign(&call, CheckedCall{&call, target, resultType});
}

void ProgramAnalysisResult::recordIndirectCall(const ast::CallExprAST& call,
                                               sun::types::TypePtr signature) {
  if (!recording_) {
    return;
  }
  selectType(signature);
  operations.insert_or_assign(&call, CheckedIndirectCall{&call, signature});
}

void ProgramAnalysisResult::recordVariable(
    const ast::VariableCreationAST& variable,
    sun::types::TypePtr resolvedType) {
  if (!recording_) {
    return;
  }
  selectType(resolvedType);
  operations.insert_or_assign(&variable, CheckedVariable{&variable});
}

void ProgramAnalysisResult::recordReference(
    const ast::ReferenceCreationAST& reference, sun::types::TypePtr type) {
  if (!recording_) {
    return;
  }
  selectType(type);
  operations.insert_or_assign(&reference, CheckedReference{&reference, type});
}

void ProgramAnalysisResult::recordAssignment(
    const ast::VariableAssignmentAST& assignment, DeclarationId target) {
  if (!recording_) {
    return;
  }
  selectDeclaration(target);
  operations.insert_or_assign(&assignment,
                              CheckedVariableAssignment{&assignment, target});
}

void ProgramAnalysisResult::recordStore(const ExprAST& assignment,
                                        const ExprAST& value,
                                        DeclarationId target) {
  if (!recording_) {
    return;
  }
  selectDeclaration(target);
  operations.insert_or_assign(&assignment,
                              CheckedStore{&assignment, &value, target});
}

void ProgramAnalysisResult::recordAssignment(
    const ast::CompoundAssignmentAST& compound, DeclarationId target,
    DeclarationId setter) {
  if (!recording_) {
    return;
  }
  selectDeclaration(target);
  selectDeclaration(setter);
  operations.insert_or_assign(
      &compound, CheckedCompoundAssignment{&compound, target, setter});
}

void ProgramAnalysisResult::recordCatchConstruction(
    const ast::VariableCreationAST& binding, sun::types::TypePtr type) {
  if (!recording_) {
    return;
  }
  selectType(type);
  operations.insert_or_assign(&binding, CheckedCatchBinding{&binding, type});
}

void ProgramAnalysisResult::recordThrow(const ast::ThrowAST& statement) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&statement, CheckedThrow{&statement});
}

void ProgramAnalysisResult::recordTry(const ast::TryCatchAST& statement) {
  if (!recording_) {
    return;
  }
  operations.insert_or_assign(&statement, CheckedTryCatch{&statement});
}

void ProgramAnalysisResult::recordReturn(const ast::ReturnExprAST& returned,
                                         sun::types::TypePtr resultType) {
  if (!recording_) {
    return;
  }
  selectType(resultType);
  operations.insert_or_assign(&returned, CheckedReturn{&returned, resultType});
}

void ProgramAnalysisResult::selectType(const sun::types::TypePtr& type) {
  if (!recording_ || !type) {
    return;
  }
  if (type->isClass() || type->isInterface() || type->isEnum()) {
    const auto id =
        static_cast<const sun::types::NominalType&>(*type).getDeclarationId();
    if (!selectedDeclarations.insert(id).second) {
      return;
    }
    if (type->isClass()) {
      for (const auto& method :
           static_cast<const sun::types::ClassType&>(*type).getMethods()) {
        selectDeclaration(method.declarationId);
      }
    } else if (type->isInterface()) {
      for (const auto& method :
           static_cast<const sun::types::InterfaceType&>(*type).getMethods()) {
        selectDeclaration(method.declarationId);
      }
    }
  } else if (type->isReference()) {
    selectType(static_cast<const sun::types::ReferenceType&>(*type)
                   .getReferencedType());
  } else if (type->isArray()) {
    selectType(
        static_cast<const sun::types::ArrayType&>(*type).getElementType());
  }
}

bool ProgramAnalysisResult::hasCheckedBody(DeclarationId id) const {
  for (const auto& [function, completed] : functions) {
    if (declarationRegistry().getDeclarationId(*function) == id) {
      return completed;
    }
  }
  return false;
}

bool ProgramAnalysisResult::hasCheckedInitializer(DeclarationId id) const {
  for (const auto& [syntax, operation] : operations) {
    if (const auto* variable =
            dynamic_cast<const ast::VariableCreationAST*>(syntax);
        variable && declarationRegistry().getDeclarationId(*variable) == id) {
      return true;
    }
  }
  return false;
}

}  // namespace sun::semantic_analysis
