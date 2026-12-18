// variable_assignment_ast.h — VariableAssignmentAST class

#pragma once

#include <memory>
#include <string>

#include "ast/expr_ast.h"
#include "semantic_analysis/qualified_name.h"

/** Defines Sun source syntax and persistent import metadata. */
namespace sun::ast {

/** An assignment that replaces the value stored in a target expression. */
class VariableAssignmentAST : public ExprAST {
  std::string name;
  std::unique_ptr<ExprAST> value;

 public:
  /** Creates this syntax node and takes ownership of any supplied child
   * expressions. */
  explicit VariableAssignmentAST(std::string name,
                                 std::unique_ptr<ExprAST> value)
      : name(std::move(name)), value(std::move(value)) {}

  /** Returns the syntax-node kind used to dispatch tree visitors. */
  ASTNodeType getType() const override {
    return ASTNodeType::VARIABLE_ASSIGNMENT;
  }

  /** Visits replaceable child expressions so tree passes can rewrite them in
   * place. */
  void forEachChildSlot(const ChildSlotFn& fn) override { fn(value); }

  /** Returns a readable representation for diagnostics and debugging. */
  std::string toString() const override {
    return name + " = " + value->toString();
  }

  /** Returns the declared name used to identify this object. */
  const std::string& getName() const { return name; }

  /** Returns the value represented by this object. */
  const ExprAST* getValue() const { return value.get(); }

  /** Returns the node label used in syntax-tree graph visualizations. */
  std::string dotLabel() const override { return "VarAssign\n" + name; }

};

}  // namespace sun::ast
