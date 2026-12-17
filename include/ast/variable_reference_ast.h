// variable_reference_ast.h — VariableReferenceAST class

#pragma once

#include <memory>
#include <string>

#include "ast/expr_ast.h"
#include "semantic_analysis/qualified_name.h"

/** Defines Sun source syntax and persistent import metadata. */
namespace sun::ast {

/** A reference to a named variable resolved during semantic analysis. */
class VariableReferenceAST : public ExprAST {
  std::string Name;

 public:
  /** Creates this syntax node and takes ownership of any supplied child
   * expressions. */
  explicit VariableReferenceAST(std::string Name) : Name(std::move(Name)) {}

  /** Returns the syntax-node kind used to dispatch tree visitors. */
  ASTNodeType getType() const override {
    return ASTNodeType::VARIABLE_REFERENCE;
  }

  /** Returns a readable representation for diagnostics and debugging. */
  std::string toString() const override { return Name; }

  /** Returns the node label used in syntax-tree graph visualizations. */
  std::string dotLabel() const override { return "VarRef\n" + Name; }

  /** Returns the declared name used to identify this object. */
  const std::string& getName() const { return Name; }

};

}  // namespace sun::ast
