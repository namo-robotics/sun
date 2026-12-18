/** @file Persistent declaration metadata retained by imported syntax. */
#pragma once
#include "ast/syntax_identity.h"
#include "semantic_analysis/declaration_id.h"

/** Defines Sun source syntax and imported declaration headers. */
namespace sun::ast {
/** Identifies a source declaration without storing session-local analysis.
 * For example, an imported function retains its original persistent identity;
 * each analysis session independently assigns its local declaration IDs.
 */
struct SourceDeclaration {
  std::optional<semantic_analysis::LibraryDeclarationIdentity> imported;

 private:
  SyntaxIdentity key_ = createSyntaxIdentity();

 public:
  /** Create an unbound source declaration. */
  SourceDeclaration() = default;

  /** Copy persistent metadata into a distinct source declaration. */
  SourceDeclaration(const SourceDeclaration& other)
      : imported(other.imported) {}

  /** Replace persistent metadata while keeping this source object's identity.
   */
  SourceDeclaration& operator=(const SourceDeclaration& other) {
    imported = other.imported;
    return *this;
  }

  /** Transfer source metadata and identity when its owning syntax moves. */
  SourceDeclaration(SourceDeclaration&&) = default;
  /** Transfer source metadata and identity during syntax ownership changes. */
  SourceDeclaration& operator=(SourceDeclaration&&) = default;

  /** Identify this source declaration independently of its storage address. */
  SyntaxIdentity syntaxIdentity() const { return key_; }
};
}  // namespace sun::ast
