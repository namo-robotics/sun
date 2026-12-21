/** Checks analysis expressions within the semantic session. */
#include <algorithm>
#include <utility>
#include <variant>

#include "ast/array_literal_ast.h"
#include "ast/ast_common.h"
#include "ast/binary_expr_ast.h"
#include "ast/expr_ast.h"
#include "ast/index_ast.h"
#include "ast/member_access_ast.h"
#include "ast/number_expr_ast.h"
#include "ast/qualified_name_ast.h"
#include "ast/unary_expr_ast.h"
#include "ast/variable_reference_ast.h"
#include "parsing/lexer.h"
#include "semantic_analysis/constants/constant_evaluator.h"
#include "semantic_analysis/constants/constant_value.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_analysis/expression_analyzer.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/inference_result.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/type_analysis/type_checking.h"
#include "semantic_analysis/type_analysis/type_inferer.h"
#include "semantic_analysis/type_analysis/type_rules.h"
#include "support/error.h"
#include "types/class_type.h"
#include "types/function_type.h"
#include "types/module_type.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

using sun::types::TypePtr;
using sun::types::Types;

using sun::ast::ExprAST;
using sun::parsing::TokenKind;
using sun::support::logAndThrowError;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
using sun::types::ClassType;

using sun::semantic_analysis::type_analysis::checkCharOperands;
using sun::types::unwrapRef;

bool ExpressionAnalyzer::coerceAssignmentValue(ExprAST& value,
                                               const TypePtr& target) {
  const auto source = ctx_.expressionFacts().get(value);
  return !source || !target || type_analysis::isAssignableTo(source, target) ||
         coerceIntegerLiteral(&value, target, false);
}

bool ExpressionAnalyzer::coerceIntegerLiteral(ExprAST* expression,
                                              TypePtr targetType,
                                              bool throwOnFail) {
  if (!type_analysis::tryCoerceIntegerLiteral(
          ctx_.expressionFacts(), expression, targetType, throwOnFail)) {
    return false;
  }
  sema_.builder().constructLiteral(
      static_cast<const sun::ast::NumberExprAST&>(*expression), targetType);
  return true;
}

void ExpressionAnalyzer::coerceBinaryLiteralOperands(
    const sun::ast::BinaryExprAST& binExpr, const TypePtr& expectedType) {
  // Returns true if the literal took the target type
  auto coerceNumericLiteral = [this](const ExprAST* literal,
                                     const TypePtr& targetType) {
    auto target = unwrapRef(targetType);
    if (!literal || !target || !target->isPrimitive()) {
      return false;
    }
    auto* expr = const_cast<ExprAST*>(literal);

    const auto& num = static_cast<const sun::ast::NumberExprAST&>(*literal);
    if (num.isInteger()) {
      if (!target->isIntegral()) {
        return false;
      }
      return coerceIntegerLiteral(expr, target, /*throwOnFail=*/false);
    }
    if (!target->isFloatingPoint()) {
      return false;
    }
    ctx_.expressionFacts().setExpressionType(*(expr), target);
    sema_.builder().constructLiteral(num, target);
    return true;
  };

  const ExprAST* lhs = binExpr.getLHS();
  const ExprAST* rhs = binExpr.getRHS();
  if (!lhs || !rhs) {
    return;
  }

  // A suffixed literal (21u8) is a typed operand, not a followable literal
  auto isUntypedLiteral = [](const ExprAST* e) {
    return e->getType() == sun::ast::ASTNodeType::NUMBER &&
           !static_cast<const sun::ast::NumberExprAST&>(*e).hasSuffix();
  };
  bool lhsIsLiteral = isUntypedLiteral(lhs);
  bool rhsIsLiteral = isUntypedLiteral(rhs);
  if (!lhsIsLiteral && !rhsIsLiteral) {
    return;
  }

  // A comparison's expected type describes its bool result, not its operands
  TokenKind op = binExpr.getOp().kind;
  auto expected = unwrapRef(expectedType);
  const bool comparison =
      op == TokenKind::LESS || op == TokenKind::GREATER ||
      op == TokenKind::LESS_EQUAL || op == TokenKind::GREATER_EQUAL ||
      op == TokenKind::EQUAL_EQUAL || op == TokenKind::NOT_EQUAL;
  if (!comparison && expected && expected->isNumeric()) {
    bool coerced = false;
    if (lhsIsLiteral) {
      coerced = coerceNumericLiteral(lhs, expected) || coerced;
    }
    if (rhsIsLiteral) {
      coerced = coerceNumericLiteral(rhs, expected) || coerced;
    }
    // The context type wins; adapting to the other operand would undo it
    if (coerced) {
      return;
    }
  }

  if (lhsIsLiteral && rhsIsLiteral) {
    return;  // no typed operand to follow
  }
  if (rhsIsLiteral) {
    coerceNumericLiteral(rhs, ctx_.expressionFacts().get(*(lhs)));
    return;
  }
  // A shift produces the left operand's type, so the shift amount must not
  // drag the result down to its own type.
  if (op == TokenKind::LEFT_SHIFT || op == TokenKind::RIGHT_SHIFT) {
    return;
  }
  coerceNumericLiteral(lhs, ctx_.expressionFacts().get(*(rhs)));
}

