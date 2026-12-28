// scope_tree_generator.h — Generate interactive HTML visualization of scope
// tree

#pragma once

#include <map>
#include <string>

#include "semantic_analysis/semantic_scope.h"

/** Produces readable views of syntax trees and semantic scopes. */
namespace sun::debug {

/**
 * Generates an interactive HTML visualization of the semantic scope tree.
 * Usage:
 *   ScopeTreeGenerator gen;
 *   std::string html = gen.generateHtml(rootScope, analysis);
 */
class ScopeTreeGenerator {
 public:
  /**
   * Generate HTML for retained scopes and their prepared aliases.
   * For example, module aliases are rendered beside their definition scopes.
   * @param root Root of the retained lexical scope tree.
   * @param analysis Session holding alias bindings and prepared targets.
   * @return Interactive HTML; rendering does not modify scopes or bindings.
   */
  std::string generateHtml(
      const sun::semantic_analysis::SemanticScope& root,
      const sun::semantic_analysis::SemanticAnalysisState& analysis);

 private:
  /** Prepared aliases grouped by their retained definition scope for rendering.
   */
  using AliasViews = std::map<const sun::semantic_analysis::SemanticScope*,
                              std::map<std::string, sun::types::TypePtr>>;

  /**
   * Generate JSON representation of a scope (recursive)
   */
  std::string generateJson(const sun::semantic_analysis::SemanticScope& scope,
                           const AliasViews& aliases, int indent = 0);

  /**
   * Convert ScopeType enum to string
   */
  static std::string scopeTypeToString(sun::semantic_analysis::ScopeType type);

  /**
   * Escape special characters for JSON strings
   */
  static std::string escapeJson(const std::string& s);

  /**
   * Get the HTML template with embedded CSS and JavaScript
   */
  static std::string getHtmlTemplate();
};

}  // namespace sun::debug
