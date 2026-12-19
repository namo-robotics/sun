// expr_ast.h — Base class for all AST expression nodes

#pragma once

#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>

#include "ast/ast_common.h"
#include "ast/source_declaration.h"
#include "ast/syntax_identity.h"
#include "parsing/lexer.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/visibility.h"
#include "support/source_file.h"

/** Defines Sun source syntax and persistent import metadata. */
namespace sun::ast {
using sun::semantic_analysis::PersistentDeclarationId;
using sun::semantic_analysis::Visibility;
using sun::support::SourceFileId;

/** Base syntax node carrying source positions and persistent import metadata.
 */
class ExprAST {
  const SyntaxIdentity syntaxIdentity_ = createSyntaxIdentity();
  sun::semantic_analysis::QualifiedName importedName_;

 protected:
  SourceDeclaration sourceDeclaration_;
  SourceFileId sourceFileId_ = 0;
  /** When set, this expression IS a fully qualified module name, identified by
   * its defining bundle and original module path. For a using statement, this
   * identifies its target module instead of the statement itself.
   * Used only by variable references, qualified names, member accesses, and
   * using statements. Lookup uses this identity directly, without resolving
   * source aliases in the caller. Source spelling is kept for formatting and
   * diagnostics.
   */
  std::optional<PersistentDeclarationId> moduleDeclaration_;
  sun::support::SourceLocation location_;  // Original source location
  bool precompiled_ = false;               // True if from precompiled library
  Visibility visibility_ = Visibility::Private;  // Declaration visibility

 public:
  /** Read the original declaration name retained from imported metadata. */
  const sun::semantic_analysis::QualifiedName& getImportedName() const {
    return importedName_;
  }

  /** Preserve an imported declaration's original name across source aliases. */
  void setImportedName(sun::semantic_analysis::QualifiedName name) {
    importedName_ = std::move(name);
  }

  /** Identify this syntax object independently of allocation address or
   * analysis. */
  SyntaxIdentity syntaxIdentity() const { return syntaxIdentity_; }

  /** Destroys this object and releases its owned members. */
  virtual ~ExprAST() = default;

  /** The original module denoted by this expression or retained using target.
   */
  const std::optional<PersistentDeclarationId>& getModuleDeclaration() const {
    return moduleDeclaration_;
  }

  /** Bind a module reference without changing its source spelling. */
  void setModuleDeclaration(PersistentDeclarationId name) {
    moduleDeclaration_ = std::move(name);
  }

  /** The source unit whose imports apply to this node. */
  SourceFileId getSourceFileId() const { return sourceFileId_; }

  /** Preserve the source context when parsing or synthesizing a node. */
  void setSourceFileId(SourceFileId id) { sourceFileId_ = id; }

  /** Fill missing source identities without changing imported subtrees. */
  void inheritSourceFile(SourceFileId id);
  /** Returns the syntax-node kind used to dispatch tree visitors. */
  virtual ASTNodeType getType() const = 0;

  /**
   * Debug representation of this AST node
   */
  virtual std::string toString() const = 0;

  /**
   * Label for DOT graph visualization (includes type name)
   */
  virtual std::string dotLabel() const = 0;

  /**
   * Print to stderr (easier to call from debugger than toString())
   */
  void dump() const { std::cerr << toString() << "\n"; }

  /**
   * Clone this AST node (deep copy) via protobuf serialization roundtrip.
   * This approach is less error-prone than manual cloning as it automatically
   * handles all fields through the proto schema.
   */
  std::unique_ptr<ExprAST> clone() const;

  /**
   * Invoke fn on every direct child slot that holds a replaceable expression
   * (used by AST-rewriting passes, e.g. lowering). Strongly-typed children
   * (e.g. a BlockExprAST member) cannot be replaced, so overrides forward
   * into them instead of exposing their slot.
   */
  using ChildSlotFn = std::function<void(std::unique_ptr<ExprAST>&)>;

  /** Visits replaceable child expressions so tree passes can rewrite them in
   * place. */
  virtual void forEachChildSlot(const ChildSlotFn&) {}

  /**
   * Declaration visibility (meaningful on declaration nodes only)
   */
  Visibility getVisibility() const { return visibility_; }

  /** Sets which scopes may access this declaration. */
  void setVisibility(Visibility v) { visibility_ = v; }

  /** Reports whether this declaration is accessible outside its defining scope.
   */
  bool isPublic() const { return visibility_ == Visibility::Public; }

  /** Access persistent declaration metadata supplied by imported syntax. */
  virtual SourceDeclaration& sourceDeclaration() { return sourceDeclaration_; }

  /** Read persistent import metadata without allowing source mutation. */
  virtual const SourceDeclaration& sourceDeclaration() const {
    return sourceDeclaration_;
  }

  /**
   * Source location tracking
   */
  void setLocation(sun::support::SourceLocation loc) { location_ = loc; }

  /** Sets the source position used for diagnostics. */
  void setLocation(int line, int column) {
    location_.line = line;
    location_.column = column;
  }

  /** Returns the source position used for diagnostics. */
  const sun::support::SourceLocation& getLocation() const { return location_; }

  /** Returns the source line used to report this node in diagnostics. */
  int getLine() const { return location_.line; }

  /** Returns the source column used to report this node in diagnostics. */
  int getColumn() const { return location_.column; }

  // Convenience type checks
  /** Reports whether this syntax node represents a function definition. */
  bool isFunction() const { return getType() == ASTNodeType::FUNCTION; }

  /** Reports whether this syntax node represents a lambda expression. */
  bool isLambda() const { return getType() == ASTNodeType::LAMBDA; }

  /** Reports whether this syntax node represents a lexical block. */
  bool isBlock() const { return getType() == ASTNodeType::BLOCK; }

  /** Reports whether this syntax node represents a return statement. */
  bool isReturn() const { return getType() == ASTNodeType::RETURN; }

  /**
   * Returns true if this expression is a temporary (rvalue) that will be
   * destroyed at the end of the statement. Temporaries include:
   * - Constructor/function calls that return class values (CALL, GENERIC_CALL)
   * - Literals that produce class values
   * Named variables (VARIABLE_REFERENCE) and member accesses are NOT
   * temporaries.
   */
  bool isTemporary() const {
    ASTNodeType t = getType();
    // CALL and GENERIC_CALL produce temporaries when returning class values
    // The resolved type should be checked by the caller to confirm it's a class
    // BLOCK is the value of a block expression — string interpolation lowers
    // to one — and is owned by nobody, so it transfers like any temporary.
    // MATCH owns the selected arm's result and transfers it the same way.
    return t == ASTNodeType::CALL || t == ASTNodeType::GENERIC_CALL ||
           t == ASTNodeType::BLOCK || t == ASTNodeType::MATCH;
  }

  /**
   * Precompiled flag (for definitions loaded from .moon files)
   */
  bool isPrecompiled() const { return precompiled_; }

  /** Marks whether this node came from an already compiled library. */
  void setPrecompiled(bool value) { precompiled_ = value; }

 protected:
  /** Creates a base syntax node without a source position. */
  ExprAST() = default;

  /** Creates a base syntax node at the supplied source position. */
  explicit ExprAST(sun::support::SourceLocation loc) : location_(loc) {}
};

}  // namespace sun::ast
