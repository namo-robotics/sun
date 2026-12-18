// member_assignment_ast.h — MemberAssignmentAST class

#pragma once

#include <memory>
#include <string>

#include "ast/expr_ast.h"

/** Defines Sun source syntax and persistent import metadata. */
namespace sun::ast {

/**
 * Member assignment: object.field = value
 */
class MemberAssignmentAST : public ExprAST {
  std::unique_ptr<ExprAST> object;  // The object (can be 'this' or any expr)
  std::string memberName;           // The field name
  std::unique_ptr<ExprAST> value;   // The value to assign

 public:
  /** Creates this syntax node and takes ownership of any supplied child
   * expressions. */
  MemberAssignmentAST(std::unique_ptr<ExprAST> obj, std::string member,
                      std::unique_ptr<ExprAST> val)
      : object(std::move(obj)),
        memberName(std::move(member)),
        value(std::move(val)) {}

  /** Returns the syntax-node kind used to dispatch tree visitors. */
  ASTNodeType getType() const override {
    return ASTNodeType::MEMBER_ASSIGNMENT;
  }

  /** Visits replaceable child expressions so tree passes can rewrite them in
   * place. */
  void forEachChildSlot(const ChildSlotFn& fn) override {
    fn(object);
    fn(value);
  }

  /** Returns a readable representation for diagnostics and debugging. */
  std::string toString() const override {
    return object->toString() + "." + memberName + " = " + value->toString();
  }

  /** Provides the receiver expression used for member access. */
  const ExprAST* getObject() const { return object.get(); }

  /** Returns the member name to resolve on the receiver. */
  const std::string& getMemberName() const { return memberName; }

  /** Returns the value represented by this object. */
  const ExprAST* getValue() const { return value.get(); }

  /** Returns the node label used in syntax-tree graph visualizations. */
  std::string dotLabel() const override {
    return "MemberAssign\n." + memberName;
  }

};

}  // namespace sun::ast
