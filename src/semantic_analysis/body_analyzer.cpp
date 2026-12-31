/** @file Checks statements, control flow, and callable bodies. */
#include "semantic_analysis/body_analyzer.h"

#include <cassert>
#include <cstddef>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/compound_assignment_ast.h"
#include "ast/exception_ast.h"
#include "ast/expr_ast.h"
#include "ast/for_expr_ast.h"
#include "ast/for_in_expr_ast.h"
#include "ast/function_ast.h"
#include "ast/if_expr_ast.h"
#include "ast/index_ast.h"
#include "ast/indexed_assignment_ast.h"
#include "ast/lambda_ast.h"
#include "ast/match_expr_ast.h"
#include "ast/member_assignment_ast.h"
#include "ast/prototype_ast.h"
#include "ast/return_expr_ast.h"
#include "ast/unsafe_block_ast.h"
#include "ast/variable_assignment_ast.h"
#include "ast/variable_creation_ast.h"
#include "ast/variable_reference_ast.h"
#include "ast/while_expr_ast.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declaration_rules.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/module_path.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/symbol_names.h"
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "support/error.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/interface_type.h"
#include "types/module_type.h"
#include "types/reference_type.h"
#include "types/type.h"
#include "types/type_cast.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

/** Checks statements, control flow, and callable bodies. */
namespace sun::semantic_analysis {
using sun::ast::ASTNodeType;
using sun::ast::BlockExprAST;
using sun::ast::ExprAST;
using sun::ast::MemberAssignmentAST;
using sun::ast::PrototypeAST;
using sun::support::logAndThrowError;
using sun::types::ClassType;
using sun::types::TypePtr;
using sun::types::Types;

using sun::types::unwrapRef;

void BodyAnalyzer::analyzeIfExpr(sun::ast::IfExprAST& ifExpr) {
  sema_.analyzeExpr(*ifExpr.getCond());
  checkConditionType(ctx_.expressionFacts(), *ifExpr.getCond());

  // Check for type guard pattern: _is<T>(var)
  auto typeGuard = extractTypeGuard(*ifExpr.getCond());
  // Lowering may unwrap single-statement bodies; each branch still owns a
  // scope.
  ctx_.createAndEnterScope();
  if (typeGuard) {
    // Apply type narrowing in the then-block
    ctx_.narrowVariable(typeGuard->first, typeGuard->second);
  }
  sema_.analyzeExpr(*ifExpr.getThen());
  ctx_.exitScope();

  if (ifExpr.getElse()) {
    ctx_.createAndEnterScope();
    sema_.analyzeExpr(*ifExpr.getElse());
    ctx_.exitScope();
  }

  ctx_.expressionFacts().setExpressionType(ifExpr, Types::Void());
  sema_.analysisResult().recordBranch(ifExpr, *ifExpr.getCond(),
                                      *ifExpr.getThen(), ifExpr.getElse());
}

void BodyAnalyzer::analyzeMatchExpr(sun::ast::MatchExprAST& matchExpr,
                                    TypePtr expectedType) {
  // Analyze the discriminant expression
  sema_.analyzeExpr(const_cast<ExprAST&>(*matchExpr.getDiscriminant()));

  // Enum discriminants get variant patterns, payload bindings, and
  // exhaustiveness checking
  TypePtr discType =
      unwrapRef(ctx_.expressionFacts().get(*(matchExpr.getDiscriminant())));
  if (discType && discType->isEnum()) {
    sema_.enums().analyzeEnumMatch(
        matchExpr, std::static_pointer_cast<sun::types::EnumType>(discType),
        expectedType);
    const auto resultType =
        preparedMatchType(ctx_.expressionFacts(), matchExpr);
    ctx_.expressionFacts().setExpressionType(matchExpr, resultType);
    sema_.analysisResult().recordMatch(matchExpr, resultType);
    checkOwnedMatchArmTypes(ctx_.expressionFacts(), matchExpr);
    return;
  }

  // Analyze each arm, propagating expectedType to arm bodies
  for (auto& arm : matchExpr.getArmsMutable()) {
    if (arm.bindingType) {
      if (!arm.bindingType->isReference()) {
        logAndThrowError("Typed match bindings must use ref or const ref",
                         arm.pattern->getLocation());
      }
      auto bindingType =
          sema_.typeResolver().typeAnnotationToType(*arm.bindingType);
      auto target = unwrapRef(bindingType);
      bool matches =
          discType && (discType->isTypeParameter() ||
                       (discType->isClass() && discType->equals(*target)));
      if (discType && discType->isClass() && target->isInterface()) {
        matches =
            static_cast<ClassType*>(discType.get())
                ->implementsInterface(
                    *static_cast<sun::types::InterfaceType*>(target.get()));
      }
      if (!matches) {
        logAndThrowError(
            "Typed match pattern does not match the concrete discriminant",
            arm.pattern->getLocation());
      }
      auto source = ctx_.expressionFacts().get(*(matchExpr.getDiscriminant()));
      if (sun::types::isMutableRef(bindingType) && source->isReference() &&
          !sun::types::isMutableRef(source)) {
        logAndThrowError(
            "Cannot bind a mutable reference through a const match "
            "discriminant",
            arm.pattern->getLocation());
      }
      sema_.expressions().checkMethodReceiver(
          *matchExpr.getDiscriminant(), "typed match binding",
          !sun::types::isMutableRef(bindingType), false,
          arm.pattern->getLocation());
      ctx_.expressionFacts().matchedTags(*arm.body) = {0};
      ctx_.expressionFacts().setExpressionType(*(arm.pattern), discType);
      auto& binding = arm.bindings.front();

      for (const auto& binding : arm.bindings) {
        if (!binding.isWildcard) {
          sema_.declarations().prepareBinding(
              ctx_.declarationRegistry().getDeclarationId(binding.declaration),
              bindingType);
        }
      }
      sema_.analysisResult().recordTypedPattern(arm, discType, bindingType);
      ctx_.createAndEnterScope();
      if (!binding.isWildcard) {
        ctx_.declareVariable(
            binding.name, bindingType, false, false,
            ctx_.declarationRegistry().getDeclarationId(binding.declaration));
      }
      sema_.analyzeExpr(*arm.body, expectedType);
      ctx_.exitScope();
      continue;
    }
    if (arm.hasPayloadParens) {
      logAndThrowError(
          "Destructuring patterns require an enum discriminant",
          arm.pattern ? arm.pattern->getLocation() : matchExpr.getLocation());
    }
    if (arm.pattern) {
      sema_.analyzeExpr(const_cast<ExprAST&>(*arm.pattern));
    }
    sema_.analyzeExpr(const_cast<ExprAST&>(*arm.body), expectedType);
  }
  // If we have an expected type and all arms resolved to it, use it
  bool allArmsMatch = expectedType != nullptr;
  if (expectedType) {
    for (const auto& arm : matchExpr.getArms()) {
      if (ctx_.expressionFacts().get(*(arm.body)) != expectedType) {
        allArmsMatch = false;
        break;
      }
    }
  }
  const auto resultType =
      allArmsMatch ? expectedType
                   : preparedMatchType(ctx_.expressionFacts(), matchExpr);
  ctx_.expressionFacts().setExpressionType(matchExpr, resultType);
  sema_.analysisResult().recordMatch(matchExpr, resultType);
  checkOwnedMatchCoverage(ctx_.expressionFacts(), matchExpr, discType);
  checkOwnedMatchArmTypes(ctx_.expressionFacts(), matchExpr);
}

void BodyAnalyzer::analyzeForLoop(sun::ast::ForExprAST& forExpr) {
  // Create scope for loop variables (init may declare variables)
  ctx_.createAndEnterScope();
  if (forExpr.getInit()) {
    sema_.analyzeExpr(const_cast<ExprAST&>(*forExpr.getInit()));
  }
  if (forExpr.getCondition()) {
    sema_.analyzeExpr(const_cast<ExprAST&>(*forExpr.getCondition()));
    checkConditionType(ctx_.expressionFacts(), *forExpr.getCondition());
  }
  if (forExpr.getIncrement()) {
    sema_.analyzeExpr(const_cast<ExprAST&>(*forExpr.getIncrement()));
  }

  sema_.analyzeExpr(const_cast<ExprAST&>(*forExpr.getBody()));
  ctx_.exitScope();
  ctx_.expressionFacts().setExpressionType(
      forExpr,
      Types::Float64());  // for loops return 0.0
  sema_.analysisResult().recordLoopConstruction(
      forExpr, forExpr.getCondition(), *forExpr.getBody(),
      forExpr.getIncrement(), forExpr.getInit());
}

void BodyAnalyzer::analyzeForInLoop(sun::ast::ForInExprAST& forInExpr) {
  // Analyze the iterable expression
  sema_.analyzeExpr(const_cast<ExprAST&>(*forInExpr.getIterable()));

  // Get the type of the iterable
  auto iterableType = ctx_.expressionFacts().get(*(forInExpr.getIterable()));

  // Convert loop variable type annotation to type
  auto loopVarType =
      sema_.typeResolver().typeAnnotationToType(forInExpr.getLoopVarType());

  // Verify the iterable type implements IIterator<T> or IIterable<T>
  auto classType = std::dynamic_pointer_cast<ClassType>(iterableType);
  if (!classType) {
    logAndThrowError(
        "for-in loop requires a class type that implements IIterator<T> "
        "or IIterable<T>",
        forInExpr.getLocation());
  }
  bool implementsIterator = false;
  bool implementsIterable = false;
  // The iteration protocols are recognized by their declarations' source names.
  for (auto interfaceId : classType->getImplementedInterfaces()) {
    const auto& declarations = ctx_.declarationRegistry();
    const auto origin = declarations.getSpecializationOrigin(interfaceId);
    const auto& source =
        declarations.getDeclarationRecord(origin ? origin : interfaceId);
    if (source.name == "IIterator") {
      implementsIterator = true;
    }
    if (source.name == "IIterable") {
      implementsIterable = true;
    }
  }
  if (!implementsIterator && !implementsIterable) {
    logAndThrowError(
        "for-in loop requires type that implements IIterator<T> or "
        "IIterable<T>, but '" +
            classType->getDisplayName() + "' does not implement either",
        forInExpr.getLocation());
  }

  // Resolve the iterator class: the iterable itself, or what iter()
  // returns. Codegen relies on these shapes, so they are all errors here.
  std::shared_ptr<ClassType> iteratorType = classType;
  const sun::types::ClassMethod* selectedFactory = nullptr;
  if (!implementsIterator) {
    const auto* iterMethod = classType->getMethod("iter");
    selectedFactory = iterMethod;
    iteratorType = iterMethod
                       ? std::dynamic_pointer_cast<ClassType>(
                             sun::types::unwrapRef(iterMethod->returnType))
                       : nullptr;
    if (!iteratorType) {
      logAndThrowError("for-in loop: '" + classType->getDisplayName() +
                           "' must define iter() returning an iterator "
                           "class",
                       forInExpr.getLocation());
    }
  }
  const sun::types::ClassMethod* nextMethod = iteratorType->getMethod("next");
  if (!nextMethod || !nextMethod->returnType) {
    logAndThrowError("for-in loop: iterator '" +
                         iteratorType->getDisplayName() +
                         "' must define next(container: ref " +
                         classType->getDisplayName() + ") Option<T>",
                     forInExpr.getLocation());
  }

  // next() takes exactly the iterable by ref: codegen passes the
  // iterable's address, so any other parameter type would reinterpret it
  bool containerOk = nextMethod->paramTypes.size() == 1 &&
                     nextMethod->paramTypes[0] &&
                     nextMethod->paramTypes[0]->isReference();
  if (containerOk) {
    TypePtr paramType = sun::types::unwrapRef(nextMethod->paramTypes[0]);
    containerOk = paramType && (paramType->isTypeParameter() ||
                                paramType->equals(*classType));
  }
  if (!containerOk) {
    logAndThrowError("for-in loop: iterator '" +
                         iteratorType->getDisplayName() +
                         "' must take the iterable by reference: "
                         "next(container: ref " +
                         classType->getDisplayName() + ")",
                     forInExpr.getLocation());
  }

  // The element type is the payload of next()'s Option<T>; the loop
  // variable annotation must agree with it
  TypePtr elementType;
  if (auto* opt = dynamic_cast<sun::types::EnumType*>(
          sun::types::unwrapRef(nextMethod->returnType).get())) {
    const sun::types::EnumVariant* some = opt->getVariant("Some");
    if (some && some->payloadTypes.size() == 1 && opt->hasVariant("None")) {
      elementType = some->payloadTypes[0];
    }
  }
  if (!elementType) {
    logAndThrowError("for-in loop: iterator '" +
                         iteratorType->getDisplayName() +
                         "' must return Option<T> from next(), got '" +
                         nextMethod->returnType->toDisplayString() + "'",
                     forInExpr.getLocation());
  }
  // An iterator that yields Option<ref X> borrows: `for (var x: X in c)`
  // binds x to the element in place rather than copying it out, which is
  // what lets a container be iterated without duplicating elements it
  // still owns. Writing `ref X` in the annotation says the same thing.
  if (elementType->isReference() && loopVarType &&
      !loopVarType->isReference() &&
      sun::types::unwrapRef(elementType)->equals(*loopVarType)) {
    loopVarType = elementType;
  }
  if (loopVarType && !elementType->isTypeParameter() &&
      !loopVarType->isTypeParameter() && !elementType->equals(*loopVarType)) {
    logAndThrowError("for-in loop variable '" + forInExpr.getLoopVar() +
                         "' has type '" + loopVarType->toDisplayString() +
                         "' but the iterator yields '" +
                         elementType->toDisplayString() + "'",
                     forInExpr.getLocation());
  }

  // Create scope for loop body with loop variable
  sema_.declarations().prepareBinding(
      ctx_.declarationRegistry().getDeclarationId(forInExpr), loopVarType);
  sema_.analysisResult().recordIterationBinding(forInExpr, loopVarType);
  if (sema_.analysisResult().isRecordingEnabled()) {
    const auto origin = ctx_.declarationRegistry().getDeclarationId(forInExpr);
    const auto owner =
        ctx_.declarationRegistry().getDeclarationRecord(origin).owner;
    const auto module =
        ctx_.declarationRegistry().getDeclarationRecord(origin).module;
    for (const auto& [role, type] :
         std::vector<std::pair<std::string, TypePtr>>{
             {"iteration.container", iterableType},
             {"iteration.iterator", iteratorType}}) {
      const auto storage = ctx_.declarationRegistry().registerDeclaration(
          DeclarationKind::Variable, role, owner, module, {}, origin, role);
      sema_.declarations().prepareBinding(storage, type);
      sema_.analysisResult().generatedStorage[{origin, role}] = storage;
    }
  }
  ctx_.createAndEnterScope();
  ctx_.declareVariable(forInExpr.getLoopVar(), loopVarType,
                       /*isParam=*/false, forInExpr.isConst(),
                       ctx_.declarationRegistry().getDeclarationId(forInExpr));
  sema_.analyzeExpr(const_cast<ExprAST&>(*forInExpr.getBody()));
  ctx_.exitScope();

  ctx_.expressionFacts().setExpressionType(
      forInExpr,
      Types::Float64());  // for-in loops return 0.0
  sema_.analysisResult().recordIterationConstruction(forInExpr, selectedFactory,
                                                     *nextMethod);
}

void BodyAnalyzer::analyzeUnsafeBlock(sun::ast::UnsafeBlockAST& unsafeBlock) {
  // Track that we're inside an unsafe block
  ctx_.enterUnsafeBlock();

  // Unsafe blocks have the same lexical visibility as ordinary blocks.
  ctx_.createAndEnterScope();
  sema_.bodies().analyzeBlock(unsafeBlock.getBody());
  ctx_.exitScope();

  // Exit unsafe block tracking
  ctx_.exitUnsafeBlock();

  sema_.analysisResult().recordUnsafe(unsafeBlock);
  const auto& body = unsafeBlock.getBody();
  ctx_.expressionFacts().setExpressionType(
      unsafeBlock, body.isEmpty()
                       ? Types::Void()
                       : requireResolvedType(ctx_.expressionFacts(),
                                             *body.getBody().back()));
}

void BodyAnalyzer::analyzeReturnExpr(sun::ast::ReturnExprAST& returnExpr) {
  TypePtr declaredReturn = ctx_.currentFunctionReturnType();
  if (returnExpr.hasValue()) {
    // Propagate the function's return type for return-position inference
    // (e.g. `return Option.None;`)
    ctx_.expressionFacts().setReturnTarget(returnExpr, declaredReturn);
    sema_.analyzeExpr(const_cast<ExprAST&>(*returnExpr.getValue()),
                      declaredReturn);
    TypePtr valueType =
        requireResolvedType(ctx_.expressionFacts(), *returnExpr.getValue());
    // Call results are final here. Legacy block expressions can still carry
    // a void annotation even when their last branch produces a value.
    const auto valueKind = returnExpr.getValue()->getType();
    if ((valueKind == sun::ast::ASTNodeType::CALL ||
         valueKind == sun::ast::ASTNodeType::GENERIC_CALL) &&
        valueType->isVoid() && declaredReturn && !declaredReturn->isVoid()) {
      logAndThrowError("Return requires a value of type '" +
                           declaredReturn->toDisplayString() + "'",
                       returnExpr.getLocation());
    }
    const bool returnsPayloadEnum =
        valueType->isEnum() &&
        static_cast<const sun::types::EnumType&>(*valueType).hasPayload();
    if (declaredReturn && (declaredReturn->isEnum() || returnsPayloadEnum) &&
        !declaredReturn->equals(*valueType)) {
      logAndThrowError("Return value has type '" +
                           valueType->toDisplayString() + "', expected '" +
                           declaredReturn->toDisplayString() + "'",
                       returnExpr.getLocation());
    }
    // Returning by value out of a borrow would hand the caller a second
    // value backed by the borrowed storage.
    if (valueType && valueType->isReference() && declaredReturn &&
        !declaredReturn->isReference() &&
        !sun::types::typeCopiesByRead(declaredReturn)) {
      logAndThrowError(
          "Cannot return a borrowed '" + declaredReturn->toDisplayString() +
              "' by value: reading it out of the borrow would copy it. "
              "Return 'ref " +
              declaredReturn->toDisplayString() +
              "' to keep borrowing, copy it explicitly with clone(), or "
              "move the value out first (pop()/remove()/swap_remove() on a "
              "container).",
          returnExpr.getLocation());
    }
    if (!declaredReturn || !declaredReturn->isReference()) {
      sema_.expressions().checkMoveSource(*returnExpr.getValue(),
                                          returnExpr.getLocation());
    }
    ctx_.expressionFacts().setExpressionType(returnExpr, valueType);
  } else {
    if (declaredReturn && !declaredReturn->isVoid()) {
      logAndThrowError("Return requires a value of type '" +
                           declaredReturn->toDisplayString() + "'",
                       returnExpr.getLocation());
    }
    ctx_.expressionFacts().setExpressionType(returnExpr, Types::Void());
  }
  sema_.analysisResult().recordReturn(returnExpr, declaredReturn);
}

void BodyAnalyzer::analyzeVariableAssignment(
    sun::ast::VariableAssignmentAST& varAssign) {
  const auto* varInfo = resolveVariableAssignmentTarget(varAssign);
  const auto expectedTargetType =
      assignmentValueType(varInfo, varAssign.getLocation());

  // Analyze the value expression with expected type
  sema_.analyzeExpr(const_cast<ExprAST&>(*varAssign.getValue()),
                    expectedTargetType);
  TypePtr rhsType = ctx_.expressionFacts().get(*(varAssign.getValue()));
  sema_.expressions().checkMoveSource(*varAssign.getValue(),
                                      varAssign.getLocation());

  if (varInfo) {
    // Check type compatibility for interface polymorphism
    if (!sema_.expressions().coerceAssignmentValue(
            const_cast<ExprAST&>(*varAssign.getValue()), expectedTargetType)) {
      logAndThrowError("Cannot assign value of type '" +
                           rhsType->toDisplayString() + "' to variable '" +
                           varAssign.getName() + "' of type '" +
                           varInfo->type->toDisplayString() + "'",
                       varAssign.getLocation());
    }
    ctx_.expressionFacts().setExpressionType(varAssign, varInfo->type);
  } else {
    ctx_.expressionFacts().setExpressionType(
        varAssign,
        requireResolvedType(ctx_.expressionFacts(), *varAssign.getValue()));
  }
  sema_.analysisResult().recordAssignment(
      varAssign, varInfo ? varInfo->declarationId : DeclarationId{});
}

const VariableInfo* BodyAnalyzer::resolveVariableAssignmentTarget(
    sun::ast::VariableAssignmentAST& varAssign) {
  // Look up the variable's type first for expected type propagation
  sema_.declarations().ensureGlobalAnalyzed(varAssign.getName());
  const VariableInfo* varInfo = ctx_.lookupVariable(varAssign.getName());
  if (varInfo) {
    if (varInfo->isCatchBinding) {
      logAndThrowError(
          "A catch binding cannot be replaced; assign individual payload "
          "fields",
          varAssign.getLocation());
    }
    ctx_.expressionFacts().setTarget(varAssign, varInfo->declarationId);
  }
  // A module-level global is emitted using its declaration ID; record it so
  // codegen can find the symbol (locals keep the name as written).
  if (varInfo && varInfo->isGlobal) {
    ctx_.expressionFacts().setName(
        varAssign, ctx_.resolveNameWithUsings(varAssign.getName()));
  }
  if (varInfo) {
    sema_.expressions().checkVariableWrite(*varInfo, varAssign.getName(),
                                           varAssign.getLocation());
  }
  return varInfo;
}

TypePtr BodyAnalyzer::assignmentValueType(
    const VariableInfo* varInfo, const sun::support::SourceLocation& location) {
  TypePtr expectedTargetType = nullptr;
  if (varInfo) {
    expectedTargetType = varInfo->type;
    // For reference types, the target is the referenced type
    if (expectedTargetType && expectedTargetType->isReference()) {
      auto* refType =
          static_cast<sun::types::ReferenceType*>(expectedTargetType.get());
      expectedTargetType = refType->getReferencedType();
      if (expectedTargetType && expectedTargetType->isInterface()) {
        logAndThrowError("Cannot assign through a borrowed interface view",
                         location);
      }
    }
  }

  return expectedTargetType;
}

void BodyAnalyzer::analyzeCompoundAssignment(
    sun::ast::CompoundAssignmentAST& compound) {
  DeclarationId indexedSetter;
  // By-value captures are immutable (mirror VARIABLE_ASSIGNMENT)
  if (compound.getTarget()->getType() == ASTNodeType::VARIABLE_REFERENCE) {
    const auto& varRef = static_cast<const sun::ast::VariableReferenceAST&>(
        *compound.getTarget());
    const VariableInfo* varInfo = ctx_.lookupVariable(varRef.getName());
    if (varInfo) {
      sema_.expressions().checkCaptureWrite(*varInfo, varRef.getName(),
                                            compound.getLocation());
    }
  }

  // Analyze the target as a read: gives the whole target subtree
  // resolved types (codegen signedness depends on them)
  sema_.analyzeExpr(const_cast<ExprAST&>(*compound.getTarget()));
  sema_.expressions().requireMutablePlace(*compound.getTarget(), "assign to",
                                          compound.getLocation());
  TypePtr targetType = sun::types::unwrapRef(
      ctx_.expressionFacts().get(*(compound.getTarget())));
  if (compound.getTarget()->getType() == ASTNodeType::INDEX) {
    const auto& index =
        static_cast<const sun::ast::IndexAST&>(*compound.getTarget());
    auto receiver =
        sun::types::unwrapRef(ctx_.expressionFacts().get(*(index.getTarget())));
    if (const auto* cls = sun::types::tryGetType<ClassType>(receiver)) {
      const auto* method =
          ctx_.accessibleMethod(*cls, "__setindex__", compound.getLocation());
      if (!method) {
        logAndThrowError("Class does not implement __setindex__ for assignment",
                         compound.getLocation());
      }
      sema_.expressions().checkUnsafeCall(method->isUnsafe, "__setindex__",
                                          compound.getLocation());
      ctx_.expressionFacts().setTarget(compound, method->declarationId);
      indexedSetter = method->declarationId;
    }
  }

  // Analyze the value with the target's type as expected
  sema_.analyzeExpr(const_cast<ExprAST&>(*compound.getValue()), targetType);
  TypePtr rhsType = ctx_.expressionFacts().get(*(compound.getValue()));

  if (!sema_.expressions().coerceAssignmentValue(
          const_cast<ExprAST&>(*compound.getValue()), targetType)) {
    logAndThrowError("Cannot apply '" + compound.getOp().text +
                         "' with value of type '" + rhsType->toDisplayString() +
                         "' to target of type '" +
                         targetType->toDisplayString() + "'",
                     compound.getLocation());
  }

  sema_.expressions().checkNumericOperands(
      *compound.getTarget(), *compound.getValue(), compound.binaryOpKind(),
      compound.getLocation());
  sema_.expressions().checkIntegerDivision(
      *compound.getTarget(), *compound.getValue(), compound.getOp().kind,
      compound.getLocation());

  // Compound assignment is a statement; codegen returns the stored value
  ctx_.expressionFacts().setExpressionType(compound, Types::Void());
  sema_.analysisResult().recordAssignment(
      compound, ctx_.expressionFacts().target(*(compound.getTarget())),
      indexedSetter);
}

void BodyAnalyzer::analyzeMemberAssignment(
    sun::ast::MemberAssignmentAST& memberAssign) {
  // Analyze the object first so the field type can flow into the value
  // as the expected type (e.g. `this.value = Option.None;`)
  sema_.analyzeExpr(const_cast<ExprAST&>(*memberAssign.getObject()));
  sema_.expressions().requireMutablePlace(
      *memberAssign.getObject(),
      "assign to field '" + memberAssign.getMemberName() + "' of",
      memberAssign.getLocation());

  TypePtr objectType = ctx_.expressionFacts().get(*(memberAssign.getObject()));
  objectType = unwrapRef(objectType);

  // mod.global = value: a write to a module-level variable, not a field
  if (objectType && objectType->isModule()) {
    analyzeModuleGlobalAssignment(memberAssign, *objectType);
    ctx_.expressionFacts().setExpressionType(memberAssign, Types::Void());
    return;
  }

  if (objectType && objectType->isRawPointer()) {
    if (!ctx_.isInUnsafeBlock()) {
      logAndThrowError(
          "Dereferencing 'raw_ptr' can only be done in an unsafe block",
          memberAssign.getLocation());
    }
    objectType = static_cast<const sun::types::RawPointerType&>(*objectType)
                     .getPointeeType();
  } else if (objectType && objectType->isStaticPointer()) {
    objectType = static_cast<const sun::types::StaticPointerType&>(*objectType)
                     .getPointeeType();
  }

  TypePtr expectedFieldType;
  if (objectType && objectType->isClass()) {
    auto* classType = static_cast<ClassType*>(objectType.get());
    if (const sun::types::ClassField* field =
            ctx_.accessibleField(*classType, memberAssign.getMemberName(),
                                 memberAssign.getLocation())) {
      ctx_.expressionFacts().setTarget(memberAssign, field->declarationId);
      expectedFieldType = field->type;
    }
  }
  sema_.analyzeExpr(const_cast<ExprAST&>(*memberAssign.getValue()),
                    expectedFieldType);
  sema_.expressions().checkMoveSource(*memberAssign.getValue(),
                                      memberAssign.getLocation());

  if (objectType && objectType->isClass()) {
    auto* classType = static_cast<ClassType*>(objectType.get());
    const sun::types::ClassField* field =
        classType->getField(memberAssign.getMemberName());
    if (field) {
      TypePtr rhsType = ctx_.expressionFacts().get(*(memberAssign.getValue()));
      TypePtr fieldType = field->type;

      if (!sema_.expressions().coerceAssignmentValue(
              const_cast<ExprAST&>(*memberAssign.getValue()), fieldType)) {
        logAndThrowError("Cannot assign value of type '" +
                             rhsType->toDisplayString() + "' to field '" +
                             memberAssign.getMemberName() + "' of type '" +
                             fieldType->toDisplayString() + "'",
                         memberAssign.getLocation());
      }
    }
  }

  ctx_.expressionFacts().setExpressionType(memberAssign, Types::Void());
  if (objectType && objectType->isClass()) {
    const auto* field = static_cast<const ClassType&>(*objectType)
                            .getField(memberAssign.getMemberName());
    if (field) {
      sema_.analysisResult().recordFieldStore(memberAssign, *field);
    }
  }
}

void BodyAnalyzer::analyzeIndexedAssignment(
    sun::ast::IndexedAssignmentAST& assignment) {
  DeclarationId indexedSetter;
  sema_.analyzeExpr(const_cast<ExprAST&>(*assignment.getTarget()));
  sema_.expressions().requireMutablePlace(*assignment.getTarget(),
                                          "assign to an element of",
                                          assignment.getLocation());
  sema_.analyzeExpr(const_cast<ExprAST&>(*assignment.getValue()));
  sema_.expressions().checkMoveSource(*assignment.getValue(),
                                      assignment.getLocation());

  // Retain the setter selected for a class indexed assignment.
  if (assignment.getTarget()->getType() == ASTNodeType::INDEX) {
    const auto& idx =
        static_cast<const sun::ast::IndexAST&>(*assignment.getTarget());
    TypePtr objType = unwrapRef(ctx_.expressionFacts().get(*(idx.getTarget())));
    if (objType && objType->isClass()) {
      const auto* method =
          ctx_.accessibleMethod(static_cast<const ClassType&>(*objType),
                                "__setindex__", assignment.getLocation());
      if (!method) {
        logAndThrowError("Class does not implement __setindex__ for assignment",
                         assignment.getLocation());
      }
      ctx_.expressionFacts().setTarget(assignment, method->declarationId);
      indexedSetter = method->declarationId;
      sema_.expressions().checkUnsafeCall(method->isUnsafe, "__setindex__",
                                          assignment.getLocation());
    }
  }

  // Get the element type from the target (what we're assigning to)
  TypePtr elementType = ctx_.expressionFacts().get(*(assignment.getTarget()));
  ExprAST* valueExpr = const_cast<ExprAST*>(assignment.getValue());

  // Try to coerce integer literal to target type (throws if doesn't fit)
  sema_.expressions().coerceIntegerLiteral(valueExpr, elementType,
                                           /*throwOnFail=*/true);

  ctx_.expressionFacts().setExpressionType(
      assignment,
      requireResolvedType(ctx_.expressionFacts(), *assignment.getValue()));
  sema_.analysisResult().recordIndexedAssignment(assignment, indexedSetter);
}

/** Keeps callable definition-state tracking local to body analysis. */
namespace {
/** Tracks a callable definition while its body is checked.
 * For example, an unknown name in a function body leaves its declaration
 * Failed. Successful checking marks the analyzed definition ready.
 * Template validation leaves declaration state unchanged.
 */
class DefinitionGuard {
  DeclarationRegistry& registry_;
  DeclarationId declarationId_;
  bool constructsDefinition_;
  int exceptionCount_;

