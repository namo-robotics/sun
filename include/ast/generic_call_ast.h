// generic_call_ast.h — GenericCallAST class

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "ast/ast_fwd.h"
#include "ast/expr_ast.h"
#include "ast/type_annotation.h"

/** Defines Sun source syntax and persistent import metadata. */
namespace sun::ast {

/**
 * Generic function call: create<Type>(args...) or create<Type1, Type2>(args...)
 * Used for generic free functions like create&lt;T&gt;, destroy, etc.
 */
class GenericCallAST : public ExprAST {
  std::string functionName;  // e.g., "create", "destroy"
  std::vector<std::unique_ptr<TypeAnnotation>>
      typeArguments;                           // All type parameters
  std::vector<std::unique_ptr<ExprAST>> args;  // Function arguments

 public:
  /** Creates this syntax node and takes ownership of any supplied child
   * expressions. */
  GenericCallAST(std::string name,
                 std::vector<std::unique_ptr<TypeAnnotation>> typeArgs,
                 std::vector<std::unique_ptr<ExprAST>> arguments)
      : functionName(std::move(name)), args(std::move(arguments)) {
    typeArguments = std::move(typeArgs);
  }

  /** Returns the syntax-node kind used to dispatch tree visitors. */
  ASTNodeType getType() const override { return ASTNodeType::GENERIC_CALL; }

  /** Visits replaceable child expressions so tree passes can rewrite them in
   * place. */
  void forEachChildSlot(const ChildSlotFn& fn) override {
    for (auto& arg : args) {
      fn(arg);
    }
  }

  /** Returns a readable representation for diagnostics and debugging. */
  std::string toString() const override {
    std::string result = functionName + "<";
    if (!typeArguments.empty()) {
      for (size_t i = 0; i < typeArguments.size(); ++i) {
        if (i > 0) {
          result += ", ";
        }
        result += typeArguments[i]->toString();
      }
    }
    result += ">(";
    for (size_t i = 0; i < args.size(); ++i) {
      if (i > 0) {
        result += ", ";
      }
      result += args[i]->toString();
    }
    return result + ")";
  }

  /** Returns the function name stored by this object. */
  const std::string& getFunctionName() const { return functionName; }

  /** Provides the concrete types supplied for generic specialization. */
  const std::vector<std::unique_ptr<TypeAnnotation>>& getTypeArguments() const {
    return typeArguments;
  }

  /** Provides the ordered arguments associated with this expression. */
  const std::vector<std::unique_ptr<ExprAST>>& getArgs() const { return args; }

  /**
   * Mutable access to the argument list (used to expand variadic packs into
   * concrete args during semantic analysis).
   */
  std::vector<std::unique_ptr<ExprAST>>& getArgsMutable() { return args; }

  /** Returns the node label used in syntax-tree graph visualizations. */
  std::string dotLabel() const override {
    return "GenericCall\n" + functionName + "<...>()";
  }
};

}  // namespace sun::ast
