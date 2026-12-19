// doc_comments.cpp — Comments that document declarations

#include "parsing/doc_comments.h"

#include <cstddef>
#include <string>
#include <vector>

#include "ast/ast_common.h"
#include "ast/class_definition_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/expr_ast.h"
#include "ast/function_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/module_ast.h"
#include "ast/variable_creation_ast.h"
#include "support/source_location.h"

using sun::ast::ASTNodeType;
using sun::support::SourceLocation;

/** Turns source text into syntax trees and provides source formatting. */
namespace sun::parsing {

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/** Removes surrounding whitespace from a comment line. */
std::string trim(const std::string& text) {
  size_t start = text.find_first_not_of(" \t\r\n");
  if (start == std::string::npos) {
    return "";
  }
  size_t end = text.find_last_not_of(" \t\r\n");
  return text.substr(start, end - start + 1);
}

/** Reports whether text begins with the supplied prefix. */
bool startsWith(const std::string& text, const std::string& prefix) {
  return text.compare(0, prefix.size(), prefix) == 0;
}

/** Reports whether text ends with the supplied suffix. */
bool endsWith(const std::string& text, const std::string& suffix) {
  return text.size() >= suffix.size() &&
         text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

/**
 * One comment line with its delimiters removed
 */
std::string stripCommentLine(std::string line) {
  line = trim(line);
  if (endsWith(line, "*/")) {
    line = line.substr(0, line.size() - 2);
  }
  if (startsWith(line, "///")) {
    line = line.substr(3);
  } else if (startsWith(line, "//")) {
    line = line.substr(2);
  } else if (startsWith(line, "/**")) {
    line = line.substr(3);
  } else if (startsWith(line, "/*")) {
    line = line.substr(2);
  } else if (startsWith(line, "*")) {
    line = line.substr(1);
  }
  return trim(line);
}

/** Splits source text into individual lines for comment lookup. */
std::vector<std::string> splitLines(const std::string& text) {
  std::vector<std::string> lines;
  size_t start = 0;
  while (start <= text.size()) {
    size_t end = text.find('\n', start);
    if (end == std::string::npos) {
      end = text.size();
    }
    lines.push_back(text.substr(start, end - start));
    start = end + 1;
  }
  return lines;
}

/** Combines collected comment lines into documentation text. */
std::string joinCollected(const std::vector<std::string>& collected) {
  std::string out;
  for (auto it = collected.rbegin(); it != collected.rend(); ++it) {
    if (it->empty() && out.empty()) {
      continue;  // leading blank comment line
    }
    if (!out.empty()) {
      out += "\n";
    }
    out += *it;
  }
  return trim(out);
}

/**
 * Attaches docs throughout one parsed file
 */
class DocAttacher {
 public:
  /** Retains source lines for attaching documentation to parsed declarations.
   */
  explicit DocAttacher(const std::string& source)
      : lines_(splitLines(source)) {}

  /** Attaches source documentation to declarations inside a block. */
  void visitBlock(sun::ast::BlockExprAST& block) {
    for (auto& stmt : block.mutableBody()) {
      if (stmt) {
        visit(*stmt);
      }
    }
  }

 private:
  /** Finds the documentation immediately before a declaration's source
   * position. */
  std::string docAt(const SourceLocation& location) const {
    return commentAbove(lines_, location.line);
  }

  /**
   * A member written on the same line as its parent's header has no line
   * of its own above it; the comment there belongs to the parent
   */
  std::string memberDocAt(const SourceLocation& member,
                          const SourceLocation& parent) const {
    return member.line == parent.line ? "" : docAt(member);
  }

  /** Attaches documentation to this declaration and visits nested declarations.
   */
  void visit(sun::ast::ExprAST& node) {
    switch (node.getType()) {
      case ASTNodeType::MODULE: {
        auto& module = static_cast<sun::ast::ModuleAST&>(node);
        // Only the last segment of a dotted declaration owns its comment.
        module.setDoc(module.getShorthandChild() ? ""
                                                 : docAt(module.getLocation()));
        visitBlock(module.mutableBody());
        break;
      }
      case ASTNodeType::FUNCTION: {
        auto& fn = static_cast<sun::ast::FunctionAST&>(node);
        fn.getProtoMut().setDoc(docAt(fn.getLocation()));
        break;
      }
      case ASTNodeType::CLASS_DEFINITION: {
        auto& cls = static_cast<sun::ast::ClassDefinitionAST&>(node);
        cls.setDoc(docAt(cls.getLocation()));
        for (auto& field : cls.getMutableFields()) {
          field.doc = memberDocAt(field.location, cls.getLocation());
        }
        for (auto& method : cls.getMutableMethods()) {
          if (!method.function) {
            continue;
          }
          method.function->getProtoMut().setDoc(
              memberDocAt(method.function->getLocation(), cls.getLocation()));
        }
        break;
      }
      case ASTNodeType::INTERFACE_DEFINITION: {
        auto& iface = static_cast<sun::ast::InterfaceDefinitionAST&>(node);
        iface.setDoc(docAt(iface.getLocation()));
        for (auto& field : iface.getMutableFields()) {
          field.doc = memberDocAt(field.location, iface.getLocation());
        }
        for (auto& method : iface.getMutableMethods()) {
          if (!method.function) {
            continue;
          }
          method.function->getProtoMut().setDoc(
              memberDocAt(method.function->getLocation(), iface.getLocation()));
        }
        break;
      }
      case ASTNodeType::ENUM_DEFINITION: {
        auto& enumDef = static_cast<sun::ast::EnumDefinitionAST&>(node);
        enumDef.setDoc(docAt(enumDef.getLocation()));
        for (auto& variant : enumDef.getMutableVariants()) {
          variant.doc = memberDocAt(variant.location, enumDef.getLocation());
        }
        break;
      }
      case ASTNodeType::VARIABLE_CREATION: {
        auto& var = static_cast<sun::ast::VariableCreationAST&>(node);
        var.setDoc(docAt(var.getLocation()));
        break;
      }
      default:
        break;
    }
  }

  /** Collects the comment immediately above a source line. */
  static std::string commentAbove(const std::vector<std::string>& lines,
                                  int line) {
    int index = line - 2;  // line above, as a 0-based index
    if (index < 0 || index >= static_cast<int>(lines.size())) {
      return "";
    }

    std::vector<std::string> collected;
    std::string above = trim(lines[index]);
    if (startsWith(above, "//")) {
      while (index >= 0 && startsWith(trim(lines[index]), "//")) {
        collected.push_back(stripCommentLine(lines[index]));
        --index;
      }
    } else if (endsWith(above, "*/")) {
      int start = index;
      while (start >= 0 && trim(lines[start]).find("/*") == std::string::npos) {
        --start;
      }
      if (start < 0) {
        return "";
      }
      for (int i = index; i >= start; --i) {
        collected.push_back(stripCommentLine(lines[i]));
      }
    } else {
      return "";
    }
    return joinCollected(collected);
  }

  friend std::string sun::parsing::docCommentAbove(const std::string& source,
                                                   int line);

  std::vector<std::string> lines_;
};

}  // namespace

/** Returns the documentation comment preceding a source line. */
std::string docCommentAbove(const std::string& source, int line) {
  return DocAttacher::commentAbove(splitLines(source), line);
}

/** Attaches source documentation to declarations in a parsed program. */
void attachDocComments(sun::ast::BlockExprAST& program,
                       const std::string& source) {
  DocAttacher attacher(source);
  attacher.visitBlock(program);
}

}  // namespace sun::parsing
