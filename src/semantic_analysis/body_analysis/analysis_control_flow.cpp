/** Checks analysis control flow within the semantic session. */
#include <memory>

#include "ast/ast_common.h"
#include "ast/expr_ast.h"
#include "ast/for_expr_ast.h"
#include "ast/for_in_expr_ast.h"
#include "ast/if_expr_ast.h"
#include "ast/match_expr_ast.h"
#include "ast/return_expr_ast.h"
#include "ast/unsafe_block_ast.h"
#include "semantic_analysis/body_analysis/body_analyzer.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/error.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/interface_type.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

using sun::types::ClassType;
using sun::types::TypePtr;
using sun::types::Types;

using sun::ast::ExprAST;
using sun::support::logAndThrowError;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

using sun::types::unwrapRef;

void BodyAnalyzer::analyzeIfExpr(sun::ast::IfExprAST& ifExpr) {
  sema_.analyzeExpr(*ifExpr.getCond());
  checkConditionType(ctx_.expressionFacts(), *ifExpr.getCond());

  // Check for type guard pattern: _is<T>(var)
  auto typeGuard = extractTypeGuard(*ifExpr.getCond());
  // Lowering may unwrap single-statement bodies; each branch still owns a
  // scope.
  ctx_.enterScope();
  if (typeGuard) {
    // Apply type narrowing in the then-block
    ctx_.narrowVariable(typeGuard->first, typeGuard->second);
  }
  sema_.analyzeExpr(*ifExpr.getThen());
  ctx_.exitScope();

  if (ifExpr.getElse()) {
    ctx_.enterScope();
    sema_.analyzeExpr(*ifExpr.getElse());
    ctx_.exitScope();
  }

  ctx_.expressionFacts().setExpressionType(ifExpr, Types::Void());
  sema_.builder().constructBranch(ifExpr, *ifExpr.getCond(), *ifExpr.getThen(),
                                  ifExpr.getElse());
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
    sema_.builder().constructMatch(matchExpr, resultType);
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

      sema_.builder().constructTypedPattern(arm, discType, bindingType);
      ctx_.enterScope();
      if (!binding.isWildcard) {
        ctx_.currentScope().declareVariable(
            binding.name, bindingType, false, false,
            ctx_.declarationRegistry()
                .getDeclarationIdentity(binding.declaration)
                .id);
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
  sema_.builder().constructMatch(matchExpr, resultType);
  checkOwnedMatchCoverage(ctx_.expressionFacts(), matchExpr, discType);
  checkOwnedMatchArmTypes(ctx_.expressionFacts(), matchExpr);
}

void BodyAnalyzer::analyzeForLoop(sun::ast::ForExprAST& forExpr) {
  // Create scope for loop variables (init may declare variables)
  ctx_.enterScope();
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
  sema_.builder().beginLoopConstruction();
  sema_.analyzeExpr(const_cast<ExprAST&>(*forExpr.getBody()));
  ctx_.exitScope();
  ctx_.expressionFacts().setExpressionType(
      forExpr,
      Types::Float64());  // for loops return 0.0
  sema_.builder().finishLoopConstruction(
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
    const auto& specialization =
        declarations.getSourceDeclaration(interfaceId).specialization;
    const auto& source = declarations.getDeclarationRecord(
        specialization ? specialization->source : interfaceId);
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
  sema_.builder().beginIterationConstruction(forInExpr, loopVarType);
  ctx_.enterScope();
  ctx_.currentScope().declareVariable(
      forInExpr.getLoopVar(), loopVarType,
      /*isParam=*/false, forInExpr.isConst(),
      ctx_.declarationRegistry().getDeclarationId(forInExpr));
  sema_.analyzeExpr(const_cast<ExprAST&>(*forInExpr.getBody()));
  ctx_.exitScope();

  ctx_.expressionFacts().setExpressionType(
      forInExpr,
      Types::Float64());  // for-in loops return 0.0
  sema_.builder().finishIterationConstruction(forInExpr, selectedFactory,
                                              *nextMethod);
}

void BodyAnalyzer::analyzeUnsafeBlock(sun::ast::UnsafeBlockAST& unsafeBlock) {
  // Track that we're inside an unsafe block
  ctx_.enterUnsafeBlock();

  // Unsafe blocks have the same lexical visibility as ordinary blocks.
  ctx_.enterScope();
  sema_.bodies().analyzeBlock(unsafeBlock.getBody());
  ctx_.exitScope();

  // Exit unsafe block tracking
  ctx_.exitUnsafeBlock();

  sema_.builder().constructUnsafe(unsafeBlock);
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
  sema_.builder().constructReturn(returnExpr, declaredReturn);
}

}  // namespace sun::semantic_analysis
