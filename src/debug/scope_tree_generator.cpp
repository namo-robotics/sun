// scope_tree_generator.cpp — Generate interactive HTML visualization of scope
// tree

#include "debug/scope_tree_generator.h"

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/semantic_analysis_state.h"
#include "semantic_analysis/semantic_scope.h"
#include "support/sun_path.h"

using sun::semantic_analysis::ScopeType;

/** Produces readable views of syntax trees and semantic scopes. */
namespace sun::debug {

std::string ScopeTreeGenerator::generateHtml(
    const sun::semantic_analysis::SemanticScope& root,
    const sun::semantic_analysis::SemanticAnalysisState& analysis) {
  AliasViews aliases;
  for (const auto& [declaration, type] : analysis.preparedTypeDeclarations) {
    const auto& record =
        analysis.declarationRegistry.getDeclarationRecord(declaration);
    const auto* scope =
        analysis.getDeclarationConstruction(declaration).definitionScope;
    if (scope && !record.name.empty()) {
      aliases[scope].emplace(record.name, type);
    }
  }
  std::string json = generateJson(root, aliases);
  std::string html = getHtmlTemplate();

  // Replace placeholder with actual JSON data
  const std::string placeholder = "/* SCOPE_JSON_DATA */";
  size_t pos = html.find(placeholder);
  if (pos != std::string::npos) {
    html.replace(pos, placeholder.length(), json);
  }

  return html;
}

std::string ScopeTreeGenerator::scopeTypeToString(ScopeType type) {
  switch (type) {
    case ScopeType::File:
      return "File";
    case ScopeType::Global:
      return "Global";
    case ScopeType::Module:
      return "Module";
    case ScopeType::Import:
      return "Import";
    case ScopeType::Class:
      return "Class";
    case ScopeType::Interface:
      return "Interface";
    case ScopeType::Function:
      return "Function";
    case ScopeType::Block:
      return "Block";
    case ScopeType::Parameters:
      return "Parameters";
    default:
      return "Unknown";
  }
}

std::string ScopeTreeGenerator::escapeJson(const std::string& s) {
  std::string result;
  result.reserve(s.size() + 10);
  for (char c : s) {
    switch (c) {
      case '"':
        result += "\\\"";
        break;
      case '\\':
        result += "\\\\";
        break;
      case '\n':
        result += "\\n";
        break;
      case '\r':
        result += "\\r";
        break;
      case '\t':
        result += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(c) < 32) {
          // Control character - escape as unicode
          char buf[8];
          snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
          result += buf;
        } else {
          result += c;
        }
    }
  }
  return result;
}

