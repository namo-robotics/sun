/** @file Retains declaration names independently of body checking facts. */
#pragma once

#include <unordered_map>
#include <utility>

#include "ast/syntax_identity.h"
#include "semantic_analysis/qualified_name.h"

/** Resolves declarations and checks the meaning of Sun programs. */
namespace sun::semantic_analysis {

/** Owns source and generated declaration names for an analysis session.
 * For example, clearing a function body's inferred types leaves its prepared
 * qualified name intact. Imported syntax supplies a name when no local name
 * has been assigned. Construction and access currently require serial analysis.
 */
class DeclarationNames {
  std::unordered_map<ast::SyntaxIdentity, QualifiedName> names_;

 public:
  /** Read the prepared name, falling back to an imported declaration's name.
   * @param syntax Declaration syntax or a callable prototype.
   * @return Name retained by this session or the borrowed syntax.
   */
  template <typename Syntax>
  const QualifiedName& name(const Syntax& syntax) const {
    const auto found = names_.find(syntax.syntaxIdentity());
    if (found != names_.end() && !found->second.empty()) {
      return found->second;
    }
    return syntax.getImportedName();
  }

  /** Assign a declaration's name without changing source or import metadata.
   * @param syntax Declaration syntax or a callable prototype.
   * @param name Qualified name retained for subsequent declaration lookup.
   */
  template <typename Syntax>
  void setName(const Syntax& syntax, QualifiedName name) {
    names_[syntax.syntaxIdentity()] = std::move(name);
  }

  /** Whether preparation or import metadata supplies a declaration name. */
  template <typename Syntax>
  bool hasName(const Syntax& syntax) const {
    return !name(syntax).empty();
  }
};

}  // namespace sun::semantic_analysis
