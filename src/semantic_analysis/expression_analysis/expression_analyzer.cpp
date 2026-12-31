/** @file Resolves expressions and checks their types, storage, and conversions.
 */
#include "semantic_analysis/expression_analysis/expression_analyzer.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ast/array_literal_ast.h"
#include "ast/ast_common.h"
#include "ast/binary_expr_ast.h"
#include "ast/bool_literal_ast.h"
#include "ast/call_expr_ast.h"
#include "ast/expr_ast.h"
#include "ast/generic_call_ast.h"
#include "ast/index_ast.h"
#include "ast/lambda_ast.h"
#include "ast/member_access_ast.h"
#include "ast/null_literal_ast.h"
#include "ast/number_expr_ast.h"
#include "ast/prototype_ast.h"
#include "ast/qualified_name_ast.h"
#include "ast/string_literal_ast.h"
#include "ast/struct_literal_ast.h"
#include "ast/ternary_expr_ast.h"
#include "ast/unary_expr_ast.h"
#include "ast/variable_reference_ast.h"
#include "parsing/lexer.h"
#include "semantic_analysis/call_analysis/call_analyzer.h"
#include "semantic_analysis/capture.h"
#include "semantic_analysis/class_analysis/packed_layout.h"
#include "semantic_analysis/constants/constant_evaluator.h"
#include "semantic_analysis/constants/constant_value.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declaration_rules.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/inference_result.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/module_path.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/type_analysis/builtin_methods.h"
#include "semantic_analysis/type_analysis/type_checking.h"
#include "semantic_analysis/type_analysis/type_inferer.h"
#include "semantic_analysis/type_analysis/type_rules.h"
#include "semantic_analysis/type_analysis/type_traits.h"
#include "support/error.h"
#include "types/argument_compatibility.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/function_type.h"
#include "types/interface_type.h"
#include "types/lambda_type.h"
#include "types/module_type.h"
#include "types/pointer_types.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_parameter_type.h"
#include "types/type_utils.h"