std::string ScopeTreeGenerator::generateJson(
    const sun::semantic_analysis::SemanticScope& scope,
    const AliasViews& aliases, int indent) {
  std::ostringstream out;
  std::string pad(indent, ' ');
  std::string pad2(indent + 2, ' ');
  std::string pad4(indent + 4, ' ');

  out << "{\n";

  // Scope type
  out << pad2 << "\"type\": \"" << scopeTypeToString(scope.getType()) << "\"";

  // Always output scopeName and scopeKey for full transparency
  if (!scope.scopeName.empty()) {
    out << ",\n"
        << pad2 << "\"scopeName\": \"" << escapeJson(scope.scopeName) << "\"";
  }
  if (!scope.scopePath.empty()) {
    out << ",\n"
        << pad2 << "\"scopeKey\": \""
        << escapeJson(
               sun::semantic_analysis::QualifiedName::joinPath(scope.scopePath))
        << "\"";
  }

  // For class scopes, show the source name
  if (auto* classScope = scope.asClass()) {
    if (!classScope->classBaseName.empty()) {
      out << ",\n"
          << pad2 << "\"className\": \""
          << escapeJson(classScope->classBaseName) << "\"";
    }
  }

  // For interface scopes, show the source name
  if (auto* ifaceScope = scope.asInterface()) {
    if (!ifaceScope->interfaceBaseName.empty()) {
      out << ",\n"
          << pad2 << "\"interfaceName\": \""
          << escapeJson(ifaceScope->interfaceBaseName) << "\"";
    }
  }

  // For function scopes, also show the function signature
  if (auto* funcScope = scope.asFunction()) {
    if (!funcScope->functionSignature.empty()) {
      out << ",\n"
          << pad2 << "\"functionSignature\": \""
          << escapeJson(funcScope->functionSignature) << "\"";
    }

    // For function scopes, show the qualified source name
    if (!funcScope->functionName.baseName.empty()) {
      out << ",\n"
          << pad2 << "\"functionName\": \""
          << escapeJson(funcScope->functionName.display()) << "\"";
    }

    // Function can throw
    if (funcScope->functionCanThrow) {
      out << ",\n" << pad2 << "\"canThrow\": true";
    }
  }

  // Unsafe context
  if (scope.inUnsafeContext) {
    out << ",\n" << pad2 << "\"unsafe\": true";
  }

  // External flag
  if (scope.isExternal) {
    out << ",\n" << pad2 << "\"external\": true";
  }

  // Variables
  if (!scope.variables.empty()) {
    out << ",\n" << pad2 << "\"variables\": {";
    bool first = true;
    for (const auto& [name, info] : scope.variables) {
      if (!first) {
        out << ",";
      }
      out << "\n"
          << pad4 << "\"" << escapeJson(name) << "\": {"
          << "\"type\": \""
          << (info.type ? escapeJson(info.type->toString()) : "unknown") << "\""
          << ", \"isGlobal\": " << (info.isGlobal ? "true" : "false")
          << ", \"isParam\": " << (info.isFunctionParam ? "true" : "false")
          << "}";
      first = false;
    }
    out << "\n" << pad2 << "}";
  }

  // Namespaced variables
  if (!scope.namespacedVariables.empty()) {
    out << ",\n" << pad2 << "\"namespacedVariables\": {";
    bool first = true;
    for (const auto& [name, info] : scope.namespacedVariables) {
      if (!first) {
        out << ",";
      }
      out << "\n"
          << pad4 << "\"" << escapeJson(name) << "\": {"
          << "\"type\": \""
          << (info.type ? escapeJson(info.type->toString()) : "unknown") << "\""
          << "}";
      first = false;
    }
    out << "\n" << pad2 << "}";
  }

  // Note: Functions, classes, interfaces, enums are not listed here
  // as they appear as child scope nodes in the tree. The info is shown
  // on the scope node header itself.

  // Type parameters
  if (!scope.typeParameters.empty()) {
    out << ",\n" << pad2 << "\"typeParameters\": {";
    bool first = true;
    for (const auto& [name, type] : scope.typeParameters) {
      if (!first) {
        out << ",";
      }
      out << "\n"
          << pad4 << "\"" << escapeJson(name) << "\": \""
          << (type ? escapeJson(type->toString()) : "?") << "\"";
      first = false;
    }
    out << "\n" << pad2 << "}";
  }

  // Type aliases
  if (const auto found = aliases.find(&scope); found != aliases.end()) {
    out << ",\n" << pad2 << "\"typeAliases\": {";
    bool first = true;
    for (const auto& [name, type] : found->second) {
      if (!first) {
        out << ",";
      }
      out << "\n"
          << pad4 << "\"" << escapeJson(name) << "\": \""
          << (type ? escapeJson(type->toString()) : "?") << "\"";
      first = false;
    }
    out << "\n" << pad2 << "}";
  }

  // Child module scopes
  if (!scope.childModules.empty()) {
    out << ",\n" << pad2 << "\"childModules\": {";
    bool first = true;
    for (const auto& [name, child] : scope.childModules) {
      if (!child) {
        continue;
      }
      if (!first) {
        out << ",";
      }
      out << "\n" << pad4 << "\"" << escapeJson(name) << "\": ";
      /** Generate JSON representation of a scope (recursive) */
      out << generateJson(*child, aliases, indent + 4);
      first = false;
    }
    out << "\n" << pad2 << "}";
  }

  // Non-module children (block/function scopes)
  if (!scope.children.empty()) {
    out << ",\n" << pad2 << "\"children\": [";
    bool first = true;
    for (const auto& child : scope.children) {
      if (!first) {
        out << ",";
      }
      out << "\n" << pad4;
      /** Generate JSON representation of a scope (recursive) */
      out << generateJson(*child, aliases, indent + 4);
      first = false;
    }
    out << "\n" << pad2 << "]";
  }

  out << "\n" << pad << "}";
  return out.str();
}

std::string ScopeTreeGenerator::getHtmlTemplate() {
  // Read template from external file for easier editing
  auto paths = sun::support::SunPath::getPaths();
  std::string templatePath;
  for (const auto& dir : paths) {
    auto candidate = dir / "src/debug/scope_tree_template.html";
    if (std::filesystem::exists(candidate)) {
      templatePath = candidate.string();
      break;
    }
  }

  if (templatePath.empty()) {
    return R"HTML(<!DOCTYPE html>
<html><body>
<h1>Error</h1>
<p>Could not find scope_tree_template.html in SUN_PATH directories.</p>
<p>Make sure SUN_PATH environment variable is set correctly.</p>
</body></html>)HTML";
  }

  std::ifstream file(templatePath);
  if (!file) {
    return R"HTML(<!DOCTYPE html>
<html><body>
<h1>Error</h1>
<p>Could not open scope_tree_template.html</p>
</body></html>)HTML";
  }

  std::ostringstream ss;
  ss << file.rdbuf();
  return ss.str();
}

}  // namespace sun::debug
