// prototype_ast.h — PrototypeAST class (function signature)

#pragma once

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/source_declaration.h"
#include "ast/syntax_identity.h"
#include "ast/type_annotation.h"
#include "semantic_analysis/qualified_name.h"
#include "support/source_location.h"

/** Defines Sun source syntax and persistent import metadata. */
namespace sun::ast {

/**
 * Top-level nodes (not derived from ExprAST)
 */
class PrototypeAST {
  const SyntaxIdentity syntaxIdentity_ = createSyntaxIdentity();
  sun::semantic_analysis::QualifiedName importedName_;
  std::string Name;  // Source name as written by user (for error messages)
  std::vector<TypeParameter> typeParameters;  // Generic type params: <T, U: X>
  // Lifetime params: <'a, T> declares 'a. Kept apart from typeParameters so
  // generic arity, inference and specialization never see lifetimes - they
  // are erased before codegen and never mint a specialization.
  std::vector<LifetimeParameter> lifetimeParameters;
  std::vector<std::pair<std::string, TypeAnnotation>> args;
  std::optional<TypeAnnotation> returnType;
  std::vector<std::string> refCaptureNames;  // Declared [ref x, ...] list
  // The subset of refCaptureNames written `[const ref x]`: a read-only
  // borrow, so several lambdas may capture the same variable
  std::vector<std::string> constRefCaptureNames;
  // Names written in the capture list without `ref`: the closure owns them.
  // A compound value moves in and is dropped with the closure's scope.
  std::vector<std::string> ownedCaptureNames;
  std::optional<VariadicParam> variadicParam_;  // Trailing `args...` pack
  bool cVariadic_ = false;     // C-style trailing `...` (extern declarations)
  bool unsafeMethod_ = false;  // Calls require an unsafe block.
  bool constMethod_ = false;   // `const method`: `this` is immutable
  std::optional<std::string> linkName_;    // `as "c_symbol"` override
  sun::support::SourceLocation location_;  // Source span of the signature
  std::string doc_;  // Comment written above the declaration

  SourceDeclaration sourceDeclaration_;

 public:
  /** Read the original declaration name retained from imported metadata. */
  const sun::semantic_analysis::QualifiedName& getImportedName() const {
    return importedName_;
  }

  /** Preserve an imported declaration's original name across source aliases. */
  void setImportedName(sun::semantic_analysis::QualifiedName name) {
    importedName_ = std::move(name);
  }

  /** Identify this syntax instance independently of its storage address. */
  SyntaxIdentity syntaxIdentity() const { return syntaxIdentity_; }

  /** Creates this syntax node and takes ownership of any supplied child
   * expressions. */
  PrototypeAST(std::string Name,
               std::vector<std::pair<std::string, TypeAnnotation>> args,
               std::optional<TypeAnnotation> retType = std::nullopt,
               std::vector<TypeParameter> typeParams = {},
               std::optional<VariadicParam> variadicParam = std::nullopt)
      : Name(std::move(Name)),
        typeParameters(std::move(typeParams)),
        args(std::move(args)),
        returnType(std::move(retType)),
        variadicParam_(std::move(variadicParam)) {}

  /**
   * Names declared in the lambda's [ref x, ...] capture list (parser-derived
   * source of truth for capture checking)
   */
  void setRefCaptureNames(std::vector<std::string> names) {
    refCaptureNames = std::move(names);
  }

  /** Returns the names of borrowed captures. */
  const std::vector<std::string>& getRefCaptureNames() const {
    return refCaptureNames;
  }

  /** Updates the names of captures borrowed without write access. */
  void setConstRefCaptureNames(std::vector<std::string> names) {
    constRefCaptureNames = std::move(names);
  }

  /** Returns the names of captures borrowed without write access. */
  const std::vector<std::string>& getConstRefCaptureNames() const {
    return constRefCaptureNames;
  }

  /**
   * True if `name` was written `[const ref name]` rather than `[ref name]`
   */
  bool isConstRefCapture(const std::string& name) const {
    return std::find(constRefCaptureNames.begin(), constRefCaptureNames.end(),
                     name) != constRefCaptureNames.end();
  }

  /** Updates the names of captures whose ownership was transferred. */
  void setOwnedCaptureNames(std::vector<std::string> names) {
    ownedCaptureNames = std::move(names);
  }

  /** Returns the names of captures whose ownership was transferred. */
  const std::vector<std::string>& getOwnedCaptureNames() const {
    return ownedCaptureNames;
  }

  /**
   * True if `name` was written in the capture list without `ref`
   */
  bool isOwnedCapture(const std::string& name) const {
    return std::find(ownedCaptureNames.begin(), ownedCaptureNames.end(),
                     name) != ownedCaptureNames.end();
  }

  /** Returns the syntax-node kind used to dispatch tree visitors. */
  ASTNodeType getType() const { return ASTNodeType::PROTOTYPE; }

  /** Returns the declared name used to identify this object. */
  const std::string& getName() const { return Name; }

  /** Updates the name stored by this object. */
  void setName(std::string name) { Name = std::move(name); }

  /** Sets the source position used for diagnostics. */
  void setLocation(sun::support::SourceLocation loc) {
    location_ = std::move(loc);
  }

