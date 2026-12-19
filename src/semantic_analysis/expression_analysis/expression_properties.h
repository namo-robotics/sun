/** Queries storage and control-flow properties of analyzed expressions. */
#pragma once
#include <optional>
#include <string>
#include <vector>

#include "ast.h"
#include "semantic_analysis/expression_facts.h"

/** Checks expression properties during semantic analysis. */
namespace sun::semantic_analysis {
using sun::ast::ExprAST;

/**
 * A borrow binds the storage of an addressable lvalue: a variable, a field, or
 * an array element. Rejects everything else (temporaries, class `__index__`
 * results, slices), so `ref r = x` and `var r: ref T = x` agree.
 */
bool isBorrowableLvalue(const ExprAST& target);

/**
 * Does evaluating this statement guarantee the function exits — through a
 * return or a throw — rather than falling through to whatever comes next?
 * Conservative: anything unrecognized answers no. Two rules build on it: a
 * non-void body must end on a path where this answers yes (Sun has no
 * implicit returns), and a block whose body always exits produces no value
 * and cannot be bound.
 */
bool alwaysExits(const ExpressionFacts& expressionFacts, const ExprAST& expr);

/**
 * Does this expression, or anything nested inside it, call a function? Counts
 * plain calls (`half(8)`) and generic calls (`make<i32>()`), and looks into
 * every child, including struct literal values, slice bounds and match
 * patterns.
 */
bool containsCall(const ExprAST& expr);

/**
 * The first `this` inside the expression, or null if there is none. Stops at
 * a class or interface defined inside the expression, because a `this` in
 * one of its methods refers to that type's own receiver, not the enclosing
 * one.
 */
const ExprAST* findThisUse(const ExprAST& expr);

/**
 * The type analysis already recorded on the expression. Throws an internal
 * error if there is none, since callers rely on the expression having been
 * analyzed first.
 */
sun::types::TypePtr requireResolvedType(const ExpressionFacts& expressionFacts,
                                        const ExprAST& expr);

/** Rejects analyzed conditions that cannot be converted to a boolean. */
void checkConditionType(const ExpressionFacts& expressionFacts,
                        const ExprAST& expr);

/**
 * The value type of an analyzed block: the type of its first `return`, else
 * of its last statement when the block produces a value, else void.
 */
sun::types::TypePtr preparedBlockType(const ExpressionFacts& expressionFacts,
                                      const sun::ast::BlockExprAST& block);

/**
 * The arms of an analyzed match that can run: an arm for an enum variant an
 * earlier arm already covers is left out, and nothing after the first `_`
 * arm is included.
 */
std::vector<const sun::ast::MatchArm*> reachableMatchArms(
    const ExpressionFacts& expressionFacts,
    const sun::ast::MatchExprAST& match);

/**
 * The value type of an analyzed match: that of the first reachable arm whose
 * body does not always leave (by return, throw, break or continue), else
 * void.
 */
sun::types::TypePtr preparedMatchType(const ExpressionFacts& expressionFacts,
                                      const sun::ast::MatchExprAST& match);

/**
 * When a match produces an owned value, throws unless every reachable arm
 * that yields a value yields exactly that type.
 */
void checkOwnedMatchArmTypes(const ExpressionFacts& expressionFacts,
                             const sun::ast::MatchExprAST& match);

/**
 * When a match over a non-enum value produces an owned value, throws unless
 * every input is covered: by a `_` arm, or by `true` and `false` arms when
 * `discriminantType` is bool.
 */
void checkOwnedMatchCoverage(const ExpressionFacts& expressionFacts,
                             const sun::ast::MatchExprAST& match,
                             const sun::types::TypePtr& discriminantType);

/** The pieces of an `_is<T>(x)` test: the variable and the written type. */
struct IsGuard {
  std::string variable;
  std::string typeName;
};

/**
 * Recognizes the type-guard shape `_is<T>(x)`, where x is a plain variable:
 * a generic call of the `_is` intrinsic with one variable argument. Returns
 * nothing for any other condition, or when T is a type trait such as
 * `_Integer`, which tests a property and does not narrow to a type.
 */
std::optional<IsGuard> matchIsGuard(const ExprAST& cond);

/**
 * Throws when an owned value would be moved out of storage that must stay
 * whole: an array element, a field reached through a reference or `this`, a
 * field of a class with `deinit`, or a field of an indexed element. Anything
 * that copies or borrows on read passes.
 */
void rejectPartialMove(const ExpressionFacts& expressionFacts,
                       const ExprAST& source,
                       const sun::support::SourceLocation& loc);

}  // namespace sun::semantic_analysis