void ExpressionAnalyzer::analyzeNumberLiteral(ExprAST& expr,
                                              TypePtr expectedType) {
  // A suffixed literal (21u8, 1.5f32) is already typed: it ignores the
  // expected type, and an integer value that does not fit its suffix is an
  // error here. Floats skip the range check — rounding is inherent to them.
  const auto& num = static_cast<const sun::ast::NumberExprAST&>(expr);
  if (num.hasSuffix()) {
    TypePtr suffixType = Types::fromString(num.getSuffix());
    if (num.isInteger()) {
      coerceIntegerLiteral(&expr, suffixType, /*throwOnFail=*/true);
    } else {
      ctx_.expressionFacts().setExpressionType(expr, suffixType);
      sema_.builder().constructLiteral(num, suffixType);
    }
    return;
  }

  // If we have an expected type, try to use it for integer literals
  if (expectedType && expectedType->isPrimitive()) {
    if (coerceIntegerLiteral(&expr, expectedType, false)) {
      return;
    }
  }
  auto inferredType = requireInferredType(
      sun::semantic_analysis::type_analysis::TypeInferer::number(
          num.isInteger(), num.isInteger() ? num.getMagnitude() : 0,
          num.isInteger() && num.isNegative()),
      expr.getLocation(), "Cannot determine numeric literal type");
  ctx_.expressionFacts().setExpressionType(expr, inferredType);
  if (num.isInteger() && num.isNegative()) {
    // A negative magnitude beyond the signed range cannot default to u64.
    coerceIntegerLiteral(&expr, inferredType,
                         /*throwOnFail=*/true);
  }
  sema_.builder().constructLiteral(num, inferredType);
}

void ExpressionAnalyzer::analyzeArrayLiteral(sun::ast::ArrayLiteralAST& arrLit,
                                             TypePtr expectedType) {
  // Analyze each element; a compound element moves into the literal
  for (const auto& elem : arrLit.getElements()) {
    sema_.analyzeExpr(const_cast<ExprAST&>(*elem));
    checkMoveSource(*elem, arrLit.getLocation());
  }
  const auto selected = type_analysis::resolveArrayLiteralType(
      ctx_.expressionFacts(), arrLit, expectedType);
  sema_.builder().constructValue(arrLit, selected);
}

