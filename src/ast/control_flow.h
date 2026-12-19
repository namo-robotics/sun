// control_flow.h — Questions about how control moves through an expression

#pragma once

#include "ast/ast_fwd.h"

/** Defines Sun source syntax and persistent import metadata. */
namespace sun::ast {

/**
 * True when control never falls out of `expr`: it ends in a `return` or a
 * `throw`, or is an `if` whose branches all do. Whatever such an expression
 * did cannot reach the code that follows it, so a pass that carries state
 * forward should leave it behind.
 */
bool exprDiverges(const ExprAST& expr);

}  // namespace sun::ast
