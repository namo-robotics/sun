/**
 * Applies type analysis results to syntax and reports semantic errors.
 * Contextual rules may update expression types and emit diagnostics here.
 * Keep pure type computation and compatibility predicates in the other helpers.
 */

#include "semantic_analysis/type_analysis/type_rules.h"

#include <optional>
#include <set>
#include <string>
#include <variant>

#include "ast/array_literal_ast.h"
#include "ast/ast_common.h"
#include "ast/binary_expr_ast.h"
#include "ast/expr_ast.h"
#include "ast/number_expr_ast.h"
#include "parsing/lexer.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/inference_result.h"
#include "semantic_analysis/type_analysis/type_checking.h"
#include "semantic_analysis/type_analysis/type_inferer.h"
#include "support/error.h"
#include "support/source_location.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

using sun::types::TypePtr;

using sun::ast::ASTNodeType;
using sun::ast::ExprAST;
using sun::ast::NumberExprAST;
using sun::parsing::TokenKind;
using sun::support::logAndThrowError;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis::type_analysis {

using sun::types::unwrapRef;

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/**
 * True if `type` embeds enum `self` by value, walking enum payloads and class
 * fields. Pointers break the cycle (indirection is the fix we suggest).
 */
bool embedsEnumByValue(const TypePtr& type, const sun::types::EnumType* self,
                       std::set<const sun::types::Type*>& visited) {
  if (!type || !visited.insert(type.get()).second) {
    return false;
  }
  if (type->isEnum()) {
    auto* e = static_cast<const sun::types::EnumType*>(type.get());
    if (e->equals(*self)) {
      return true;
    }
    for (const auto& v : e->getVariants()) {
      for (const auto& pt : v.payloadTypes) {
        if (embedsEnumByValue(pt, self, visited)) {
          return true;
        }
      }
    }
  } else if (type->isClass()) {
    auto* c = static_cast<const sun::types::ClassType*>(type.get());
    for (const auto& field : c->getFields()) {
      if (embedsEnumByValue(field.type, self, visited)) {
        return true;
      }
    }
  }
  return false;
}

/**
 * True for the six comparison operators, whose result is a bool regardless of
 * what the operands are.
 */
bool isComparisonOp(TokenKind op) {
  return op == TokenKind::LESS || op == TokenKind::GREATER ||
         op == TokenKind::LESS_EQUAL || op == TokenKind::GREATER_EQUAL ||
         op == TokenKind::EQUAL_EQUAL || op == TokenKind::NOT_EQUAL;
}

}  // namespace

/** Coerces a fitting integer literal to the requested type without accepting
 * overflow. */
bool tryCoerceIntegerLiteral(ExpressionFacts& expressionFacts, ExprAST* expr,
                             TypePtr targetType, bool throwOnFail) {
  if (!expr || !targetType || !targetType->isPrimitive()) {
    return false;
  }
  if (expr->getType() != ASTNodeType::NUMBER) {
    return false;
  }

  const auto& numLit = static_cast<const NumberExprAST&>(*expr);
  if (!numLit.isInteger()) {
    return false;
  }

  // A suffixed literal (21u8) is typed: it never adapts to another type. Its
  // own suffix type still goes through the range check below.
  if (numLit.hasSuffix() &&
      !targetType->equals(*sun::types::Types::fromString(numLit.getSuffix()))) {
    return false;
  }

  if (literalFitsInType(numLit.getMagnitude(), numLit.isNegative(),
                        targetType->getKind())) {
    expressionFacts.setExpressionType(*(expr), targetType);
    return true;
  }

  if (throwOnFail) {
    logAndThrowError("Integer literal " + numLit.getIntegerText() +
                         " cannot be represented as '" +
                         targetType->toDisplayString() + "'",
                     expr->getLocation());
  }
  return false;
}

/**
 * A char is a Unicode scalar value, not a small number: it compares with
 * another char and does nothing else. Both are an i32 underneath, so without
 * this check `'a' + 1` and `c == 65` would quietly take the integer path.
 */