void ExpressionAnalyzer::analyzeIndexExpr(sun::ast::IndexAST& arrIdx) {
  // Analyze the target expression
  sema_.analyzeExpr(const_cast<ExprAST&>(*arrIdx.getTarget()));
  // Analyze each index/slice expression and set slice type
  for (const auto& idx : arrIdx.getIndices()) {
    if (idx->hasStart()) {
      sema_.analyzeExpr(const_cast<ExprAST&>(*idx->getStart()));
    }
    if (idx->hasEnd()) {
      sema_.analyzeExpr(const_cast<ExprAST&>(*idx->getEnd()));
    }
    // Each SliceExprAST resolves to the slice type
    ctx_.expressionFacts().setExpressionType(*idx, Types::Slice());
  }
  // `c[i]` on a class calls __index__ / __slice__, a method like any
  // other: it needs a mutable receiver unless declared const, and a
  // `ref T` result seen through a constant receiver is `const ref T`
  bool receiverImmutable = false;
  TypePtr targetType =
      unwrapRef(ctx_.expressionFacts().get(*(arrIdx.getTarget())));
  if (targetType && targetType->isClass()) {
    const auto* classType =
        static_cast<const sun::types::ClassType*>(targetType.get());
    const char* opName = arrIdx.hasSlices() ? "__slice__" : "__index__";
    if (const auto* method = classType->getMethod(opName)) {
      checkUnsafeCall(method->isUnsafe, opName, arrIdx.getLocation());
      receiverImmutable =
          checkMethodReceiver(*arrIdx.getTarget(), opName, method->isConst,
                              /*isConstructor=*/false, arrIdx.getLocation());
    }
  }
  // Set resolved type (element type of the array)
  TypePtr resultType;
  const sun::types::ClassMethod* selectedGetter = nullptr;
  if (targetType && targetType->isClass()) {
    const auto& cls = static_cast<const ClassType&>(*targetType);
    const char* methodName = arrIdx.hasSlices() ? "__slice__" : "__index__";
    const auto* method =
        ctx_.accessibleMethod(cls, methodName, arrIdx.getLocation());
    if (!method) {
      logAndThrowError(
          "Class " + cls.getDisplayName() + " does not implement " +
              methodName +
              (arrIdx.hasSlices() ? " for slicing" : " for indexing"),
          arrIdx.getLocation());
    }
    selectedGetter = method;
    ctx_.expressionFacts().setTarget(arrIdx, method->declarationId);
    resultType = method->returnType;
  } else {
    auto result = sun::semantic_analysis::type_analysis::TypeInferer::index(
        targetType, arrIdx.getIndices().size());
    const auto* failure =
        std::get_if<sun::semantic_analysis::type_analysis::InferenceFailure>(
            &result);
    bool wrongDimensions =
        failure && failure->kind == sun::semantic_analysis::type_analysis::
                                        InferenceFailure::Kind::IndexDimensions;
    resultType = requireInferredType(
        std::move(result), arrIdx.getLocation(),
        wrongDimensions ? "Array index count does not match dimensions"
                        : "Cannot index non-array type");
  }
  if (receiverImmutable) {
    resultType = sema_.typeResolver().createConstView(resultType);
  }
  ctx_.expressionFacts().setExpressionType(arrIdx, resultType);
  if (selectedGetter) {
    sema_.builder().constructClassIndex(arrIdx, *selectedGetter, resultType);
  } else {
    sema_.builder().constructIndex(arrIdx, resultType);
  }
}

void ExpressionAnalyzer::analyzeSliceExpr(ExprAST& expr) {
  // SliceExprAST can appear standalone in some contexts
  auto& sliceExpr = static_cast<sun::ast::SliceExprAST&>(expr);
  if (sliceExpr.hasStart()) {
    sema_.analyzeExpr(const_cast<ExprAST&>(*sliceExpr.getStart()));
  }
  if (sliceExpr.hasEnd()) {
    sema_.analyzeExpr(const_cast<ExprAST&>(*sliceExpr.getEnd()));
  }
  ctx_.expressionFacts().setExpressionType(expr, Types::Slice());
}

void ExpressionAnalyzer::checkNumericOperands(
    const ExprAST& lhs, const ExprAST& rhs, TokenKind op,
    const sun::support::SourceLocation& location) {
  auto left = unwrapRef(ctx_.expressionFacts().get(lhs));
  auto right = unwrapRef(ctx_.expressionFacts().get(rhs));
  if (!left || !right) {
    return;
  }
  if ((left->isIntegral() || left->isBool()) && right->isFloatingPoint()) {
    logAndThrowError(
        "Type mismatch in binary operation: cannot mix integer and float",
        location);
  }
  if (left->isFloatingPoint() && (right->isIntegral() || right->isBool())) {
    logAndThrowError(
        "Type mismatch in binary operation: cannot mix float and integer",
        location);
  }
  if (!left->isFloatingPoint() || !right->isFloatingPoint()) {
    return;
  }
  switch (op) {
    case TokenKind::PERCENT:
      logAndThrowError("Modulo operator (%) requires integer operands",
                       location);
    case TokenKind::AMPERSAND:
      logAndThrowError("Bitwise AND operator (&) requires integer operands",
                       location);
    case TokenKind::PIPE:
      logAndThrowError("Bitwise OR operator (|) requires integer operands",
                       location);
    case TokenKind::CARET:
      logAndThrowError("Bitwise XOR operator (^) requires integer operands",
                       location);
    case TokenKind::LEFT_SHIFT:
      logAndThrowError("Left shift operator (<<) requires integer operands",
                       location);
    case TokenKind::RIGHT_SHIFT:
      logAndThrowError("Right shift operator (>>) requires integer operands",
                       location);
    default:
      break;
  }
}

