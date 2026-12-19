// declarations.h — Finding the node under the cursor and the declaration a
// symbol names. Shared by the language server's hover and go-to-definition.

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ast/block_expr_ast.h"
#include "ast/type_annotation.h"
#include "lsp/semantic_queries.h"
#include "support/source_location.h"

/** Provides compiler-backed editor features through the language server
 * protocol. */
namespace sun::lsp {
using sun::ast::BlockExprAST;
using sun::ast::ExprAST;

/**
 * Canonical form of a path that exists on disk; other paths are unchanged
 */
std::string normalizePath(const std::string& path);

/** Reports whether a source span contains the requested byte offset. */
bool spanContains(const sun::support::SourceLocation& loc, int offset);

/**
 * Text covered by a span, or empty when the span is missing or out of range
 */
std::string sliceSpan(const std::string& source,
                      const sun::support::SourceLocation& loc);

// ---------------------------------------------------------------------------
// Locating the node under the cursor
// ---------------------------------------------------------------------------

/**
 * Descends to the innermost node containing the offset, keeping its ancestors
 */
class NodeFinder {
 public:
  /** Selects the document and byte offset to search in a syntax tree. */
  NodeFinder(std::string documentPath, int offset)
      : documentPath_(std::move(documentPath)), offset_(offset) {}

  /**
   * Ancestors of the innermost node, outermost first
   */
  const std::vector<const ExprAST*>& chain() const { return chain_; }

  /**
   * True when the subtree rooted at node covers the offset
   */
  bool visit(const ExprAST& node);

 private:
  /** Reports whether a source position belongs to the requested editor
   * document. */
  bool isDocumentFile(const sun::support::SourceLocation& loc);

  std::string documentPath_;
  int offset_;
  std::unordered_map<std::string, bool> fileMatches_;
  std::vector<const ExprAST*> chain_;
};

/**
 * The original syntax node under the cursor with its ancestors, outermost
 * first.
 */
struct Target {
  std::vector<const ExprAST*> chain;

  /** Returns the syntax node selected at the requested source offset. */
  const ExprAST& node() const { return *chain.back(); }
};

/**
 * Original syntax chain at the offset, including generic template bodies.
 */
std::optional<Target> locate(const BlockExprAST& program,
                             const std::string& documentPath, int offset);

// ---------------------------------------------------------------------------
// Finding the declaration behind a symbol
// ---------------------------------------------------------------------------

/**
 * A declaration found for a symbol: where it is, and the comment stored on
 * it when the tree carries one (declarations loaded from a bundle). When the
 * stored comment is empty, the source at the location is consulted.
 */
struct Declaration {
  sun::support::SourceLocation location;
  std::string doc;
  const ExprAST* node = nullptr;  // Declaring node, when there is one
  // Declared name; empty when `location` already is the name token (a field,
  // a variant, a match binding)
  std::string name;
};

/** Reports whether the syntax-node kind introduces a declaration. */
bool isDefinition(sun::ast::ASTNodeType kind);

/**
 * Name a module-level declaration is known by, or empty for other nodes
 */
std::string declarationName(const ExprAST& node);

/** Extracts declaration information from a syntax node. */
Declaration declarationOf(const ExprAST& node);

/**
 * Module-level declaration with this written name, optionally qualified by
 * modules.
 */
const ExprAST* findDeclaration(const BlockExprAST& program,
                               const std::string& name);

/** Find source syntax for the nominal declaration behind a semantic type. */
const ExprAST* findTypeDefinition(const BlockExprAST& program,
                                  const SemanticQueries& queries,
                                  semantic::TypeId type);

/** Resolve a published declaration to its original source location and syntax.
 */
std::optional<Declaration> semanticDeclaration(const BlockExprAST& program,
                                               const SemanticQueries& queries,
                                               semantic::DeclarationId id);

/**
 * A member (method, field or variant) inside a definition
 */
std::optional<Declaration> findMember(const ExprAST& definition,
                                      const std::string& member);

/**
 * Declaration of a local name visible at `node`: the closest earlier
 * `var`/`const`/`ref` in an enclosing block, or an enclosing loop variable.
 * Parameters have no declaration of their own and yield nothing.
 */
std::optional<Declaration> findLocalDeclaration(
    const std::vector<const ExprAST*>& chain, const ExprAST& node,
    const std::string& name);

/**
 * Where the symbol under `node` was declared, using semantic source mappings
 * and written syntax when analysis has not reached that source yet.
 */
std::optional<Declaration> findDeclarationOf(
    const BlockExprAST& program, const SemanticQueries& queries,
    const std::vector<const ExprAST*>& chain, const ExprAST& node);

/**
 * The member behind `object.member`: a module item, field, method, or variant
 * selected through the object's semantic type. A match pattern's object carries
 * no type, so a bare name there is looked up as a type.
 */
std::optional<Declaration> findMemberDeclaration(const BlockExprAST& program,
                                                 const SemanticQueries& queries,
                                                 const ExprAST& object,
                                                 const std::string& member);

/**
 * The nearest enclosing function or lambda declaring `name` as a parameter
 */
std::optional<Declaration> findParameter(
    const std::vector<const ExprAST*>& chain, const std::string& name);

/**
 * The declaration a name-bearing node refers to: a local, a parameter, or
 * what findDeclarationOf finds. Used for the cursor and for every candidate
 * reference alike, so both land on the same declaration.
 */
std::optional<Declaration> resolveSymbol(
    const BlockExprAST& program, const SemanticQueries& queries,
    const std::vector<const ExprAST*>& chain, const ExprAST& node);

/**
 * The declaration for a cursor on a definition's own header: the definition,
 * or the field, variant, parameter or binding written there
 */
std::optional<Declaration> ownDeclaration(const ExprAST& node, int offset,
                                          const std::string& source);

/**
 * The declaration behind the node under the cursor
 */
std::optional<Declaration> declarationUnder(const BlockExprAST& program,
                                            const SemanticQueries& queries,
                                            const Target& target, int offset,
                                            const std::string& source);

/**
 * Where the symbol at byteOffset was declared: the type a written annotation
 * names, else the declaration behind the node under the cursor
 */
std::optional<Declaration> findDeclarationAt(const BlockExprAST& program,
                                             const SemanticQueries& queries,
                                             const std::string& documentPath,
                                             const std::string& source,
                                             int byteOffset);

/**
 * Text of the file a declaration lives in: the document itself, or a file
 * registered during compilation (another file of the same manifest); empty
 * when neither
 */
std::string sourceFor(const sun::support::SourceLocation& declaration,
                      const std::string& documentPath,
                      const std::string& documentSource);

/**
 * Every annotation written on a node: parameter and return types, a
 * variable's or loop variable's type, field and payload types, type
 * arguments, catch binding types
 */
using AnnotationFn = std::function<void(const sun::ast::TypeAnnotation&)>;
/** Visits type annotations directly associated with a syntax node. */
void forEachAnnotation(const ExprAST& node, const AnnotationFn& fn);

/**
 * The annotation under the cursor among those written on a node, or null
 */
const sun::ast::TypeAnnotation* annotationIn(const ExprAST& node, int offset);

/**
 * The user-defined type an annotation names, looking through `ref`,
 * pointer and array wrappers when their element has no span of its own
 */
const ExprAST* findAnnotatedType(const BlockExprAST& program,
                                 const sun::ast::TypeAnnotation& annotation);

}  // namespace sun::lsp