 public:
  /** Track a concrete body when analysis retains its checked decisions.
   * For example, a prepared method transitions from Declared to Defining.
   * @param registry Registry that outlives this guard.
   * @param declarationId Callable whose signature has been resolved.
   * @param constructsDefinition Whether checking completes a concrete
   * definition.
   */
  DefinitionGuard(DeclarationRegistry& registry, DeclarationId declarationId,
                  bool constructsDefinition)
      : registry_(registry),
        declarationId_(declarationId),
        constructsDefinition_(constructsDefinition),
        exceptionCount_(std::uncaught_exceptions()) {
    if (!constructsDefinition_) {
      return;
    }
    registry_.setDeclarationState(declarationId_, DeclarationState::Defining);
  }

  /** Publish successful checking or record failure without replacing its
   * diagnostic. */
  ~DefinitionGuard() {
    if (constructsDefinition_ &&
        registry_.getDeclarationState(declarationId_) ==
            DeclarationState::Defining) {
      registry_.setDeclarationState(declarationId_,
                                    std::uncaught_exceptions() > exceptionCount_
                                        ? DeclarationState::Failed
                                        : DeclarationState::Defined);
    }
  }

  /** Keep failure tracking owned by one analysis scope. */
  DefinitionGuard(const DefinitionGuard&) = delete;
  /** Prevent transferring tracking between existing analysis scopes. */
  DefinitionGuard& operator=(const DefinitionGuard&) = delete;
};
}  // namespace

void BodyAnalyzer::analyzeBlock(BlockExprAST& block) {
  for (const auto& expression : block.getBody()) {
    sema_.analyzeExpr(*expression);
  }
  sema_.analysisResult().recordBlock(block);
}

/**
 * Sun has no implicit returns: a function whose signature promises a value
 * must leave through an explicit `return` on every path. Checked
 * after the body is analyzed, so match discriminants carry their types.
 */
static void checkAllPathsReturn(const ExpressionFacts& expressionFacts,
                                const PrototypeAST& proto,
                                const BlockExprAST& body,
                                const TypePtr& returnType,
                                const sun::support::SourceLocation& loc) {
  if (!returnType || returnType->isVoid()) {
    return;
  }
  if (sun::semantic_analysis::alwaysExits(expressionFacts, body)) {
    return;
  }
  const std::string name =
      proto.getName().empty() ? "lambda" : "'" + proto.getName() + "'";
  logAndThrowError("Function " + name +
                       " can reach the end of its body without a value: " +
                       "it must end in a `return` on every path. Sun has no "
                       "implicit returns.",
                   loc);
}

void BodyAnalyzer::analyzeFunction(sun::ast::FunctionAST& func) {
  PrototypeAST& proto = const_cast<PrototypeAST&>(func.getProto());

  if (!requiresFunctionBodyAnalysis(func)) {
    return;
  }

  sema_.requireBodyAnalysisAllowed(func);
  const auto declaration = ctx_.declarationRegistry().getDeclarationId(func);
  AnalysisContext::ScopeSwitchGuard parameters(
      ctx_, ctx_.programInterface().getDeclarationParameterScope(declaration));
  DefinitionGuard definition(ctx_.declarationRegistry(), declaration,
                             sema_.analysisResult().isRecordingEnabled());

  // Format the function signature for scope diagnostics.
  std::string funcSig = sun::semantic_analysis::formatFunctionSignature(
      ctx_.declarationNames().name(proto).display(),
      ctx_.programInterface().getCallableParamTypes(declaration));

  const auto scopeReturnType = resolveFunctionBodyReturnType(func);
  enterGenericParameterScope(proto);
  ctx_.enterFunctionScope(funcSig, ctx_.declarationNames().name(proto),
                          proto.canThrow(), scopeReturnType);

  declareReceiver(func);

  // Field defaults see the definition scope and this, before parameters exist.
  analyzeFieldInitializers(func);

  declareParameters(proto);
  declareCaptures(proto);

  analyzeFunctionStatements(func);

  // No implicit returns: a non-void signature must be met by an explicit
  // return (or throw) on every path. Moon stubs carry no body to check.
  if (!ctx_.isInMoonScope()) {
    checkAllPathsReturn(ctx_.expressionFacts(), proto, func.getBody(),
                        scopeReturnType, func.getLocation());
  }
}

bool BodyAnalyzer::requiresFunctionBodyAnalysis(
    const sun::ast::FunctionAST& func) {
  const auto& proto = func.getProto();
  rejectRefEnvReturnType(proto.getReturnType(), func.getLocation(),
                         /*allowNamed=*/true);

  sema_.declarations().checkSignatureLifetimes(proto, func.getLocation());

  // For extern functions (no body), just validate and return
  if (func.isExtern()) {
    if (!proto.hasReturnType()) {
      logAndThrowError("Extern function '" + proto.getName() +
                           "' must have an explicit return type",
                       func.getLocation());
    }
    if (func.isCExtern()) {
      validateExternSignature(ctx_.programInterface(), func);
    }
    return false;
  }

  // Compiled declarations may carry an empty block instead of a null body.
  // There are no statements or return paths to recheck in an imported stub.
  if (ctx_.isInMoonScope() && func.getBody().getBody().empty()) {
    return false;
  }

  // A pack's arity and types come from the call site, so a template body
  // holding one has nothing concrete to check yet. Each specialization is
  // prepared on instantiation and checked by the specialization body pass.
  if (proto.hasVariadicParam()) {
    return false;
  }

  // Sun has no va_arg, so C varargs are only meaningful on an extern
  // declaration where the callee is C code.
  if (proto.isCVariadic()) {
    logAndThrowError(
        "C varargs ('...') are only allowed on 'extern function' "
        "declarations; '" +
            proto.getName() + "' has a body",
        func.getLocation());
  }

  return true;
}

TypePtr BodyAnalyzer::resolveFunctionBodyReturnType(
    const sun::ast::FunctionAST& func) {
  const auto& proto = func.getProto();
  // Return type for return-position inference. Some paths (class method
  // pass 2) reach here before the proto's resolved return type is applied;
  // resolve the annotation in the current scope (type parameter bindings for
  // specialized classes are active here).
  TypePtr scopeReturnType = ctx_.programInterface().getCallableReturnType(
      ctx_.programInterface().declarationRegistry.getDeclarationId(proto));
  if (!scopeReturnType && proto.hasReturnType() && !proto.isGeneric()) {
    scopeReturnType =
        sema_.typeResolver().typeAnnotationToType(*proto.getReturnType());
  }

  if (ctx_.getCurrentClass() && proto.getName() == "init" && scopeReturnType &&
      !scopeReturnType->isVoid()) {
    logAndThrowError(
        "Constructors cannot return values; use throws for failures",
        func.getLocation());
  }
  if (func.isTest() && (!scopeReturnType || !scopeReturnType->isVoid())) {
    logAndThrowError(
        "Test functions return void and report failures by throwing",
        func.getLocation());
  }

  if (proto.isConstMethod()) {
    scopeReturnType = sema_.typeResolver().createConstView(scopeReturnType);
  }
  return scopeReturnType;
}

void BodyAnalyzer::declareReceiver(const sun::ast::FunctionAST& func) {
  const auto& proto = func.getProto();
  // Declare 'this' for methods (when we're inside a class context); it is
  // immutable inside a const method
  if (ctx_.getCurrentClass()) {
    ctx_.declareVariable("this", ctx_.getCurrentClass(),
                         /*isParam=*/true,
                         /*isConst=*/proto.isConstMethod(),
                         sema_.declarations().getReceiver(func));
  }
}

void BodyAnalyzer::enterGenericParameterScope(const PrototypeAST& proto) {
  if (!proto.isGeneric()) {
    return;
  }
  // Abstract bindings retain constraints so template bodies can use the
  // members promised by each type parameter.
  const auto& parameters = proto.getTypeParameters();
  const auto& parameterIds =
      ctx_.declarationRegistry().getSourceDeclaration(proto).getTypeParameters();
  std::vector<std::string> names;
  std::vector<TypePtr> types;
  for (size_t index = 0; index < parameters.size(); ++index) {
    names.push_back(parameters[index].name);
    types.push_back(sun::semantic_analysis::makeTypeParameter(
        parameters[index], ctx_.declarationRegistry(), parameterIds.at(index)));
  }
  ctx_.enterTypeParamScope(names, types);
}

void BodyAnalyzer::declareParameters(const PrototypeAST& proto,
                                     const std::vector<TypePtr>* resolved) {
  const auto& identity = ctx_.declarationRegistry().getSourceDeclaration(proto);
  const auto parameters = ctx_.declarationRegistry().getSourceParameters(proto);
  const auto variadicParameters =
      ctx_.declarationRegistry().getVariadicParameters(proto);
  for (const auto* ids :
       {&parameters, &variadicParameters, &identity.getTypeParameters(),
        &identity.getLifetimeParameters()}) {
    for (const auto id : *ids) {
      ctx_.registerDeclarationDefinitionScope(id, &ctx_.currentScope());
    }
  }
  // Declare parameters
  for (size_t i = 0; i < proto.getArgs().size(); ++i) {
    const auto& [argName, argType] = proto.getArgs()[i];
    TypePtr paramType =
        resolved ? resolved->at(i)
                 : sema_.typeResolver().typeAnnotationToType(argType);
    ctx_.declareVariable(argName, paramType, true, false, parameters.at(i));
  }
}

void BodyAnalyzer::declareCaptures(const PrototypeAST& proto) {
  // Add captured variables to scope (so nested functions can see them),
  // marked as captures so mutation checks and nested capture lists can
  // distinguish them from ordinary locals
  for (const auto& cap : ctx_.programInterface().getCallableCaptures(
           ctx_.programInterface().declarationRegistry.getDeclarationId(
               proto))) {
    ctx_.declareVariable(cap.name, cap.type, false, cap.isConst,
                         cap.declarationId, cap.kind);
  }
}

void BodyAnalyzer::analyzeFieldInitializers(
    const sun::ast::FunctionAST& function) {
  const auto& statements = function.getBody().getBody();
  for (size_t i = 0; i < function.getFieldInitializerCount(); ++i) {
    sema_.analyzeExpr(*statements.at(i));
  }
}

void BodyAnalyzer::analyzeFunctionStatements(
    const sun::ast::FunctionAST& function) {
  const auto& statements = function.getBody().getBody();
  for (size_t i = function.getFieldInitializerCount(); i < statements.size();
       ++i) {
    sema_.analyzeExpr(*statements[i]);
  }
}

void BodyAnalyzer::analyzeLambda(sun::ast::LambdaAST& lambda) {
  sema_.requireBodyAnalysisAllowed(lambda);
  PrototypeAST& proto = const_cast<PrototypeAST&>(lambda.getProto());
  AnalysisContext::ScopeSwitchGuard parameters(
      ctx_, ctx_.programInterface().getDeclarationParameterScope(
                ctx_.declarationRegistry().getDeclarationId(lambda)));

  // Enter function scope (empty signature - lambdas are anonymous)
  // Nested functions in lambdas will still get outer function prefixes
  // Pass canThrow flag from the lambda's prototype
  ctx_.enterFunctionScope(
      "", sun::semantic_analysis::QualifiedName(), proto.canThrow(),
      ctx_.programInterface().getCallableReturnType(
          ctx_.programInterface().declarationRegistry.getDeclarationId(proto)));

  // Lambdas don't have type parameters (no generic lambdas)

  declareParameters(proto);
  declareCaptures(proto);

  analyzeBlock(const_cast<BlockExprAST&>(lambda.getBody()));

  // Same rule as named functions: no implicit returns
  checkAllPathsReturn(
      ctx_.expressionFacts(), proto, lambda.getBody(),
      ctx_.programInterface().getCallableReturnType(
          ctx_.programInterface().declarationRegistry.getDeclarationId(proto)),
      lambda.getLocation());

  ctx_.exitScope();
}

void BodyAnalyzer::analyzeMethodBody(
    sun::ast::FunctionAST& methodFunc,
    std::shared_ptr<sun::types::ClassType> classType) {
  sema_.requireBodyAnalysisAllowed(methodFunc);
  AnalysisContext::ScopeSwitchGuard parameters(
      ctx_, ctx_.programInterface().getDeclarationParameterScope(
                ctx_.declarationRegistry().getDeclarationId(methodFunc)));
  AnalysisContext::SourceFileGuard sourceFile(ctx_, methodFunc.getSourceFileId());
  // Set class context for member access through this.
  auto savedClass = ctx_.getCurrentClass();
  if (classType) {
    ctx_.setCurrentClass(classType);
  }

  // Compute method signature with substituted param types for nested function
  // qualification
  const auto& proto = methodFunc.getProto();
  std::vector<TypePtr> substitutedParamTypes;
  for (const auto& [argName, argType] : proto.getArgs()) {
    substitutedParamTypes.push_back(
        sema_.typeResolver().typeAnnotationToType(argType));
  }
  std::string methodSig = sun::semantic_analysis::formatFunctionSignature(
      proto.getName(), substitutedParamTypes);
  // Resolve the return type under the active bindings so return-position
  // inference (e.g. `return Option.None;`) has the expected type
  TypePtr methodReturnType;
  if (proto.hasReturnType()) {
    methodReturnType =
        sema_.typeResolver().typeAnnotationToType(*proto.getReturnType());
  }
  sema_.declarations().prepareFunctionDeclaration(
      ctx_.declarationRegistry().getDeclarationId(methodFunc));
  sema_.analysisResult().beginFunction(methodFunc);
  DefinitionGuard definition(
      ctx_.declarationRegistry(),
      ctx_.declarationRegistry().getDeclarationId(methodFunc),
      sema_.analysisResult().isRecordingEnabled());

  // A const method body sees the const view of its return type
  if (proto.isConstMethod()) {
    methodReturnType = sema_.typeResolver().createConstView(methodReturnType);
  }
  ctx_.enterFunctionScope(
      methodSig, classType->getQualifiedName().memberNamed(proto.getName()),
      proto.canThrow(), methodReturnType);
  if (classType) {
    ctx_.declareVariable("this", classType, /*isParam=*/true,
                         /*isConst=*/proto.isConstMethod(),
                         sema_.declarations().getReceiver(methodFunc));
  }

  ctx_.expressionFacts().clearTree(methodFunc.getBody());
  analyzeFieldInitializers(methodFunc);

  declareParameters(proto, &substitutedParamTypes);

  if (proto.getName() == "init" && methodReturnType &&
      !methodReturnType->isVoid()) {
    logAndThrowError(
        "Constructors cannot return values; use throws for failures",
        methodFunc.getLocation());
  }

  analyzeFunctionStatements(methodFunc);

  sema_.analysisResult().recordBlock(methodFunc.getBody());
  sema_.analysisResult().finishFunction(methodFunc);

  ctx_.exitScope();
  ctx_.setCurrentClass(savedClass);
}

void BodyAnalyzer::analyzeThrow(sun::ast::ThrowAST& statement) {
  auto* function = ctx_.currentFunctionScope();
  if (!function) {
    logAndThrowError("throw requires a function body", statement.getLocation());
  }
  if (!function->functionCanThrow &&
      !ctx_.currentScope().hasExceptionHandler()) {
    logAndThrowError("throw requires a try block or a throws declaration",
                     statement.getLocation());
  }
  if (statement.value) {
    sema_.analyzeExpr(*statement.value);
    auto type = ctx_.expressionFacts().get(*(statement.value));
    if (!type || !type->isClass() ||
        !static_cast<sun::types::ClassType*>(type.get())->isException()) {
      logAndThrowError("Only a value declared with exception can be thrown",
                       statement.getLocation());
    }
  } else if (!ctx_.currentScope().hasExceptionHandler(true)) {
    logAndThrowError("A bare throw requires an active catch handler",
                     statement.getLocation());
  }
  sema_.analysisResult().recordThrow(statement);
  ctx_.expressionFacts().setExpressionType(statement, Types::Void());
}

void BodyAnalyzer::analyzeTryCatch(sun::ast::TryCatchAST& statement) {
  ctx_.createAndEnterScope();
  ctx_.currentScope().catchesExceptions = true;
  sema_.analyzeExpr(*statement.body);
  ctx_.exitScope();
  bool catchAll = false;
  std::vector<sun::types::TypePtr> preceding;
  for (auto& handler : statement.handlers) {
    if (catchAll) {
      logAndThrowError("A catch-all handler must be last",
                       handler.body->getLocation());
    }
    ctx_.createAndEnterScope();
    ctx_.currentScope().activeExceptionHandler = true;
    if (handler.binding) {
      auto& binding =
          static_cast<sun::ast::VariableCreationAST&>(*handler.binding);
      auto type = sema_.typeResolver().typeAnnotationToType(
          *binding.getTypeAnnotation());
      if (!type->isClass() ||
          !static_cast<sun::types::ClassType*>(type.get())->isException()) {
        logAndThrowError("A catch type must name an exception declaration; '" +
                             type->toDisplayString() + "' is not an exception",
                         binding.getLocation());
      }
      for (const auto& previous : preceding) {
        for (auto ancestor =
                 std::static_pointer_cast<sun::types::ClassType>(type);
             ancestor; ancestor = ancestor->getExceptionParent()) {
          if (ancestor->equals(*previous)) {
            logAndThrowError(
                "An earlier catch already handles this exception family",
                binding.getLocation());
          }
        }
      }
      preceding.push_back(type);
      ctx_.expressionFacts().setExpressionType(binding, type);
      sema_.declarations().prepareBinding(
          ctx_.declarationRegistry().getDeclarationId(binding), type);
      sema_.analysisResult().recordCatchConstruction(binding, type);
      ctx_.declareVariable(
          binding.getName(), type, false, false,
          ctx_.declarationRegistry().getDeclarationId(binding), std::nullopt,
          true);
    } else {
      catchAll = true;
    }
    sema_.analyzeExpr(*handler.body);
    ctx_.exitScope();
  }
  sema_.analysisResult().recordTry(statement);
  ctx_.expressionFacts().setExpressionType(statement, Types::Void());
}

// -------------------------------------------------------------------
// Module variable assignments
// -------------------------------------------------------------------

void BodyAnalyzer::analyzeModuleGlobalAssignment(
    MemberAssignmentAST& assign, const sun::types::Type& objectType) {
  const auto& moduleType =
      static_cast<const sun::types::ModuleType&>(objectType);
  const std::string& modPath = moduleType.getModulePath();
  const std::string& memberName = assign.getMemberName();

  SymbolMatch match = ctx_.findSymbolInModule(modPath, memberName);
  if (!match) {
    logAndThrowError("Unknown member '" + memberName + "' in module '" +
                         sun::semantic_analysis::displayModulePath(modPath) +
                         "'",
                     assign.getLocation());
  }
  if (match.kind != SymbolKind::Variable || !match.variableInfo) {
    logAndThrowError(
        "Cannot assign to '" + match.display() + "': it is not a variable",
        assign.getLocation());
  }

  const VariableInfo& target = *match.variableInfo;
  // display() names the declaring module without any library-hash scope
  std::string full = target.qualifiedName.display();
  sema_.expressions().checkVariableWrite(target, full, assign.getLocation());

  // The declaration's own qualified name is the symbol codegen emitted the
  // global under, so that is what the write is pointed at
  ctx_.expressionFacts().setName(assign, target.qualifiedName);
  ctx_.expressionFacts().setTarget(assign, target.declarationId);

  TypePtr expectedType = unwrapRef(target.type);
  sema_.analyzeExpr(const_cast<ExprAST&>(*assign.getValue()), expectedType);
  sema_.expressions().checkMoveSource(*assign.getValue(), assign.getLocation());

  TypePtr rhsType = ctx_.expressionFacts().get(*(assign.getValue()));
  if (!sema_.expressions().coerceAssignmentValue(
          const_cast<ExprAST&>(*assign.getValue()), expectedType)) {
    logAndThrowError("Cannot assign value of type '" +
                         rhsType->toDisplayString() + "' to '" + full +
                         "' of type '" + expectedType->toDisplayString() + "'",
                     assign.getLocation());
  }
  sema_.analysisResult().recordStore(assign, *assign.getValue(),
                                     target.declarationId);
}

bool BodyAnalyzer::tryAnalyzeStatement(ExprAST& expr, TypePtr expectedType) {
  switch (expr.getType()) {
    case ASTNodeType::THROW:
      analyzeThrow(static_cast<sun::ast::ThrowAST&>(expr));
      break;
    case ASTNodeType::TRY_CATCH:
      analyzeTryCatch(static_cast<sun::ast::TryCatchAST&>(expr));
      break;
    case ASTNodeType::VARIABLE_ASSIGNMENT:
      analyzeVariableAssignment(
          static_cast<sun::ast::VariableAssignmentAST&>(expr));
      break;

    case ASTNodeType::COMPOUND_ASSIGNMENT:
      analyzeCompoundAssignment(
          static_cast<sun::ast::CompoundAssignmentAST&>(expr));
      break;

    case ASTNodeType::BLOCK: {
      auto& block = static_cast<BlockExprAST&>(expr);
      ctx_.createAndEnterScope();
      analyzeBlock(block);
      ctx_.expressionFacts().setExpressionType(
          expr, preparedBlockType(ctx_.expressionFacts(), block));
      ctx_.exitScope();
      break;
    }

    case ASTNodeType::IF:
      analyzeIfExpr(static_cast<sun::ast::IfExprAST&>(expr));
      break;

    case ASTNodeType::MATCH:
      analyzeMatchExpr(static_cast<sun::ast::MatchExprAST&>(expr),
                       expectedType);
      break;

    case ASTNodeType::FOR_LOOP:
      analyzeForLoop(static_cast<sun::ast::ForExprAST&>(expr));
      break;

    case ASTNodeType::FOR_IN_LOOP:
      analyzeForInLoop(static_cast<sun::ast::ForInExprAST&>(expr));
      break;

    case ASTNodeType::WHILE_LOOP: {
      auto& whileExpr = static_cast<sun::ast::WhileExprAST&>(expr);
      sema_.analyzeExpr(const_cast<ExprAST&>(*whileExpr.getCondition()));
      checkConditionType(ctx_.expressionFacts(), *whileExpr.getCondition());

      sema_.analyzeExpr(const_cast<ExprAST&>(*whileExpr.getBody()));
      sema_.analysisResult().recordLoopConstruction(
          whileExpr, whileExpr.getCondition(), *whileExpr.getBody());
      ctx_.expressionFacts().setExpressionType(
          expr,
          Types::Float64());  // while loops return 0.0
      break;
    }

    case ASTNodeType::INDEXED_ASSIGNMENT:
      analyzeIndexedAssignment(
          static_cast<sun::ast::IndexedAssignmentAST&>(expr));
      break;

    case ASTNodeType::RETURN:
      analyzeReturnExpr(static_cast<sun::ast::ReturnExprAST&>(expr));
      break;

    case ASTNodeType::MEMBER_ASSIGNMENT:
      analyzeMemberAssignment(static_cast<MemberAssignmentAST&>(expr));
      break;

    case ASTNodeType::UNSAFE_BLOCK:
      analyzeUnsafeBlock(static_cast<sun::ast::UnsafeBlockAST&>(expr));
      break;

    case ASTNodeType::BREAK_STMT:
    case ASTNodeType::CONTINUE_STMT:
      // Neither yields a value, but a block that ends in one still needs a
      // prepared type when it sits in a match arm or another value position
      ctx_.expressionFacts().setExpressionType(expr, Types::Void());
      sema_.analysisResult().recordLoopExit(
          expr, expr.getType() == ASTNodeType::CONTINUE_STMT);
      break;

    default:
      return false;
  }
  return true;
}

// Resolves the type named by an `_is<T>(x)` guard so the then-branch can
// treat x as a T. Works for interfaces, classes and primitives.
std::optional<std::pair<std::string, TypePtr>> BodyAnalyzer::extractTypeGuard(
    const ExprAST& cond) {
  auto guard = matchIsGuard(cond);
  if (!guard) {
    return std::nullopt;
  }
  const std::string& varName = guard->variable;
  const std::string& typeName = guard->typeName;

  // Check if it's an interface
  auto interfaceType = ctx_.lookupInterface(typeName);
  if (interfaceType) {
    return std::make_pair(varName, interfaceType);
  }

  // Check if it's a class
  auto classType = ctx_.lookupClass(typeName);
  if (classType) {
    return std::make_pair(varName, classType);
  }

  // Check if it's a primitive type
  TypePtr primType = sun::types::Types::fromString(typeName);
  if (primType) {
    return std::make_pair(varName, primType);
  }

  return std::nullopt;
}

}  // namespace sun::semantic_analysis