void ExpressionAnalyzer::checkIntegerDivision(
    const ExprAST& lhs, const ExprAST& rhs, TokenKind op,
    const sun::support::SourceLocation& location) {
  if (op != TokenKind::SLASH && op != TokenKind::PERCENT &&
      op != TokenKind::SLASH_ASSIGN && op != TokenKind::PERCENT_ASSIGN) {
    return;
  }
  auto leftType = unwrapRef(ctx_.expressionFacts().get(lhs));
  auto rightType = unwrapRef(ctx_.expressionFacts().get(rhs));
  if (!leftType || !rightType || !leftType->isIntegral() ||
      !rightType->isIntegral()) {
    return;
  }
  constants::ConstantEvaluator evaluator(ctx_.state().declarationRegistry,
                                         ctx_.expressionFacts(),
                                         ctx_.state().prototypes);
  auto divisor = evaluator.evaluateExpression(rhs);
  if (!divisor || !divisor->isInteger()) {
    return;
  }
  unsigned width = std::max(*constants::getIntegerBitWidth(*leftType),
                            *constants::getIntegerBitWidth(*rightType));
  auto bits = rightType->isUnsigned()
                  ? divisor->getInteger().zextOrTrunc(width)
                  : divisor->getInteger().sextOrTrunc(width);
  bool invalid = bits.isZero();
  if (!invalid && !leftType->isUnsigned() && bits.isAllOnes()) {
    auto dividend = evaluator.evaluateExpression(lhs);
    invalid = dividend && dividend->isInteger() &&
              dividend->getInteger().sextOrTrunc(width).isMinSignedValue();
  }
  if (invalid) {
    logAndThrowError(
        "Invalid integer division or remainder; use std.checked_div or "
        "std.checked_rem to handle failure",
        location);
  }
}

void ExpressionAnalyzer::analyzeBinaryExpr(sun::ast::BinaryExprAST& binExpr,
                                           TypePtr expectedType) {
  sema_.analyzeExpr(const_cast<ExprAST&>(*binExpr.getLHS()));
  auto leftType = unwrapRef(ctx_.expressionFacts().get(*(binExpr.getLHS())));
  if (leftType && leftType->isClass() &&
      (binExpr.getOp().kind == TokenKind::PLUS ||
       binExpr.getOp().kind == TokenKind::STAR)) {
    binExpr.lowerToMethod(
        binExpr.getOp().kind == TokenKind::PLUS ? "__add__" : "__multiply__");
    sema_.calls().analyzeCall(binExpr, expectedType, true);
    return;
  }
  sema_.analyzeExpr(const_cast<ExprAST&>(*binExpr.getRHS()));

  const auto rightType =
      unwrapRef(ctx_.expressionFacts().get(*(binExpr.getRHS())));
  if ((leftType && leftType->isVoid()) || (rightType && rightType->isVoid())) {
    logAndThrowError(
        "Type mismatch in binary operation: incompatible operand types",
        binExpr.getLocation());
  }

  // Payload enums have no structural equality; match is the eliminator
  TokenKind binOp = binExpr.getOp().kind;
  if (binOp == TokenKind::EQUAL_EQUAL || binOp == TokenKind::NOT_EQUAL) {
    for (const ExprAST* side : {binExpr.getLHS(), binExpr.getRHS()}) {
      TypePtr sideType = unwrapRef(ctx_.expressionFacts().get(*(side)));
      if (sideType && sideType->isEnum() &&
          static_cast<sun::types::EnumType*>(sideType.get())->hasPayload()) {
        logAndThrowError("Cannot compare enum '" +
                             static_cast<sun::types::EnumType*>(sideType.get())
                                 ->getDisplayName() +
                             "' with '==' ; use match to inspect payload enums",
                         binExpr.getLocation());
      }
    }
  }
  checkCharOperands(ctx_.expressionFacts(), binExpr);
  coerceBinaryLiteralOperands(binExpr, expectedType);
  if (binOp != TokenKind::AND && binOp != TokenKind::OR) {
    checkNumericOperands(*binExpr.getLHS(), *binExpr.getRHS(), binOp,
                         binExpr.getLocation());
  }
  checkIntegerDivision(*binExpr.getLHS(), *binExpr.getRHS(), binOp,
                       binExpr.getLocation());
  bool comparison =
      binOp == TokenKind::LESS || binOp == TokenKind::GREATER ||
      binOp == TokenKind::LESS_EQUAL || binOp == TokenKind::GREATER_EQUAL ||
      binOp == TokenKind::EQUAL_EQUAL || binOp == TokenKind::NOT_EQUAL;
  auto resultType =
      comparison
          ? Types::Bool()
          : requireInferredType(
                sun::semantic_analysis::type_analysis::TypeInferer::numeric(
                    requireResolvedType(ctx_.expressionFacts(),
                                        *binExpr.getLHS()),
                    requireResolvedType(ctx_.expressionFacts(),
                                        *binExpr.getRHS())),
                binExpr.getLocation(), "Cannot determine binary operand types");
  ctx_.expressionFacts().setExpressionType(binExpr, resultType);
  sema_.builder().constructValue(
      binExpr, resultType,
      requireResolvedType(ctx_.expressionFacts(), *binExpr.getLHS())
          ->isUnsigned());
}