void checkCharOperands(const ExpressionFacts& expressionFacts,
                       const sun::ast::BinaryExprAST& binExpr) {
  const ExprAST* lhs = binExpr.getLHS();
  const ExprAST* rhs = binExpr.getRHS();
  if (!lhs || !rhs) {
    return;
  }

  auto lhsType = unwrapRef(expressionFacts.get(*(lhs)));
  auto rhsType = unwrapRef(expressionFacts.get(*(rhs)));
  bool lhsIsChar = lhsType && lhsType->isChar();
  bool rhsIsChar = rhsType && rhsType->isChar();
  if (!lhsIsChar && !rhsIsChar) {
    return;
  }

  TokenKind op = binExpr.getOp().kind;
  if (!isComparisonOp(op)) {
    const auto& info = sun::parsing::getTokenInfo();
    auto it = info.find(op);
    std::string opText =
        it != info.end() ? std::string(it->second.text) : "operator";
    logAndThrowError(
        "'" + opText +
            "' is not defined for 'char'; convert it first with _convert<i32>",
        binExpr.getLocation());
  }
  if (!lhsIsChar || !rhsIsChar) {
    const TypePtr& other = lhsIsChar ? rhsType : lhsType;
    logAndThrowError(
        "Cannot compare 'char' with '" +
            (other ? other->toDisplayString() : std::string("unknown")) +
            "'; write the other side as a char literal, or convert the char "
            "with _convert<i32>",
        binExpr.getLocation());
  }
}

TypePtr unifyTernaryTypes(const TypePtr& thenType, const TypePtr& elseType,
                          std::optional<sun::support::SourceLocation> loc) {
  auto result = TypeInferer::branches(thenType, elseType,
                                      isAssignableTo(thenType, elseType),
                                      isAssignableTo(elseType, thenType));
  if (auto* type = std::get_if<TypePtr>(&result)) {
    return *type;
  }
  if (!thenType || !elseType) {
    logAndThrowError("Cannot determine ternary branch types", loc);
  }
  logAndThrowError("Ternary branch types do not match: '" +
                       thenType->toDisplayString() + "' vs '" +
                       elseType->toDisplayString() + "'",
                   loc);
}

/** Infers the element type from the first element, widened by the hint. */
TypePtr resolveArrayLiteralType(ExpressionFacts& expressionFacts,
                                sun::ast::ArrayLiteralAST& arrLit,
                                const TypePtr& expectedType) {
  TypePtr first = arrLit.getElements().empty()
                      ? nullptr
                      : sun::semantic_analysis::requireResolvedType(
                            expressionFacts, *arrLit.getElements().front());
  TypePtr expectedElement;
  if (auto hint = unwrapRef(expectedType); hint && hint->isArray()) {
    expectedElement =
        static_cast<const sun::types::ArrayType&>(*hint).getElementType();
  }
  bool widen = first && expectedElement &&
               ((expectedElement->isInt64() && first->isInt32()) ||
                (expectedElement->isFloat64() && first->isFloat32()) ||
                expectedElement->equals(*first));
  auto selected = requireInferredType(
      TypeInferer::array(first, arrLit.getElements().size(), expectedElement,
                         widen),
      arrLit.getLocation(),
      arrLit.getElements().empty() ? "Cannot infer type of empty array literal"
                                   : "Cannot infer array element type");
  expressionFacts.setExpressionType(arrLit, selected);
  return selected;
}

/** Applies the payload allowlist, then rejects recursion by value. */
void validateEnumPayloadType(const TypePtr& type,
                             const sun::types::EnumType& enumType,
                             const std::string& variantName,
                             const sun::support::SourceLocation& location) {
  const std::string context = "Payload of variant '" + variantName +
                              "' in enum '" + enumType.getDisplayName() + "'";
  if (!type || type->isVoid()) {
    logAndThrowError(context + " cannot be void", location);
  }
  // Allowlist: primitives, pointers, enums, classes (including owning ones —
  // payload enums carry drop glue), owning interfaces, and references (the
  // variant stores the referent's address and owns nothing — this is what lets
  // a container hand back `Option<ref T>` for a peek instead of a copy of an
  // element it still owns). Arrays, slices, lambdas, threads etc. are deferred.
  bool allowed = type->isPrimitive() || type->isRawPointer() ||
                 type->isStaticPointer() || type->isEnum() || type->isClass() ||
                 type->isInterface() || type->isReference();
  if (!allowed) {
    logAndThrowError(context + " has unsupported type '" +
                         type->toDisplayString() +
                         "'; supported: primitives, pointers, enums, "
                         "interfaces, and classes",
                     location);
  }

  std::set<const sun::types::Type*> visited;
  if (embedsEnumByValue(type, &enumType, visited)) {
    logAndThrowError("Recursive enum '" + enumType.getDisplayName() +
                         "' requires indirection (raw_ptr)",
                     location);
  }
}

}  // namespace sun::semantic_analysis::type_analysis
