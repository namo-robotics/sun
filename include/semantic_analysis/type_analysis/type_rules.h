/** Applies type rules to syntax and reports source-located semantic errors. */

#pragma once
#include <optional>

#include "ast.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/type_analysis/type_checking.h"
#include "support/source_location.h"
#include "types/types.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis::type_analysis {
using sun::ast::ExprAST;

/**
 * Retype an integer literal as `targetType` when its value fits. Returns true
 * when it did. With `throwOnFail`, a value that does not fit is an error
 * rather than a silent no.
 */
bool tryCoerceIntegerLiteral(ExpressionFacts& expressionFacts, ExprAST* expr,
                             sun::types::TypePtr targetType,
                             bool throwOnFail = false);

/**
 * A char only compares with a char, and never takes part in arithmetic.
 * Without this `'a' + 1` and `c == 65` would quietly fall through to the
 * integer paths, since a char is an i32 underneath.
 */
void checkCharOperands(const ExpressionFacts& expressionFacts,
                       const sun::ast::BinaryExprAST& binExpr);

/**
 * Unify the branch types of a ternary expression: exact match, or the wider
 * type when one side widens to the other (never narrows f64 to f32). Throws a
 * compile error when the types are incompatible.
 */
sun::types::TypePtr unifyTernaryTypes(
    const sun::types::TypePtr& thenType, const sun::types::TypePtr& elseType,
    std::optional<sun::support::SourceLocation> loc);

/**
 * Sets an analyzed array literal's type from its first element, widening to
 * the element type of `expectedType` (an i32 literal where i64 is wanted,
 * f32 where f64 is) when one is given. Throws if the type cannot be inferred,
 * as for an empty literal with no hint.
 * @param arrLit Literal whose elements have already been analyzed.
 * @param expectedType Contextual array type, if supplied.
 * @return The selected array type, also retained for existing AST consumers.
 */
sun::types::TypePtr resolveArrayLiteralType(
    ExpressionFacts& expressionFacts, sun::ast::ArrayLiteralAST& arrLit,
    const sun::types::TypePtr& expectedType);

/**
 * Throws unless `type` may be carried by a variant of `enumType`: a
 * primitive, pointer, enum, class, interface or reference, and not one that
 * contains `enumType` itself by value (that needs a raw_ptr).
 */
void validateEnumPayloadType(const sun::types::TypePtr& type,
                             const sun::types::EnumType& enumType,
                             const std::string& variantName,
                             const sun::support::SourceLocation& location);

}  // namespace sun::semantic_analysis::type_analysis