void ExpressionAnalyzer::analyzeUnaryExpr(sun::ast::UnaryExprAST& unaryExpr) {
  sema_.analyzeExpr(const_cast<ExprAST&>(*unaryExpr.getOperand()));

  TokenKind op = unaryExpr.getOp().kind;
  auto operandType = sun::types::unwrapRef(
      requireResolvedType(ctx_.expressionFacts(), *unaryExpr.getOperand()));

  // Unresolved generic operands are validated again at instantiation
  if (operandType && !operandType->isTypeParameter()) {
    const std::string name = operandType->toDisplayString();
    switch (op) {
      case TokenKind::NOT:
        if (!operandType->isBool()) {
          logAndThrowError("'not' requires a bool operand, got '" + name + "'",
                           unaryExpr.getLocation());
        }
        break;
      case TokenKind::TILDE:
        if (!operandType->isIntegral()) {
          logAndThrowError(
              "Bitwise NOT (~) requires an integer operand, got '" + name + "'",
              unaryExpr.getLocation());
        }
        break;
      case TokenKind::MINUS:
        if (!operandType->isNumeric()) {
          logAndThrowError(
              "Unary minus requires a numeric operand, got '" + name + "'",
              unaryExpr.getLocation());
        }
        if (operandType->isUnsigned()) {
          logAndThrowError(
              "Cannot negate a value of unsigned type '" + name + "'",
              unaryExpr.getLocation());
        }
        break;
      default:
        break;
    }
  }

  ctx_.expressionFacts().setExpressionType(
      unaryExpr,
      requireInferredType(
          sun::semantic_analysis::type_analysis::TypeInferer::unary(
              operandType, op == TokenKind::NOT),
          unaryExpr.getLocation(), "Cannot determine unary operand type"));
  sema_.builder().constructValue(unaryExpr);
}

void ExpressionAnalyzer::analyzeMemberAccess(
    sun::ast::MemberAccessAST& memberAccess, TypePtr expectedType) {
  // Check for enum variant access: EnumName.VariantName
  // Don't try to analyze the "object" if it's an enum type name
  if (sema_.enums().tryAnalyzeGenericEnumUnitVariant(memberAccess,
                                                     expectedType)) {
    return;
  }
  bool isEnumAccess = false;
  if (memberAccess.getObject()->getType() ==
      sun::ast::ASTNodeType::VARIABLE_REFERENCE) {
    const auto& varRef = static_cast<const sun::ast::VariableReferenceAST&>(
        *memberAccess.getObject());
    if (auto enumType = ctx_.lookupEnum(varRef.getName())) {
      ctx_.expressionFacts().setExpressionType(
          const_cast<ExprAST&>(*memberAccess.getObject()), enumType);
      isEnumAccess = true;
    } else if (sema_.enums().tryAnalyzeGenericEnumUnitVariant(memberAccess,
                                                              expectedType)) {
      // Generic enum unit variant (Option.None): resolved from expected
      // type in EnumAnalyzer
      return;
    }
  }

  if (!isEnumAccess) {
    // Analyze the object expression (only if not enum access)
    sema_.analyzeExpr(const_cast<ExprAST&>(*memberAccess.getObject()));
  }

  // A module-qualified function name can denote an overload set. Select the
  // member from the expected function-pointer signature before ordinary type
  // inference falls back to the first overload.
  TypePtr objectType = ctx_.expressionFacts().get(*(memberAccess.getObject()));
  if (objectType && objectType->isModule() &&
      analyzeModuleMemberValue(
          memberAccess, static_cast<const sun::types::ModuleType&>(*objectType),
          expectedType)) {
    return;
  }

  ctx_.expressionFacts().setExpressionType(memberAccess,
                                           resolveMemberType(memberAccess));
  // A method in value position becomes a bound method reference with
  // lambda type (call-position callees don't route through this case).
  maybeResolveBoundMethodRef(memberAccess, expectedType);
}