  /** Returns the source position used for diagnostics. */
  const sun::support::SourceLocation& getLocation() const { return location_; }

  /**
   * Comment written above the function (see doc_comments.h)
   */
  const std::string& getDoc() const { return doc_; }

  /** Stores the source documentation comment for this declaration. */
  void setDoc(std::string doc) { doc_ = std::move(doc); }

  /** Access persistent declaration metadata supplied by imported syntax. */
  SourceDeclaration& sourceDeclaration() { return sourceDeclaration_; }

  /** Read persistent import metadata without allowing source mutation. */
  const SourceDeclaration& sourceDeclaration() const {
    return sourceDeclaration_;
  }

  /**
   * Lifetime parameter support
   */
  void setLifetimeParameters(std::vector<LifetimeParameter> params) {
    lifetimeParameters = std::move(params);
  }

  /** Provides the declared lifetime parameters used to check borrowed values.
   */
  const std::vector<LifetimeParameter>& getLifetimeParameters() const {
    return lifetimeParameters;
  }

  /**
   * Generic method support
   */
  const std::vector<TypeParameter>& getTypeParameters() const {
    return typeParameters;
  }

  /** Returns the names used to bind generic arguments during specialization. */
  std::vector<std::string> getTypeParameterNames() const {
    return typeParameterNames(typeParameters);
  }

  /** Reports whether this declaration still has unbound type parameters. */
  bool isGeneric() const { return !typeParameters.empty(); }

  /** Removes generic parameters after a declaration is specialized. */
  void clearTypeParameters() { typeParameters.clear(); }

  /** Provides the ordered arguments associated with this expression. */
  const std::vector<std::pair<std::string, TypeAnnotation>>& getArgs() const {
    return args;
  }

  /** Returns the modifiable argument expressions. */
  std::vector<std::pair<std::string, TypeAnnotation>>& getMutableArgs() {
    return args;
  }

  /** Returns the parameter names. */
  std::vector<std::string> getArgNames() const {
    std::vector<std::string> names;
    for (const auto& [name, type] : args) {
      names.push_back(name);
    }
    return names;
  }

  /** Returns the written annotation for the function result. */
  const std::optional<TypeAnnotation>& getReturnType() const {
    return returnType;
  }

  /** Reports whether this object has return type. */
  bool hasReturnType() const { return returnType.has_value(); }

  /**
   * Set the return type annotation while parsing or synthesizing syntax
   */
  void setReturnType(TypeAnnotation type) { returnType = std::move(type); }

  /**
   * The trailing `args...` pack, when the signature declares one. Callers
   * that only want a piece of it have the three shorthands below.
   */
  bool hasVariadicParam() const { return variadicParam_.has_value(); }

  /** Returns the variadic parameter declaration. */
  const VariadicParam& getVariadicParam() const { return *variadicParam_; }

  /**
   * The pack's name, or empty when the signature declares no pack.
   */
  const std::string& getVariadicParamName() const {
    static const std::string none;
    return variadicParam_ ? variadicParam_->name : none;
  }

  /** Reports whether this object has variadic type annotation. */
  bool hasVariadicTypeAnnotation() const {
    return variadicParam_ && variadicParam_->hasTypeAnnotation();
  }

  /** Returns the variadic parameter type annotation. */
  const TypeAnnotation& getVariadicTypeAnnotation() const {
    return *variadicParam_->typeAnnotation;
  }

  /**
   * C-style trailing varargs: `fn(fmt: raw_ptr<u8>, ...)`. Unrelated to the
   * named `args...` pack above — this one binds no name and only affects the
   * LLVM function type's isVarArg flag. Extern declarations only.
   */
  bool isCVariadic() const { return cVariadic_; }

  /** Updates the C variadic-call setting. */
  void setCVariadic(bool v) { cVariadic_ = v; }

  /** Whether callers must uphold this method's safety contract. */
  bool isUnsafeMethod() const { return unsafeMethod_; }

  /** Mark a method as requiring an unsafe block at each call. */
  void setUnsafeMethod(bool v) { unsafeMethod_ = v; }

  /**
   * A class/interface method declared `const method`: its body may not
   * change `this`, and it may be called on a constant receiver.
   */
  bool isConstMethod() const { return constMethod_; }

  /** Marks whether the method receives its object without write access. */
  void setConstMethod(bool v) { constMethod_ = v; }

  /**
   * Explicit C symbol from `extern function sunName(...) T as "c_name";`.
   * Lets a Sun-side name differ from the symbol actually linked against.
   */
  bool hasLinkName() const { return linkName_.has_value(); }

  /** Updates the link name stored by this object. */
  void setLinkName(std::string name) { linkName_ = std::move(name); }

  /**
   * The symbol to emit: the `as` name when given, otherwise the Sun name.
   */
  const std::string& getLinkName() const {
    return linkName_.has_value() ? *linkName_ : Name;
  }

  /**
   * Check if this function can throw (declared with "throws")
   */
  bool canThrow() const {
    return returnType.has_value() && returnType->canError;
  }

  /**
   * Clone the prototype via protobuf serialization (deep copy)
   */
  std::unique_ptr<PrototypeAST> clone() const;
};

}  // namespace sun::ast
