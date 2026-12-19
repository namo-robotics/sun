// member_access_ast.h — MemberAccessAST class

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "ast/expr_ast.h"
#include "ast/type_annotation.h"

/** Defines Sun source syntax and persistent import metadata. */
namespace sun::ast {

/**
 * Member access expression: object.fieldName or object.methodName
 * For method calls, this is wrapped in CallExprAST
 * For generic method calls like object.method&lt;T&gt;(), typeArguments will be
 * populated
 */
class MemberAccessAST : public ExprAST {
  std::unique_ptr<ExprAST> object;  // The object being accessed
  std::string memberName;           // The field or method name
  std::vector<std::unique_ptr<TypeAnnotation>>
      typeArguments;  // Generic type arguments for methods

 public:
  /** Creates this syntax node and takes ownership of any supplied child
   * expressions. */
  MemberAccessAST(std::unique_ptr<ExprAST> obj, std::string member,
                  std::vector<std::unique_ptr<TypeAnnotation>> typeArgs = {})
      : object(std::move(obj)),
        memberName(std::move(member)),
        typeArguments(std::move(typeArgs)) {}

  /** Returns the syntax-node kind used to dispatch tree visitors. */
  ASTNodeType getType() const override { return ASTNodeType::MEMBER_ACCESS; }

  /** Returns a readable representation for diagnostics and debugging. */
  std::string toString() const override {
    std::string result = object->toString() + "." + memberName;
    if (!typeArguments.empty()) {
      result += "<";
      for (size_t i = 0; i < typeArguments.size(); ++i) {
        if (i > 0) {
          result += ", ";
        }
        result += typeArguments[i]->toString();
      }
      result += ">";
    }
    return result;
  }

  /** Provides the receiver expression used for member access. */
  const ExprAST* getObject() const { return object.get(); }

  /** Visits replaceable child expressions so tree passes can rewrite them in
   * place. */
  void forEachChildSlot(const ChildSlotFn& fn) override { fn(object); }

  /** Transfers ownership of the receiver expression to the caller. */
  std::unique_ptr<ExprAST> releaseObject() { return std::move(object); }

  /** Returns the member name to resolve on the receiver. */
  const std::string& getMemberName() const { return memberName; }

  /** Reports whether this object has type arguments. */
  bool hasTypeArguments() const { return !typeArguments.empty(); }

  /** Provides the concrete types supplied for generic specialization. */
  const std::vector<std::unique_ptr<TypeAnnotation>>& getTypeArguments() const {
    return typeArguments;
  }

  /** Returns the node label used in syntax-tree graph visualizations. */
  std::string dotLabel() const override {
    return "MemberAccess\n." + memberName;
  }
};

}  // namespace sun::ast