/** Resolves expressions and checks their types, storage, and conversions. */
namespace sun::semantic_analysis {
using sun::ast::ASTNodeType;
using sun::ast::ExprAST;
using sun::ast::IndexAST;
using sun::ast::MemberAccessAST;
using sun::ast::PrototypeAST;
using sun::ast::TernaryExprAST;
using sun::ast::VariableReferenceAST;
using sun::parsing::TokenKind;
using sun::semantic_analysis::QualifiedName;
using sun::support::logAndThrowError;
using sun::support::SourceLocation;
using sun::types::ClassMethod;
using sun::types::isAssignableTo;
using sun::types::LambdaType;
using sun::types::TypePtr;
using sun::types::Types;

using sun::semantic_analysis::isBorrowableLvalue;

using sun::types::unwrapRef;

// -------------------------------------------------------------------
// Borrow targets
// -------------------------------------------------------------------

void ExpressionAnalyzer::rejectBorrowOfByValueCapture(
    const ExprAST& target, const SourceLocation& loc) {
  if (target.getType() != ASTNodeType::VARIABLE_REFERENCE) {
    return;
  }
  const auto& varRef =
      static_cast<const sun::ast::VariableReferenceAST&>(target);
  const VariableInfo* varInfo = ctx_.lookupVariable(varRef.getName());
  if (!varInfo ||
      varInfo->captureKind != sun::semantic_analysis::CaptureKind::ByValue) {
    return;
  }
  const std::string& name = varRef.getName();
  logAndThrowError(
      "Cannot borrow '" + name +
          "': the lambda captures it by value, so the reference would alias "
          "the closure's private copy, not the original. Capture it with "
          "'[ref " +
          name + "]() => ...' to share the original, or '[const ref " + name +
          "]() => ...' to read it",
      loc);
}

void ExpressionAnalyzer::validateBorrowTarget(const ExprAST& target,
                                              const SourceLocation& loc) {
  if (!isBorrowableLvalue(target)) {
    logAndThrowError(
        "Reference target must be a variable, field, or array element", loc);
  }
  rejectBorrowOfByValueCapture(target, loc);
  if (target.getType() == ASTNodeType::TERNARY) {
    const auto& ternary = static_cast<const TernaryExprAST&>(target);
    validateBorrowTarget(*ternary.getThen(), loc);
    validateBorrowTarget(*ternary.getElse(), loc);
    return;
  }
  if (target.getType() == ASTNodeType::INDEX) {
    const auto& indexExpr = static_cast<const IndexAST&>(target);
    auto baseType = sun::types::unwrapRef(
        ctx_.expressionFacts().get(*(indexExpr.getTarget())));
    if (baseType && baseType->isClass()) {
      logAndThrowError(
          "Cannot create a reference to a class __index__ element - it "
          "has no storage address",
          loc);
    }
    if (indexExpr.hasSlices()) {
      logAndThrowError("Cannot create a reference to a slice", loc);
    }
  }
  checkPackedFieldNotBorrowed(ctx_.expressionFacts(), target, loc);
}

void ExpressionAnalyzer::analyzeStructLiteral(
    sun::ast::StructLiteralAST& literal, const TypePtr& expectedType) {
  if (!expectedType || !expectedType->isClass()) {
    logAndThrowError(
        "A '{ field: value }' literal needs a known class type. Annotate the "
        "target, as in `var x: MyClass = { ... };`.",
        literal.getLocation());
    return;
  }

  auto* classType = static_cast<sun::types::ClassType*>(expectedType.get());

  // A class with its own init is constructed through it; allowing both would
  // give two ways to build one object with different invariants.
  if (const auto* init = classType->getMethod("init");
      init && !init->isSynthesizedConstructor) {
    logAndThrowError("Class '" + classType->getDisplayName() +
                         "' declares an 'init', so construct it with "
                         "'" +
                         classType->getDisplayName() +
                         "(...)' rather than a '{ field: value }' literal.",
                     literal.getLocation());
    return;
  }

  std::vector<const sun::types::ClassField*> selectedFields;
  std::set<std::string> seen;
  for (auto& field : literal.getMutableFields()) {
    const sun::types::ClassField* classField =
        ctx_.accessibleField(*classType, field.name, field.location);
    if (!classField) {
      logAndThrowError("Class '" + classType->getDisplayName() +
                           "' has no field '" + field.name + "'",
                       field.location);
      continue;
    }
    if (!seen.insert(field.name).second) {
      logAndThrowError(
          "Field '" + field.name + "' is initialized more than once",
          field.location);
      continue;
    }

    selectedFields.push_back(classField);
    sema_.analyzeExpr(*field.value, classField->type);
    TypePtr valueType = ctx_.expressionFacts().get(*(field.value));
    checkMoveSource(*field.value, field.location);
    if (valueType && classField->type &&
        !isAssignableTo(valueType, classField->type)) {
      if (!sema_.expressions().coerceIntegerLiteral(field.value.get(),
                                                    classField->type, false)) {
        logAndThrowError(
            "Cannot initialize field '" + field.name + "' of type '" +
                classField->type->toDisplayString() +
                "' with a value of type '" + valueType->toDisplayString() + "'",
            field.location);
      }
    }
  }

  // Every field must be named. A field left out would silently be zero, which
  // is exactly the class of bug this syntax exists to prevent.
  std::string missing;
  for (const auto& classField : classType->getFields()) {
    if (seen.count(classField.name)) {
      continue;
    }
    if (!missing.empty()) {
      missing += ", ";
    }
    missing += classField.name;
  }
  if (!missing.empty()) {
    logAndThrowError("Struct literal for '" + classType->getDisplayName() +
                         "' is missing field(s): " + missing,
                     literal.getLocation());
  }

  ctx_.expressionFacts().setExpressionType(literal, expectedType);
  sema_.analysisResult().recordStructLiteral(literal, expectedType,
                                             selectedFields);
}

void ExpressionAnalyzer::checkExternVariableAccessAllowed(
    const VariableInfo& info, const std::string& displayName,
    const SourceLocation& loc) const {
  if (!info.isCExtern || ctx_.isInUnsafeBlock()) {
    return;
  }
  logAndThrowError(
      "Accessing extern variable '" + displayName +
          "' requires an unsafe block: C-owned storage is outside the borrow "
          "checker's guarantees. Wrap the access in `unsafe { ... }`, or "
          "expose it through a safe Sun wrapper.",
      loc);
}

void ExpressionAnalyzer::maybeResolveBoundMethodRef(
    MemberAccessAST& memberAccess, TypePtr expectedType) {
  TypePtr objectType =
      unwrapRef(ctx_.expressionFacts().get(*(memberAccess.getObject())));
  if (!objectType) {
    return;
  }

  // Unwrap raw_ptr<Class> / static_ptr<Class> (mirrors member resolution)
  if (objectType->isRawPointer()) {
    TypePtr pointee = static_cast<sun::types::RawPointerType*>(objectType.get())
                          ->getPointeeType();
    if (pointee && pointee->isClass()) {
      objectType = pointee;
    }
  } else if (objectType->isStaticPointer()) {
    TypePtr pointee =
        static_cast<sun::types::StaticPointerType*>(objectType.get())
            ->getPointeeType();
    if (pointee && pointee->isClass()) {
      objectType = pointee;
    }
  }

  const std::string& memberName = memberAccess.getMemberName();

  // Interface methods as values are not supported (would need a vtable
  // load at bind time). Only diagnose when a lambda is expected so
  // interface method calls stay untouched.
  if (objectType->isInterface() && expectedType && expectedType->isLambda()) {
    auto* ifaceType = static_cast<sun::types::InterfaceType*>(objectType.get());
    if (ifaceType->getMethod(memberName)) {
      logAndThrowError("Referencing interface method '" + memberName +
                           "' as a value is not supported",
                       memberAccess.getLocation());
    }
    return;
  }

  if (!objectType->isClass()) {
    return;
  }
  const auto* classType =
      static_cast<const sun::types::ClassType*>(objectType.get());
  if (classType->getField(memberName)) {
    return;
  }

  std::vector<const ClassMethod*> overloads;
  for (const auto& m : classType->getMethods()) {
    if (m.name == memberName) {
      overloads.push_back(&m);
    }
  }
  if (overloads.empty()) {
    return;  // not a method (member resolution already checked this)
  }

  const ClassMethod* chosen = nullptr;
  if (overloads.size() == 1) {
    chosen = overloads[0];
  } else if (expectedType && expectedType->isLambda()) {
    // Pick the overload matching the expected lambda signature. A
    // non-throwing method may bind where a throwing lambda is expected.
    const auto* expected = static_cast<const LambdaType*>(expectedType.get());
    std::vector<const ClassMethod*> matches;
    for (const auto* m : overloads) {
      LambdaType candidate(m->returnType, m->paramTypes, m->canThrow);
      if (candidate.equalsIgnoringThrow(*expected) &&
          (expected->canThrow() || !m->canThrow)) {
        matches.push_back(m);
      }
    }
    if (matches.size() == 1) {
      chosen = matches[0];
    }
  }

  if (!chosen) {
    logAndThrowError("Cannot reference overloaded method '" + memberName +
                         "' as a value; add a type annotation or call it with "
                         "arguments",
                     memberAccess.getLocation());
    return;
  }

  if (chosen->isGeneric()) {
    logAndThrowError(
        "Cannot use generic method '" + memberName + "' as a value",
        memberAccess.getLocation());
    return;
  }

  // The bound method will run on this receiver later, so the receiver must
  // allow it now
  checkMethodReceiver(*memberAccess.getObject(), memberName, chosen->isConst,
                      chosen->isConstructor, memberAccess.getLocation());

  auto boundType = Types::Lambda(chosen->returnType, chosen->paramTypes,
                                 chosen->canThrow, chosen->isUnsafe);
  // A bound method holds its receiver by reference, so the value is bound
  // to the frame the receiver lives in - the same escape rules as a lambda
  // with a `[ref ...]` capture list apply to it.
  static_cast<LambdaType*>(boundType.get())->setHasRefCaptures(true);
  sema_.analysisResult().recordBoundMethod(memberAccess, *chosen, boundType);
  ctx_.expressionFacts().setExpressionType(memberAccess, std::move(boundType));
  ctx_.expressionFacts().setTarget(memberAccess, chosen->declarationId);
  ctx_.expressionFacts().setBoundMethod(memberAccess, true);
}

void ExpressionAnalyzer::analyzeExpression(ExprAST& expr,
                                           TypePtr expectedType) {
  switch (expr.getType()) {
    case ASTNodeType::NUMBER:
      analyzeNumberLiteral(expr, expectedType);
      break;

    case ASTNodeType::CHAR_LITERAL: {
      // 'a' is always a char and b'a' is always a u8; neither takes its type
      // from context the way an integer literal does.
      ctx_.expressionFacts().setExpressionType(
          expr, static_cast<const sun::ast::CharLiteralAST&>(expr).isByte()
                    ? Types::UInt8()
                    : Types::Char());
      sema_.analysisResult().recordValue(
          static_cast<const sun::ast::CharLiteralAST&>(expr));
      break;
    }

    case ASTNodeType::STRING_LITERAL: {
      ctx_.expressionFacts().setExpressionType(expr, Types::String());
      sema_.analysisResult().recordValue(
          static_cast<const sun::ast::StringLiteralAST&>(expr));
      break;
    }

    case ASTNodeType::BOOL_LITERAL: {
      ctx_.expressionFacts().setExpressionType(expr, Types::Bool());
      sema_.analysisResult().recordValue(
          static_cast<const sun::ast::BoolLiteralAST&>(expr));
      break;
    }

    case ASTNodeType::NULL_LITERAL: {
      ctx_.expressionFacts().setExpressionType(expr, Types::NullPointer());
      sema_.analysisResult().recordValue(
          static_cast<const sun::ast::NullLiteralAST&>(expr));
      break;
    }

    case ASTNodeType::STRUCT_LITERAL: {
      analyzeStructLiteral(static_cast<sun::ast::StructLiteralAST&>(expr),
                           expectedType);
      break;
    }

    case ASTNodeType::ARRAY_LITERAL:
      analyzeArrayLiteral(static_cast<sun::ast::ArrayLiteralAST&>(expr),
                          expectedType);
      break;

    case ASTNodeType::INDEX:
      analyzeIndexExpr(static_cast<IndexAST&>(expr));
      break;

    case ASTNodeType::SLICE:
      analyzeSliceExpr(expr);
      break;

    case ASTNodeType::VARIABLE_REFERENCE: {
      if (expr.getModuleDeclaration()) {
        ctx_.expressionFacts().setExpressionType(expr,
                                                 resolveModuleReference(expr));
        break;
      }
      auto& varRef = static_cast<sun::ast::VariableReferenceAST&>(expr);
      sema_.declarations().ensureGlobalAnalyzed(varRef.getName());

      // An expected function-pointer type selects one overload without
      // changing ordinary call-site overload resolution.
      if (expectedType && expectedType->isFunction() &&
          !ctx_.lookupVariable(varRef.getName())) {
        sun::semantic_analysis::QualifiedName resolved =
            ctx_.resolveNameWithUsings(varRef.getName());
        const auto overloads = ctx_.getAllFunctions(resolved.baseName);
        std::vector<DeclarationId> matches;
        for (const auto declaration : overloads) {
          const auto candidate = ctx_.readCallable(declaration);
          auto candidateType =
              Types::Function(candidate.returnType, candidate.paramTypes,
                              candidate.canThrow, candidate.isCExtern);
          if (isAssignableTo(candidateType, expectedType)) {
            matches.push_back(declaration);
          }
        }
        if (matches.size() == 1) {
          const auto match = ctx_.readCallable(matches.front());
          ctx_.expressionFacts().setExpressionType(
              expr, Types::Function(match.returnType, match.paramTypes,
                                    match.canThrow, match.isCExtern));
          ctx_.expressionFacts().setName(varRef, match.qualifiedName);
          ctx_.expressionFacts().setTarget(varRef, match.declarationId);
          sema_.analysisResult().recordRead(varRef, match.declarationId);
          break;
        }
        if (matches.empty()) {
          if (const auto generic =
                  ctx_.lookupGenericFunction(resolved.baseName);
              generic && !ctx_.programInterface()
                              .getDeclarationConstruction(generic)
                              .intrinsicPrototype) {
            ctx_.expressionFacts().setName(
                varRef, sema_.calls().resolveGenericFunctionValue(
                            varRef, generic,
                            static_cast<const sun::types::FunctionType&>(
                                *expectedType)));
            break;
          }
        }
        if (!overloads.empty()) {
          logAndThrowError("No overload of '" + varRef.getName() +
                               "' matches expected type '" +
                               expectedType->toDisplayString() + "'",
                           varRef.getLocation());
        }
      }

      ctx_.expressionFacts().setExpressionType(
          expr, resolveVariableReferenceType(varRef));
      sun::semantic_analysis::QualifiedName resolved =
          ctx_.resolveNameWithUsings(varRef.getName());
      ctx_.expressionFacts().setName(varRef, resolved);
      if (const VariableInfo* info = ctx_.lookupVariable(varRef.getName())) {
        ctx_.expressionFacts().setTarget(varRef, info->declarationId);
        checkExternVariableAccessAllowed(*info, resolved.display(),
                                         varRef.getLocation());
        sema_.analysisResult().recordRead(varRef, info->declarationId);
      }
      break;
    }

    case ASTNodeType::LAMBDA:
      analyzeLambdaExpr(static_cast<sun::ast::LambdaAST&>(expr));
      break;

    case ASTNodeType::TERNARY:
      analyzeTernaryExpr(static_cast<TernaryExprAST&>(expr), expectedType);
      break;

    case ASTNodeType::BINARY:
      analyzeBinaryExpr(static_cast<sun::ast::BinaryExprAST&>(expr),
                        expectedType);
      break;

    case ASTNodeType::UNARY:
      analyzeUnaryExpr(static_cast<sun::ast::UnaryExprAST&>(expr));
      break;

    case ASTNodeType::CALL: {
      auto& callExpr = static_cast<sun::ast::CallExprAST&>(expr);
      sema_.calls().analyzeCall(callExpr, expectedType);
      break;
    }

    case ASTNodeType::QUALIFIED_NAME:
      if (expr.getModuleDeclaration()) {
        ctx_.expressionFacts().setExpressionType(expr,
                                                 resolveModuleReference(expr));
      } else {
        analyzeQualifiedName(static_cast<sun::ast::QualifiedNameAST&>(expr));
      }
      break;

    case ASTNodeType::THIS: {
      ctx_.expressionFacts().setExpressionType(
          expr,
          ctx_.getCurrentClass() ? ctx_.getCurrentClass() : Types::Void());
      if (const auto* receiver = ctx_.lookupVariable("this")) {
        sema_.analysisResult().recordRead(expr, receiver->declarationId);
      }
      break;
    }

    case ASTNodeType::MEMBER_ACCESS:
      if (expr.getModuleDeclaration()) {
        ctx_.expressionFacts().setExpressionType(expr,
                                                 resolveModuleReference(expr));
      } else {
        analyzeMemberAccess(static_cast<MemberAccessAST&>(expr), expectedType);
      }
      break;

    case ASTNodeType::GENERIC_CALL:
      sema_.calls().analyzeGenericCall(
          static_cast<sun::ast::GenericCallAST&>(expr));
      break;

    case ASTNodeType::PACK_EXPANSION: {
      // Pack expansion is handled at codegen time
      // Just set the resolved type for now
      ctx_.expressionFacts().setExpressionType(expr, Types::Void());
      break;
    }

    default:
      break;
  }
}

using sun::types::ClassType;

using sun::semantic_analysis::type_analysis::checkCharOperands;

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
  sema_.analysisResult().recordLiteral(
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
    sema_.analysisResult().recordLiteral(num, target);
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
      sema_.analysisResult().recordLiteral(num, suffixType);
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
  sema_.analysisResult().recordLiteral(num, inferredType);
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
  sema_.analysisResult().recordValue(arrLit, selected);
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
    sema_.analysisResult().recordClassIndex(arrIdx, *selectedGetter,
                                            resultType);
  } else {
    sema_.analysisResult().recordIndex(arrIdx, resultType);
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
  constants::ConstantEvaluator evaluator(ctx_);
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
  sema_.analysisResult().recordValue(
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
  sema_.analysisResult().recordValue(unaryExpr);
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
    sema_.analysisResult().recordRead(
        memberAccess, variableMatch.variableInfo->declarationId);
  }
  if (!expectedType || !expectedType->isFunction()) {
    return false;
  }
  const auto* expectedFunction =
      static_cast<const sun::types::FunctionType*>(expectedType.get());
  SymbolMatch match = ctx_.findSymbolInModule(
      moduleType->getModulePath(), memberAccess.getMemberName(),
      SymbolKind::Function, &expectedFunction->getParamTypes());
  if (match && match.function) {
    const auto signature = ctx_.readCallable(match.function);
    TypePtr candidate =
        Types::Function(signature.returnType, signature.paramTypes,
                        signature.canThrow, signature.isCExtern);
    if (sun::semantic_analysis::type_analysis::isAssignableTo(candidate,
                                                              expectedType)) {
      ctx_.expressionFacts().setName(memberAccess, signature.qualifiedName);
      ctx_.expressionFacts().setTarget(memberAccess, match.function);
      sema_.analysisResult().recordRead(memberAccess, match.function);
      ctx_.expressionFacts().setExpressionType(memberAccess, candidate);
      return true;
    }
  }
  auto generic = ctx_.findSymbolInModule(moduleType->getModulePath(),
                                         memberAccess.getMemberName(),
                                         SymbolKind::GenericFunction);
  if (generic.genericFunction &&
      !ctx_.programInterface()
           .getDeclarationConstruction(generic.genericFunction)
           .intrinsicPrototype) {
    ctx_.expressionFacts().setName(
        memberAccess,
        sema_.calls().resolveGenericFunctionValue(
            memberAccess, generic.genericFunction, *expectedFunction));
    return true;
  }
  logAndThrowError("No overload of '" + memberAccess.getMemberName() +
                       "' matches expected type '" +
                       expectedType->toDisplayString() + "'",
                   memberAccess.getLocation());
}

void ExpressionAnalyzer::analyzeQualifiedName(
    sun::ast::QualifiedNameAST& qualName) {
  const QualifiedName name(qualName.getNamespacePath(), qualName.getName());
  const std::string fullName = name.lookupName();

  if (!name.scopePath.empty()) {
    sema_.declarations().ensureModuleGlobalAnalyzed(name.scopePathString(),
                                                    name.baseName);
  }

  // Look up in namespaced variables first
  const VariableInfo* varInfo = ctx_.lookupQualifiedVariable(name);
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
  const auto declaration = ctx_.lookupQualifiedFunction(fullName);
  if (declaration) {
    const auto funcInfo = ctx_.readCallable(declaration);
    ctx_.expressionFacts().setTarget(qualName, funcInfo.declarationId);
    ctx_.expressionFacts().setExpressionType(
        qualName, Types::Function(funcInfo.returnType, funcInfo.paramTypes,
                                  funcInfo.canThrow, funcInfo.isCExtern));
    return;
  }

  // Unknown qualified name - default to f64
  ctx_.expressionFacts().setExpressionType(qualName, Types::Float64());
}

using sun::types::EnumType;
using sun::types::InterfaceField;
using sun::types::InterfaceMethod;
using sun::types::StaticPointerType;

TypePtr ExpressionAnalyzer::resolveVariableReferenceType(
    const VariableReferenceAST& varRef) {
  const std::string& name = varRef.getName();

  // Look up as variable
  const VariableInfo* info = ctx_.lookupVariable(name);
  if (info) {
    ctx_.expressionFacts().setTarget(varRef, info->declarationId);
    // Substitute type parameters to get concrete type (e.g., T -> Box)
    TypePtr originalType =
        sema_.typeResolver().substituteTypeParameters(info->type);

    // Check for type narrowing from _is<T> guards
    // getNarrowedType returns the more specific type (class over interface)
    TypePtr narrowedType = ctx_.getNarrowedType(name, originalType);
    if (narrowedType) {
      return narrowedType;
    }

    return originalType;
  }

  // Check if it's an enum type name (for EnumName.Variant access)
  auto enumType = ctx_.lookupEnum(name);
  if (enumType) {
    return enumType;
  }

  // Resolve the name through using statements (e.g., Vec -> sun_Vec)
  auto resolved = ctx_.resolveNameWithUsings(name);

  // Check if it's a named function
  sema_.declarations().requireFunctionSignatures(name);
  auto funcs = ctx_.getAllFunctions(resolved.baseName);
  if (funcs.size() == 1) {
    const auto signature = ctx_.readCallable(funcs[0]);
    ctx_.expressionFacts().setTarget(varRef, funcs[0]);
    sema_.analysisResult().recordRead(varRef, funcs[0]);
    return Types::Function(signature.returnType, signature.paramTypes,
                           signature.canThrow, signature.isCExtern);
  }
  if (funcs.size() > 1) {
    logAndThrowError("Cannot reference overloaded function '" + name +
                         "' as a value; call it with arguments instead",
                     varRef.getLocation());
  }

  // Check if it's a module name (for mod_x.mod_y.var access)
  if (ctx_.isModuleName(name)) {
    std::string fullPath = ctx_.getFullModulePath(name);
    if (auto* modScope = ctx_.lookupModuleScope(fullPath)) {
      ctx_.requireModuleAccessible(*modScope, varRef.getLocation());
    }
    return Types::Module(fullPath);
  }

  // Unknown variable - error in strongly typed language
  logAndThrowError("Unknown variable: '" + name + "'", varRef.getLocation());
}

TypePtr ExpressionAnalyzer::resolveModuleMemberType(
    const MemberAccessAST& memberAccess, const TypePtr& objectType,
    const std::string& memberName) {
  // Module member access: mod_x.mod_y or mod_x.varName
  auto* moduleType = static_cast<sun::types::ModuleType*>(objectType.get());
  std::string modPath = moduleType->getModulePath();

  std::string nestedModPath = modPath + "." + memberName;
  if (auto* nested = ctx_.lookupModuleScope(nestedModPath)) {
    ctx_.requireModuleAccessible(*nested, memberAccess.getLocation());
    return Types::Module(QualifiedName::joinPath(nested->scopePath));
  }

  // Use unified symbol lookup to find the member in this module
  SymbolMatch match = ctx_.findSymbolInModule(modPath, memberName);
  if (match) {
    // Name the access after the declaration it resolved to — e.g.
    // "$d9b854ae$_std_make_heap_allocator" for std.make_heap_allocator.
    // Each declaration was given its name when it was declared, and
    // codegen emits it under that name; rebuilding one from the module
    // path here would drop a function's overload suffix and name a symbol
    // that was never emitted.
    QualifiedName resolvedName;
    switch (match.kind) {
      case SymbolKind::Function:
        if (match.function) {
          resolvedName =
              ctx_.programInterface().getDeclarationName(match.function);
        }
        break;
      case SymbolKind::Variable:
        if (match.variableInfo) {
          resolvedName = match.variableInfo->qualifiedName;
        }
        break;
      case SymbolKind::Class:
        if (match.classType) {
          resolvedName = match.classType->getQualifiedName();
        }
        break;
      case SymbolKind::GenericClass:
        if (match.genericClass) {
          resolvedName =
              ctx_.programInterface().getDeclarationName(match.genericClass);
        }
        break;
      case SymbolKind::Interface:
        if (match.interfaceType) {
          resolvedName = match.interfaceType->getQualifiedName();
        }
        break;
      case SymbolKind::Enum:
        if (match.enumType) {
          resolvedName = match.enumType->getQualifiedName();
        }
        break;
      default:
        break;
    }
    // A kind that carries no name of its own (a nested module, say) still
    // needs one a lookup can use.
    if (resolvedName.empty()) {
      resolvedName = QualifiedName(
          sun::semantic_analysis::splitModulePath(match.modulePath),
          memberName);
    }
    ctx_.expressionFacts().setName(memberAccess, resolvedName);

    switch (match.kind) {
      case SymbolKind::Class:
        return match.classType;
      case SymbolKind::GenericClass: {
        // If type arguments are provided, instantiate the generic class
        if (memberAccess.hasTypeArguments() && match.genericClass) {
          auto typeArgs = sema_.typeResolver().resolveTypeArguments(
              memberAccess.getTypeArguments(), memberAccess.getLocation(),
              "generic class instantiation");
          // Store resolved type args on the AST for codegen
          ctx_.expressionFacts().setTypeArguments(memberAccess, typeArgs);
          // Instantiate the generic class with module-qualified name
          // (modPath.memberName so lookupGenericClass can find it)
          std::string qualifiedName = modPath + "." + memberName;
          auto specializedClass = sema_.generics().instantiateGenericClass(
              sema_, qualifiedName, typeArgs);
          if (specializedClass) {
            return specializedClass;
          }
          logAndThrowError(
              "Failed to instantiate generic class '" + memberName + "'",
              memberAccess.getLocation());
        }
        // No type arguments - return void as placeholder
        return Types::Void();
      }
      case SymbolKind::Interface:
        return match.interfaceType;
      case SymbolKind::GenericInterface: {
        // If type arguments are provided, instantiate the generic interface
        if (memberAccess.hasTypeArguments() && match.genericInterface) {
          auto typeArgs = sema_.typeResolver().resolveTypeArguments(
              memberAccess.getTypeArguments(), memberAccess.getLocation(),
              "generic interface instantiation");
          // Store resolved type args on the AST for codegen
          ctx_.expressionFacts().setTypeArguments(memberAccess, typeArgs);
          // Instantiate the generic interface with module-qualified name
          std::string qualifiedName = modPath + "." + memberName;
          auto specializedInterface =
              sema_.generics().instantiateGenericInterface(sema_, qualifiedName,
                                                           typeArgs);
          if (specializedInterface) {
            return specializedInterface;
          }
          logAndThrowError(
              "Failed to instantiate generic interface '" + memberName + "'",
              memberAccess.getLocation());
        }
        // No type arguments - return void as placeholder
        return Types::Void();
      }
      case SymbolKind::Enum:
        return match.enumType;
      case SymbolKind::Function:
        ctx_.expressionFacts().setTarget(memberAccess, match.function);
        sema_.analysisResult().recordRead(memberAccess, match.function);
        return ctx_.programInterface().getCallableType(match.function);
      case SymbolKind::GenericFunction: {
        // m.f<i32>(...): instantiate here, and point the call site at the
        // specialization rather than at the template's name. A call site
        // that inferred its type arguments from the arguments (see
        // CallAnalyzer::resolveModuleQualifiedGenericCall) has already
        // recorded them; only a bare reference to the template has none.
        if (!memberAccess.hasTypeArguments() &&
            !ctx_.expressionFacts().hasTypeArguments(memberAccess)) {
          logAndThrowError(
              "Generic function '" + memberName + "' in module '" +
                  sun::semantic_analysis::displayModulePath(modPath) +
                  "' needs type arguments here; they are only inferred at a "
                  "call, e.g. " +
                  memberName + "<i32>(...)",
              memberAccess.getLocation());
        }
        if (!match.genericFunction) {
          logAndThrowError(
              "Generic function '" + memberName + "' in module '" +
                  sun::semantic_analysis::displayModulePath(modPath) +
                  "' has no definition",
              memberAccess.getLocation());
        }
        std::vector<TypePtr> typeArgs =
            ctx_.expressionFacts().hasTypeArguments(memberAccess)
                ? ctx_.expressionFacts().typeArguments(memberAccess)
                : sema_.typeResolver().resolveTypeArguments(
                      memberAccess.getTypeArguments(),
                      memberAccess.getLocation(),
                      "generic function instantiation");
        ctx_.expressionFacts().setTypeArguments(memberAccess, typeArgs);
        const auto specialized = sema_.generics().requireGenericSpecialization(
            sema_, match.genericFunction, typeArgs, memberName,
            memberAccess.getLocation());
        ctx_.expressionFacts().setName(
            memberAccess,
            ctx_.programInterface().getDeclarationName(specialized));
        ctx_.expressionFacts().setTarget(memberAccess, specialized);
        sema_.analysisResult().recordRead(memberAccess, specialized);
        return ctx_.programInterface().getCallableType(specialized);
      }
      case SymbolKind::Variable:
        ctx_.expressionFacts().setTarget(memberAccess,
                                         match.variableInfo->declarationId);
        sema_.analysisResult().recordRead(memberAccess,
                                          match.variableInfo->declarationId);
        return match.variableInfo->type;
      default:
        break;
    }
  }

  logAndThrowError("Unknown member '" + memberName + "' in module '" +
                       sun::semantic_analysis::displayModulePath(modPath) + "'",
                   memberAccess.getLocation());
}

TypePtr ExpressionAnalyzer::resolveClassMemberType(
    const MemberAccessAST& memberAccess, const TypePtr& objectType,
    const std::string& memberName) {
  const auto* classType = static_cast<const ClassType*>(objectType.get());

  // Check for field
  const sun::types::ClassField* field =
      ctx_.accessibleField(*classType, memberName, memberAccess.getLocation());
  if (field) {
    ctx_.expressionFacts().setTarget(memberAccess, field->declarationId);
    sema_.analysisResult().recordField(memberAccess, *memberAccess.getObject(),
                                       *field);
    return field->type;
  }

  // Check for method
  const ClassMethod* method =
      ctx_.accessibleMethod(*classType, memberName, memberAccess.getLocation());
  if (method) {
    if (!method->isGeneric()) {
      ctx_.expressionFacts().setTarget(memberAccess, method->declarationId);
    }
    TypePtr returnType = method->returnType;

    // Generic method calls: the type arguments written at the call,
    // completed by the ones the call site inferred from its arguments
    if (method->isGeneric()) {
      const auto& typeParams = method->typeParameters;

      std::vector<TypePtr> typeArgPtrs;
      for (const auto& typeArg : memberAccess.getTypeArguments()) {
        auto argType = sema_.typeResolver().typeAnnotationToType(*typeArg);
        if (argType) {
          typeArgPtrs.push_back(argType);
        }
      }
      if (ctx_.expressionFacts().hasTypeArguments(memberAccess) &&
          ctx_.expressionFacts().typeArguments(memberAccess).size() >
              typeArgPtrs.size()) {
        typeArgPtrs = ctx_.expressionFacts().typeArguments(memberAccess);
      }

      // Store resolved type args on the AST for codegen
      ctx_.expressionFacts().setTypeArguments(memberAccess, typeArgPtrs);

      if (!typeArgPtrs.empty() && typeArgPtrs.size() == typeParams.size()) {
        // Instantiate the generic method - this creates and stores the
        // specialized FunctionAST on the generic method for codegen access
        auto mutableClassType = std::static_pointer_cast<ClassType>(objectType);
        // Retain the selected specialization independently of its symbol.
        if (auto specialized = sema_.generics().instantiateGenericMethod(
                sema_, mutableClassType, memberName, typeArgPtrs)) {
          ctx_.expressionFacts().setTarget(memberAccess, specialized);
        }

        ctx_.enterTypeParamScope(typeParams, typeArgPtrs);
        returnType = sema_.typeResolver().substituteTypeParameters(returnType);
        std::vector<TypePtr> substitutedParams;
        for (const auto& pt : method->paramTypes) {
          substitutedParams.push_back(
              sema_.typeResolver().substituteTypeParameters(pt));
        }
        ctx_.exitScope();
        return Types::Function(returnType, substitutedParams, method->canThrow,
                               method->isUnsafe);
      }
    }

    return Types::Function(method->returnType, method->paramTypes,
                           method->canThrow, method->isUnsafe);
  }

  logAndThrowError("Unknown member '" + memberName + "' on class '" +
                       classType->getDisplayName() + "'",
                   memberAccess.getLocation());
}

TypePtr ExpressionAnalyzer::resolveTypeParameterMemberType(
    const MemberAccessAST& memberAccess, const TypePtr& objectType,
    const std::string& memberName) {
  // For type parameters, check if there's a narrowed type from _is<T>
  // This allows member access validation during semantic analysis
  if (memberAccess.getObject()->getType() == ASTNodeType::VARIABLE_REFERENCE) {
    const auto& varRef =
        static_cast<const VariableReferenceAST&>(*memberAccess.getObject());
    // Substitute type parameters first for proper narrowing validation
    TypePtr substitutedType =
        sema_.typeResolver().substituteTypeParameters(objectType);
    TypePtr narrowedType =
        ctx_.getNarrowedType(varRef.getName(), substitutedType);
    if (narrowedType) {
      // Recursively dispatch with the narrowed type
      if (narrowedType->isClass()) {
        const auto* classType =
            static_cast<const ClassType*>(narrowedType.get());
        const sun::types::ClassField* field = ctx_.accessibleField(
            *classType, memberName, memberAccess.getLocation());
        if (field) {
          ctx_.expressionFacts().setTarget(memberAccess, field->declarationId);
          return field->type;
        }
        const ClassMethod* method = ctx_.accessibleMethod(
            *classType, memberName, memberAccess.getLocation());
        if (method) {
          return Types::Function(method->returnType, method->paramTypes, false,
                                 method->isUnsafe);
        }
        logAndThrowError("Unknown member '" + memberName + "' on class '" +
                             classType->getDisplayName() + "'",
                         memberAccess.getLocation());
      }
      if (narrowedType->isInterface()) {
        const auto* ifaceType =
            static_cast<const sun::types::InterfaceType*>(narrowedType.get());
        const InterfaceField* field = ctx_.accessibleField(
            *ifaceType, memberName, memberAccess.getLocation());
        if (field) {
          ctx_.expressionFacts().setTarget(memberAccess, field->declarationId);
          return field->type;
        }
        const InterfaceMethod* method = ctx_.accessibleMethod(
            *ifaceType, memberName, memberAccess.getLocation());
        if (method) {
          return Types::Function(method->returnType, method->paramTypes,
                                 method->canThrow, method->isUnsafe);
        }
        logAndThrowError("Unknown member '" + memberName + "' on interface '" +
                             ifaceType->toDisplayString() + "'",
                         memberAccess.getLocation());
      }
    }
  }
  // No narrowing. A `<T: ISomething>` constraint is the other way a type
  // parameter can have known members: whatever T turns out to be, it
  // implements that interface, so the interface's members are reachable
  // here and every specialization will have them.
  const auto* param =
      static_cast<const sun::types::TypeParameterType*>(objectType.get());
  if (param->hasConstraint()) {
    const auto& constraint = param->getConstraint();
    auto ifaceType =
        sun::semantic_analysis::type_analysis::isTypeTrait(constraint.name)
            ? nullptr
            : sema_.typeResolver().resolveConstraintInterface(constraint);
    if (ifaceType) {
      const InterfaceField* field = ctx_.accessibleField(
          *ifaceType, memberName, memberAccess.getLocation());
      if (field) {
        ctx_.expressionFacts().setTarget(memberAccess, field->declarationId);
        return field->type;
      }
      const InterfaceMethod* method = ctx_.accessibleMethod(
          *ifaceType, memberName, memberAccess.getLocation());
      if (method) {
        return Types::Function(method->returnType, method->paramTypes,
                               method->canThrow, method->isUnsafe);
      }
      logAndThrowError("Unknown member '" + memberName +
                           "' on type parameter '" + param->getName() +
                           "', which is constrained to interface '" +
                           constraint.toString() + "'",
                       memberAccess.getLocation());
    }
    // A trait such as `_Numeric`, or `lambda`: it says which types are
    // allowed, not which members they carry.
    logAndThrowError("Cannot access member '" + memberName +
                         "' on type parameter '" + param->getName() +
                         "': its constraint '" + constraint.toString() +
                         "' is a type trait, which promises no members. "
                         "Constrain it to an interface to call methods on "
                         "it.",
                     memberAccess.getLocation());
  }

  logAndThrowError("Cannot access member '" + memberName +
                       "' on unconstrained type parameter '" +
                       objectType->toDisplayString() + "'",
                   memberAccess.getLocation());
}

TypePtr ExpressionAnalyzer::resolveMemberType(
    const MemberAccessAST& memberAccess) {
  if (memberAccess.getModuleDeclaration()) {
    return resolveModuleReference(memberAccess);
  }
  const std::string& memberName = memberAccess.getMemberName();

  // Get the fully-resolved object type:
  // 1. Use resolved type if available, otherwise infer
  // 2. Unwrap references
  // 3. Check for type narrowing from _is<T> guards
  // 4. Unwrap raw_ptr<Class> to Class for member access
  TypePtr objectType = ctx_.expressionFacts().get(*(memberAccess.getObject()));
  if (!objectType &&
      memberAccess.getObject()->getType() == ASTNodeType::VARIABLE_REFERENCE) {
    // Generic enum object (Option.None): only valid once analysis resolved
    // the specialization from context
    const auto& varRef =
        static_cast<const VariableReferenceAST&>(*memberAccess.getObject());
    if (!ctx_.lookupVariable(varRef.getName()) &&
        ctx_.currentScope().lookupGenericEnum(ctx_, varRef.getName())) {
      if (auto resolved = ctx_.expressionFacts().get(memberAccess)) {
        return resolved;
      }
      logAndThrowError("Cannot infer type arguments for '" + varRef.getName() +
                           "." + memberName +
                           "'; add a type annotation to the target",
                       memberAccess.getLocation());
    }
  }
  if (!objectType) {
    objectType =
        requireResolvedType(ctx_.expressionFacts(), *memberAccess.getObject());
  }
  objectType = unwrapRef(objectType);
  // Cached generic fields may carry a parameter from another signature.
  // Use this scope's binding without changing the shared class field.
  if (objectType && objectType->isTypeParameter()) {
    objectType =
        unwrapRef(sema_.typeResolver().substituteTypeParameters(objectType));
  }

  if (!objectType) {
    logAndThrowError(
        "Cannot access member '" + memberName + "' on unknown type",
        memberAccess.getLocation());
  }

  // Unwrap raw_ptr<Class> to Class for member access (requires unsafe)
  if (objectType->isRawPointer()) {
    TypePtr pointeeType =
        static_cast<sun::types::RawPointerType*>(objectType.get())
            ->getPointeeType();
    if (pointeeType && pointeeType->isClass()) {
      if (!ctx_.isInUnsafeBlock()) {
        logAndThrowError(
            "Dereferencing 'raw_ptr' can only be done in an unsafe block",
            memberAccess.getLocation());
      }
      objectType = pointeeType;
    }
  }

  // Unwrap static_ptr<Class> to Class for member access
  if (objectType->isStaticPointer()) {
    TypePtr pointeeType =
        static_cast<StaticPointerType*>(objectType.get())->getPointeeType();
    if (pointeeType && pointeeType->isClass()) {
      objectType = pointeeType;
    }
  }

  // Now dispatch based on the resolved object type
  switch (objectType->getKind()) {
    case sun::types::Type::Kind::Module:
      return resolveModuleMemberType(memberAccess, objectType, memberName);
    case sun::types::Type::Kind::Enum: {
      auto* enumType = static_cast<EnumType*>(objectType.get());
      const auto* variant = enumType->getVariant(memberName);
      if (variant) {
        if (variant->hasPayload()) {
          logAndThrowError("Variant '" + memberName + "' of enum '" +
                               enumType->getDisplayName() +
                               "' carries a payload; construct it with '" +
                               enumType->getBaseName() + "." + memberName +
                               "(...)'",
                           memberAccess.getLocation());
        }
        sema_.analysisResult().recordEnumValue(memberAccess, objectType,
                                               variant->value);
        return objectType;  // Enum variant has the enum type
      }
      logAndThrowError("Unknown variant '" + memberName + "' in enum '" +
                           enumType->getDisplayName() + "'",
                       memberAccess.getLocation());
    }

    case sun::types::Type::Kind::Array: {
      // The accessors are methods; the call form is typed by
      // resolveArrayMethodType before the callee is inferred, so reaching
      // here means the property form was written.
      if (type_analysis::isArrayMethod(memberName)) {
        logAndThrowError("Array has no property '" + memberName +
                             "'; call it: '" + memberName + "(...)'",
                         memberAccess.getLocation());
      }
      logAndThrowError("Array has no member '" + memberName +
                           "'; available: ndims(), dim(i)",
                       memberAccess.getLocation());
    }

    case sun::types::Type::Kind::StaticPointer: {
      // The accessors are methods; the call form is typed by
      // resolveStaticPtrMethodType before the callee is inferred, so reaching
      // here means the property form was written.
      if (type_analysis::isStaticPtrMethod(memberName)) {
        logAndThrowError("static_ptr has no property '" + memberName +
                             "'; call '" + memberName + "()'",
                         memberAccess.getLocation());
      }
      logAndThrowError("static_ptr has no member '" + memberName +
                           "'; available: length(), raw()",
                       memberAccess.getLocation());
    }

    case sun::types::Type::Kind::RawPointer: {
      // raw_ptr<T> where T is not a class (class case handled above): a
      // bare pointer has no members; read through it with _load<T> or
      // _to_ref<T>
      logAndThrowError("raw_ptr has no member '" + memberName +
                           "'; read through it with _load<T>(p, i) or "
                           "_to_ref<T>(p)",
                       memberAccess.getLocation());
    }

    case sun::types::Type::Kind::Class:
      return resolveClassMemberType(memberAccess, objectType, memberName);
    case sun::types::Type::Kind::Interface:
      return sema_.interfaces().resolveInterfaceMemberType(
          memberAccess, objectType, memberName);
    case sun::types::Type::Kind::TypeParameter:
      return resolveTypeParameterMemberType(memberAccess, objectType,
                                            memberName);
    default:
      logAndThrowError("Cannot access member '" + memberName + "' on type '" +
                           objectType->toDisplayString() + "'",
                       memberAccess.getLocation());
  }
}

TypePtr ExpressionAnalyzer::resolveModuleReference(const ExprAST& expr) {
  auto id =
      ctx_.programInterface().declarationRegistry.findDeclarationByPersistentId(
          *expr.getModuleDeclaration());
  auto* module = ctx_.lookupModuleScope(id);
  ctx_.requireModuleAccessible(*module, expr.getLocation());
  return Types::Module(
      static_cast<const ModuleScope&>(*module).qualifiedName.lookupName());
}

void ExpressionAnalyzer::checkCaptureWrite(const VariableInfo& variable,
                                           const std::string& name,
                                           const SourceLocation& location) {
  if (variable.captureKind == CaptureKind::ByValue) {
    logAndThrowError("Cannot mutate by-value captured variable '" + name +
                         "': capture it by reference with '[ref " + name +
                         "]() => ...'",
                     location);
  }
}

void ExpressionAnalyzer::checkVariableWrite(const VariableInfo& variable,
                                            const std::string& name,
                                            const SourceLocation& location) {
  checkExternVariableAccessAllowed(variable, name, location);
  if (variable.isConst) {
    logAndThrowError("Cannot assign to constant '" + name +
                         "'; declare it with 'var' if it must change",
                     location);
  }
  if (sun::types::isConstRef(variable.type)) {
    logAndThrowError("Cannot assign through const reference '" + name + "'",
                     location);
  }
  checkCaptureWrite(variable, name, location);
}

std::string ExpressionAnalyzer::immutableBaseOf(const ExprAST& place) {
  switch (place.getType()) {
    case ASTNodeType::PAREN_EXPR:
      return immutableBaseOf(
          *static_cast<const sun::ast::ParenExprAST&>(place).getInner());

    case ASTNodeType::MEMBER_ACCESS: {
      const auto& access = static_cast<const MemberAccessAST&>(place);
      TypePtr objectType = ctx_.expressionFacts().get(*(access.getObject()));
      // mod.name names the module's own variable, so its own constness
      // decides — a module has no mutability of its own to inherit
      if (objectType && objectType->isModule()) {
        const auto& mod =
            static_cast<const sun::types::ModuleType&>(*objectType);
        SymbolMatch match = ctx_.findSymbolInModule(mod.getModulePath(),
                                                    access.getMemberName());
        if (match.kind != SymbolKind::Variable || !match.variableInfo) {
          return "";
        }
        // display() names the declaring module without any library-hash scope
        std::string full = match.variableInfo->qualifiedName.display();
        if (match.variableInfo->isConst) {
          return "constant '" + full + "'";
        }
        if (sun::types::isConstRef(match.variableInfo->type)) {
          return "const reference '" + full + "'";
        }
        return "";
      }
      // Through a mutable borrow the referent may be changed
      if (sun::types::isMutableRef(objectType)) {
        return "";
      }
      return immutableBaseOf(*access.getObject());
    }

    case ASTNodeType::INDEX: {
      const auto& index = static_cast<const sun::ast::IndexAST&>(place);
      if (sun::types::isMutableRef(
              ctx_.expressionFacts().get(*(index.getTarget())))) {
        return "";
      }
      return immutableBaseOf(*index.getTarget());
    }

    case ASTNodeType::TERNARY: {
      const auto& ternary = static_cast<const sun::ast::TernaryExprAST&>(place);
      std::string why = immutableBaseOf(*ternary.getThen());
      return why.empty() ? immutableBaseOf(*ternary.getElse()) : why;
    }

    case ASTNodeType::THIS: {
      const VariableInfo* info = ctx_.lookupVariable("this");
      if (info && info->isConst) {
        return "'this' inside a const method";
      }
      return "";
    }

    case ASTNodeType::VARIABLE_REFERENCE: {
      const auto& ref = static_cast<const VariableReferenceAST&>(place);
      const VariableInfo* info = ctx_.lookupVariable(ref.getName());
      if (!info) {
        return "";
      }
      if (info->isConst) {
        return "constant '" + ref.getName() + "'";
      }
      if (sun::types::isConstRef(info->type)) {
        return "const reference '" + ref.getName() + "'";
      }
      return "";
    }

    default:
      // A call result or other temporary: only a const borrow is frozen
      if (sun::types::isConstRef(ctx_.expressionFacts().get(place))) {
        return "a const reference";
      }
      return "";
  }
}

void ExpressionAnalyzer::requireMutablePlace(const ExprAST& place,
                                             const std::string& action,
                                             const SourceLocation& loc) {
  std::string why = immutableBaseOf(place);
  if (!why.empty()) {
    logAndThrowError("Cannot " + action + " " + why, loc);
  }
}

void ExpressionAnalyzer::checkMoveSource(const ExprAST& value,
                                         const SourceLocation& loc) {
  const ExprAST* source = &value;
  while (source->getType() == ASTNodeType::PAREN_EXPR) {
    source = static_cast<const sun::ast::ParenExprAST*>(source)->getInner();
  }
  // Only an owned compound value moves; scalars copy and borrows stay put
  if (!sun::types::typeMovesOnRead(ctx_.expressionFacts().get(*(source)))) {
    return;
  }
  rejectPartialMove(ctx_.expressionFacts(), *source, loc);

  if (source->getType() == ASTNodeType::MEMBER_ACCESS) {
    const auto& access = static_cast<const MemberAccessAST&>(*source);
    std::string why = immutableBaseOf(*access.getObject());
    if (!why.empty()) {
      logAndThrowError("Cannot move field '" + access.getMemberName() +
                           "' out of " + why +
                           "; borrow it with 'const ref' or copy it with "
                           "clone()",
                       loc);
    }
  } else if (source->getType() == ASTNodeType::VARIABLE_REFERENCE) {
    const auto& ref = static_cast<const VariableReferenceAST&>(*source);
    const VariableInfo* info = ctx_.lookupVariable(ref.getName());
    if (info && info->isConst && info->isGlobal) {
      logAndThrowError("Cannot move constant global '" + ref.getName() +
                           "'; borrow it with 'const ref' or copy it with "
                           "clone()",
                       loc);
    }
  }
}

void ExpressionAnalyzer::checkArgumentPlaces(
    const std::vector<std::unique_ptr<ExprAST>>& args,
    const std::vector<TypePtr>& paramTypes, const std::string& callee,
    const SourceLocation& loc) {
  for (size_t i = 0; i < args.size() && i < paramTypes.size(); ++i) {
    if (!args[i] || !paramTypes[i]) {
      continue;
    }
    TypePtr argType = ctx_.expressionFacts().get(*(args[i]));
    // Any reference parameter borrows its argument, const or not
    if (paramTypes[i]->isReference()) {
      rejectBorrowOfByValueCapture(*args[i], loc);
    }
    if (sun::types::isMutableRef(paramTypes[i])) {
      // A reference argument is checked by assignability (const ref never
      // becomes ref); a place argument is borrowed here
      if (argType && argType->isReference()) {
        continue;
      }
      requireMutablePlace(*args[i],
                          "pass as 'ref' argument " + std::to_string(i + 1) +
                              " of '" + callee + "'",
                          loc);
    } else if (!paramTypes[i]->isReference()) {
      checkMoveSource(*args[i], loc);
    }
  }
}

void ExpressionAnalyzer::checkUnsafeCall(bool requiresUnsafe,
                                         const std::string& name,
                                         const SourceLocation& loc) const {
  if (!requiresUnsafe || ctx_.isInUnsafeBlock()) {
    return;
  }
  logAndThrowError("Calling unsafe method '" + name +
                       "' requires an unsafe block or expression. Use `unsafe "
                       "...` or `unsafe { ... }`.",
                   loc);
}

bool ExpressionAnalyzer::checkMethodReceiver(const ExprAST& receiver,
                                             const std::string& name,
                                             bool methodIsConst,
                                             bool isConstructor,
                                             const SourceLocation& loc) {
  std::string why = immutableBaseOf(receiver);
  if (why.empty()) {
    return false;
  }
  if (!methodIsConst && !isConstructor) {
    logAndThrowError("Cannot call non-const method '" + name + "' on " + why +
                         "; declare it 'const method' if it does not "
                         "change the object",
                     loc);
  }
  return true;
}

using sun::semantic_analysis::type_analysis::unifyTernaryTypes;

void ExpressionAnalyzer::analyzeTernaryExpr(sun::ast::TernaryExprAST& ternary,
                                            TypePtr expectedType) {
  sema_.analyzeExpr(*ternary.getCond());
  checkConditionType(ctx_.expressionFacts(), *ternary.getCond());
  sema_.analyzeExpr(*ternary.getThen(), expectedType);
  sema_.analyzeExpr(*ternary.getElse(), expectedType);

  TypePtr thenType =
      sun::types::unwrapRef(ctx_.expressionFacts().get(*(ternary.getThen())));
  TypePtr elseType =
      sun::types::unwrapRef(ctx_.expressionFacts().get(*(ternary.getElse())));

  // Integer literals adopt the other branch's type: c ? x : 0
  if (thenType && elseType && !thenType->equals(*elseType)) {
    if (sema_.expressions().coerceIntegerLiteral(ternary.getThen(), elseType,
                                                 false)) {
      thenType = elseType;
    } else if (sema_.expressions().coerceIntegerLiteral(ternary.getElse(),
                                                        thenType, false)) {
      elseType = thenType;
    }
  }

  auto resultType =
      unifyTernaryTypes(thenType, elseType, ternary.getLocation());
  ctx_.expressionFacts().setExpressionType(ternary, resultType);
  sema_.analysisResult().recordBranch(ternary, *ternary.getCond(),
                                      *ternary.getThen(), ternary.getElse(),
                                      resultType);
}

void ExpressionAnalyzer::analyzeLambdaExpr(sun::ast::LambdaAST& lambda) {
  ctx_.registerDeclarationDefinitionScope(
      ctx_.declarationRegistry().getDeclarationId(lambda),
      &ctx_.currentScope());
  PrototypeAST& proto = const_cast<PrototypeAST&>(lambda.getProto());

  rejectRefEnvReturnType(proto.getReturnType(), lambda.getLocation(),
                         /*allowNamed=*/true);

  // A lambda's own binders and any enclosing binders are both in scope for
  // its signature.
  sema_.declarations().checkSignatureLifetimes(proto, lambda.getLocation());

  // Get lambda signature info (pure computation)
  CallableInputs lambdaInfo = sema_.declarations().resolveLambdaInputs(lambda);

  // Set the lambda type on the lambda node
  auto lambdaType =
      Types::Lambda(lambdaInfo.returnType, lambdaInfo.paramTypes,
                    proto.hasReturnType() && proto.getReturnType()->canError);
  if (ctx_.programInterface().hasCallableRefCaptures(
          ctx_.programInterface().declarationRegistry.getDeclarationId(
              proto)) ||
      !proto.getRefCaptureNames().empty() ||
      !proto.getOwnedCaptureNames().empty()) {
    static_cast<LambdaType&>(*lambdaType).setHasRefCaptures(true);
  }
  sema_.declarations().prepareLambdaDeclaration(
      ctx_.declarationRegistry().getDeclarationId(lambda), lambdaType);
  sema_.analysisResult().recordLambda(lambda, lambdaType);
  sema_.bodies().analyzeLambda(lambda);
  ctx_.expressionFacts().setExpressionType(lambda, lambdaType);
}

}  // namespace sun::semantic_analysis