bool ExpressionAnalyzer::analyzeModuleMemberValue(
    sun::ast::MemberAccessAST& memberAccess,
    const sun::types::ModuleType& module, const TypePtr& expectedType) {
  const auto* moduleType = &module;
  sema_.declarations().ensureModuleGlobalAnalyzed(moduleType->getModulePath(),
                                                  memberAccess.getMemberName());
  SymbolMatch variableMatch = ctx_.findSymbolInModule(
      moduleType->getModulePath(), memberAccess.getMemberName(),
      SymbolKind::Variable);
  if (variableMatch && variableMatch.variableInfo) {
    checkExternVariableAccessAllowed(*variableMatch.variableInfo,
                                     variableMatch.display(),
                                     memberAccess.getLocation());
    ctx_.expressionFacts().setName(memberAccess,
                                   variableMatch.variableInfo->qualifiedName);
    ctx_.expressionFacts().setTarget(memberAccess,
                                     variableMatch.variableInfo->declarationId);
    sema_.builder().constructRead(memberAccess,
                                  variableMatch.variableInfo->declarationId);
  }
  if (!expectedType || !expectedType->isFunction()) {
    return false;
  }
  const auto* expectedFunction =
      static_cast<const sun::types::FunctionType*>(expectedType.get());
  SymbolMatch match = ctx_.findSymbolInModule(
      moduleType->getModulePath(), memberAccess.getMemberName(),
      SymbolKind::Function, &expectedFunction->getParamTypes());
  if (match && match.functionInfo) {
    TypePtr candidate = Types::Function(
        match.functionInfo->returnType, match.functionInfo->paramTypes,
        match.functionInfo->canThrow, match.functionInfo->isCExtern);
    if (sun::semantic_analysis::type_analysis::isAssignableTo(candidate,
                                                              expectedType)) {
      ctx_.expressionFacts().setName(memberAccess,
                                     match.functionInfo->qualifiedName);
      ctx_.expressionFacts().setTarget(memberAccess,
                                       match.functionInfo->declarationId);
      sema_.builder().constructRead(memberAccess,
                                    match.functionInfo->declarationId);
      ctx_.expressionFacts().setExpressionType(memberAccess, candidate);
      return true;
    }
  }
  auto generic = ctx_.findSymbolInModule(moduleType->getModulePath(),
                                         memberAccess.getMemberName(),
                                         SymbolKind::GenericFunction);
  if (generic.genericFunctionInfo &&
      !generic.genericFunctionInfo->intrinsicPrototype) {
    ctx_.expressionFacts().setName(
        memberAccess,
        sema_.calls().resolveGenericFunctionValue(
            memberAccess, *generic.genericFunctionInfo, *expectedFunction));
    return true;
  }
  logAndThrowError("No overload of '" + memberAccess.getMemberName() +
                       "' matches expected type '" +
                       expectedType->toDisplayString() + "'",
                   memberAccess.getLocation());
}

void ExpressionAnalyzer::analyzeQualifiedName(
    sun::ast::QualifiedNameAST& qualName) {
  std::string fullName = qualName.getFullName();

  if (auto dot = fullName.rfind('.'); dot != std::string::npos) {
    sema_.declarations().ensureModuleGlobalAnalyzed(fullName.substr(0, dot),
                                                    fullName.substr(dot + 1));
  }

  // Look up in namespaced variables first
  VariableInfo* varInfo = ctx_.lookupQualifiedVariable(fullName);
  if (varInfo) {
    checkExternVariableAccessAllowed(*varInfo, fullName,
                                     qualName.getLocation());
    ctx_.expressionFacts().setTarget(qualName, varInfo->declarationId);
    ctx_.expressionFacts().setExpressionType(qualName, varInfo->type);
    return;
  }

  // Look up in namespaced functions - this searches all matching module
  // scopes (including same-named modules in different import scopes)
  sema_.declarations().requireFunctionSignatures(fullName);
  const FunctionInfo* funcInfo = ctx_.lookupQualifiedFunction(fullName);
  if (funcInfo) {
    ctx_.expressionFacts().setTarget(qualName, funcInfo->declarationId);
    ctx_.expressionFacts().setExpressionType(
        qualName, Types::Function(funcInfo->returnType, funcInfo->paramTypes,
                                  funcInfo->canThrow, funcInfo->isCExtern));
    return;
  }

  // Unknown qualified name - default to f64
  ctx_.expressionFacts().setExpressionType(qualName, Types::Float64());
}

}  // namespace sun::semantic_analysis
