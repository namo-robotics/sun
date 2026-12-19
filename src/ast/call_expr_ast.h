// call_expr_ast.h — CallExprAST class

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "ast/expr_ast.h"
#include "types/types.h"

/** Defines Sun source syntax and persistent import metadata. */
namespace sun::ast {

// Forward declaration for dotLabel()
class MemberAccessAST;
class VariableReferenceAST;

/**
 * Unified call expression - callee is any expression that evaluates to a
 * function This handles both direct calls (foo(x)) and indirect calls
 * (myFuncVar(x))
 */
class CallExprAST : public ExprAST {
 protected:
  std::unique_ptr<ExprAST> Callee;  // Expression that evaluates to a function
  std::vector<std::unique_ptr<ExprAST>> Args;

 public:
  /** Creates this syntax node and takes ownership of any supplied child
   * expressions. */
  CallExprAST(std::unique_ptr<ExprAST> Callee,
              std::vector<std::unique_ptr<ExprAST>> Args)
      : Callee(std::move(Callee)), Args(std::move(Args)) {}

  /** Returns the syntax-node kind used to dispatch tree visitors. */
  ASTNodeType getType() const override { return ASTNodeType::CALL; }

  /** Returns a readable representation for diagnostics and debugging. */
  std::string toString() const override {
    std::string result = Callee->toString() + "(";
    for (size_t i = 0; i < Args.size(); ++i) {
      if (i > 0) {
        result += ", ";
      }
      result += Args[i]->toString();
    }
    return result + ")";
  }

  /** Returns the callee stored by this object. */
  const ExprAST* getCallee() const { return Callee.get(); }

  /** Provides the ordered arguments associated with this expression. */
  const std::vector<std::unique_ptr<ExprAST>>& getArgs() const { return Args; }

  /**
   * Mutable access to the argument list (used to expand variadic packs into
   * concrete args during semantic analysis).
   */
  std::vector<std::unique_ptr<ExprAST>>& getArgsMutable() { return Args; }

  /** Visits replaceable child expressions so tree passes can rewrite them in
   * place. */
  void forEachChildSlot(const ChildSlotFn& fn) override {
    fn(Callee);
    for (auto& arg : Args) {
      fn(arg);
    }
  }

  /** Returns the node label used in syntax-tree graph visualizations. */
  std::string dotLabel() const override;
};

}  // namespace sun::ast
