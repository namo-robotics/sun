/** @file Resolved function signatures owned by an analysis session. */
#pragma once
#include <unordered_map>

#include "ast/prototype_ast.h"
#include "semantic_analysis/capture.h"

/** Resolves declarations and checks Sun programs. */
namespace sun::semantic_analysis {
/** Lexical scope owned by the semantic context. */
struct SemanticScopeBase;

using sun::types::TypePtr;

/** The signature, captures, and defining scope selected for one prototype.
 * For example, a specialization of identity<T> retains the scope binding T;
 * its source prototype continues to describe only the written declaration.
 */
struct PrototypeSignature {
  /** Borrowed lexical context used to resolve this callable.
   * Source templates retain the scope before their own type parameters;
   * generated concrete callables may retain applied argument bindings.
   * For example, a method in Box<i32> retains the class scope binding T to i32.
   * The context's scope tree owns this scope through deferred body analysis.
   */
  SemanticScopeBase* definitionScope = nullptr;
  std::vector<sun::semantic_analysis::Capture> captures;
  std::vector<TypePtr> resolvedParamTypes;
  bool resolvedParamTypesSet = false;
  TypePtr resolvedReturnType;
  std::vector<TypePtr> resolvedVariadicTypes;
  bool resolvedVariadicTypesSet = false;

  /** Record the bindings selected for a closure in this session. */
  void setCaptures(const std::vector<sun::semantic_analysis::Capture>& value) {
    captures = value;
  }

  /** Read the computed captures, empty before closure analysis. */
  const std::vector<sun::semantic_analysis::Capture>& getCaptures() const {
    return captures;
  }

  /** Report whether analysis found a closure environment. */
  bool hasClosure() const { return !captures.empty(); }

  /** Report whether the closure depends on its creating frame. */
  bool hasRefCaptures() const {
    for (const auto& capture : captures) {
      if (capture.kind != sun::semantic_analysis::CaptureKind::ByValue) {
        return true;
      }
    }
    return false;
  }

  /**
   * Resolved types for specialized generic functions
   * Set during instantiation and read by signature and body checking
   */
  void setResolvedParamTypes(std::vector<TypePtr> types) {
    resolvedParamTypes = std::move(types);
    resolvedParamTypesSet = true;
  }

  /** Returns the parameter types selected by analysis. */
  const std::vector<TypePtr>& getResolvedParamTypes() const {
    return resolvedParamTypes;
  }

  /** Reports whether this object has resolved param types. */
  bool hasResolvedParamTypes() const { return resolvedParamTypesSet; }

  /** Updates the resolved return type stored by this object. */
  void setResolvedReturnType(TypePtr type) {
    resolvedReturnType = std::move(type);
  }

  /** Returns the resolved return type stored by this object. */
  TypePtr getResolvedReturnType() const { return resolvedReturnType; }

  /** Reports whether this object has resolved return type. */
  bool hasResolvedReturnType() const { return resolvedReturnType != nullptr; }

  /**
   * The pack's element types for this specialization, in order. An empty
   * list is still a resolved pack — the call simply passed nothing.
   */
  void setResolvedVariadicTypes(std::vector<TypePtr> types) {
    resolvedVariadicTypes = std::move(types);
    resolvedVariadicTypesSet = true;
  }

  /** Returns the concrete variadic parameter types. */
  const std::vector<TypePtr>& getResolvedVariadicTypes() const {
    return resolvedVariadicTypes;
  }

  /** Reports whether this object has resolved variadic types. */
  bool hasResolvedVariadicTypes() const { return resolvedVariadicTypesSet; }
};

/** Owns temporary signatures independently of syntax and published output. */
class PrototypeFacts {
  std::unordered_map<ast::SyntaxIdentity, PrototypeSignature> signatures_;

 public:
  /** Access the facts currently being resolved for a prototype. */
  PrototypeSignature& get(const ast::PrototypeAST& prototype) {
    return signatures_[prototype.syntaxIdentity()];
  }

  /** Read a resolved signature, or an empty record before analysis. */
  const PrototypeSignature& get(const ast::PrototypeAST& prototype) const {
    static const PrototypeSignature empty;
    const auto found = signatures_.find(prototype.syntaxIdentity());
    return found == signatures_.end() ? empty : found->second;
  }

  /** Forget a signature when explicitly preparing it for another analysis. */
  void erase(const ast::PrototypeAST& prototype) {
    signatures_.erase(prototype.syntaxIdentity());
  }

  /** Report whether this declaration still requires generic specialization. */
  bool isTemplate(const ast::PrototypeAST& prototype) const {
    return prototype.isGeneric() ||
           (prototype.hasVariadicParam() &&
            !get(prototype).hasResolvedVariadicTypes());
  }
};
}  // namespace sun::semantic_analysis
