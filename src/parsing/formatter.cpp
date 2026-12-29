// formatter.cpp — Canonical source formatter (sun fmt)
//
// Prints the lossless pre-lowering parse tree (ParenExprAST and
// InterpolatedStringAST intact; LoweringPass is never run). Literals and
// types are sliced verbatim from the source by span; comments come from the
// parser's side table and are interleaved by offset.

#include "parsing/formatter.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <iterator>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ast/array_literal_ast.h"
#include "ast/ast_common.h"
#include "ast/binary_expr_ast.h"
#include "ast/block_expr_ast.h"
#include "ast/call_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/compound_assignment_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/exception_ast.h"
#include "ast/expr_ast.h"
#include "ast/for_expr_ast.h"
#include "ast/for_in_expr_ast.h"
#include "ast/function_ast.h"
#include "ast/generic_call_ast.h"
#include "ast/if_expr_ast.h"
#include "ast/index_ast.h"
#include "ast/indexed_assignment_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/lambda_ast.h"
#include "ast/match_expr_ast.h"
#include "ast/member_access_ast.h"
#include "ast/member_assignment_ast.h"
#include "ast/module_ast.h"
#include "ast/paren_expr_ast.h"
#include "ast/prototype_ast.h"
#include "ast/reference_creation_ast.h"
#include "ast/return_expr_ast.h"
#include "ast/slice_expr_ast.h"
#include "ast/struct_literal_ast.h"
#include "ast/ternary_expr_ast.h"
#include "ast/type_annotation.h"
#include "ast/unary_expr_ast.h"
#include "ast/unsafe_block_ast.h"
#include "ast/variable_assignment_ast.h"
#include "ast/variable_creation_ast.h"
#include "ast/while_expr_ast.h"
#include "parsing/lexer.h"
#include "parsing/parser.h"
#include "semantic_analysis/visibility.h"
#include "support/error.h"
#include "support/source_location.h"

using sun::ast::ASTNodeType;
using sun::ast::BlockExprAST;
using sun::ast::EnumDefinitionAST;
using sun::ast::ExprAST;
using sun::ast::FunctionAST;
using sun::ast::IfExprAST;
using sun::ast::ModuleAST;
using sun::support::SourceLocation;

/** Turns source text into syntax trees and provides source formatting. */
namespace sun::parsing {
/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

constexpr int kIndentWidth = 2;
constexpr size_t kLineWidth = 100;

/** Connects source text and recorded comments to the syntax formatter. */
class Formatter {
 public:
  /** Connects source text and recorded comments to the syntax formatter. */
  Formatter(const std::string& src,
            const std::map<int, sun::parsing::Comment>& comments)
      : src_(src), comments_(comments), next_(comments.begin()) {}

  /** Formats a parsed program while preserving its recorded comments. */
  std::string format(const BlockExprAST& program) {
    printGlobalStatements(program);
    flushCommentsBefore(static_cast<int>(src_.size()));
    // Exactly one trailing newline
    while (!out_.empty() && out_.back() == '\n') {
      out_.pop_back();
    }
    if (!out_.empty()) {
      out_ += '\n';
    }
    return out_;
  }

 private:
  const std::string& src_;
  const std::map<int, sun::parsing::Comment>& comments_;
  std::map<int, sun::parsing::Comment>::const_iterator next_;
  std::string out_;
  int indent_ = 0;
  int lastLine_ = -1;  // Source end line of the last emitted element; -1
                       // suppresses the blank-line check (start of scope)

  /** Renders global statements with their comments, then applies file ordering.
   */
  void printGlobalStatements(const BlockExprAST& program) {
    // Render in source order first so the comment cursor stays monotonic.
    const auto& body = program.getBody();
    std::string header;
    if (!body.empty() && body.front()) {
      auto attached = comments_.lower_bound(body.front()->getLocation().offset);
      int line = body.front()->getLocation().line;
      while (attached != comments_.begin()) {
        auto previous = std::prev(attached);
        if (line - endLineOf(previous->second.span) > 1) {
          break;
        }
        line = previous->second.span.line;
        attached = previous;
      }
      const int boundary = attached == comments_.end()
                               ? body.front()->getLocation().offset
                               : attached->first;
      flushCommentsBefore(boundary);
      header = std::move(out_);
      out_.clear();
    }

    /** A rendered statement with its attached comments and sorting key. */
    struct Statement {
      const ExprAST* node;
      std::string text;
    };

    std::vector<Statement> statements;
    for (size_t i = 0; i < body.size(); ++i) {
      if (!body[i] || body[i]->isPrecompiled()) {
        continue;
      }
      printStmts(body, i, i + 1);
      statements.push_back({body[i].get(), std::move(out_)});
      out_.clear();
    }
    /** Groups using statements before ordinary declarations and manifests after them. */
    const auto rank = [](const Statement& statement) {
      if (statement.node->getType() == ASTNodeType::USING) {
        return 0;
      }
      if (statement.node->getType() == ASTNodeType::MANIFEST) {
        return 2;
      }
      return 1;
    };
    std::stable_sort(statements.begin(), statements.end(),
                     [&](const Statement& a, const Statement& b) {
                       if (rank(a) != rank(b)) {
                         return rank(a) < rank(b);
                       }
                       return rank(a) == 0 &&
                              a.node->toString() < b.node->toString();
                     });
    out_ = std::move(header);
    const ExprAST* previous = nullptr;
    for (const auto& statement : statements) {
      const auto first = statement.text.find_first_not_of('\n');
      if (first == std::string::npos) {
        continue;
      }
      if (!out_.empty() && ((!previous) || rank(statement) == 2 ||
                            (previous && isSpacedDeclaration(*statement.node) &&
                             (previous->getType() == ASTNodeType::USING ||
                              isSpacedDeclaration(*previous))) ||
                            (rank(statement) == 1 && first > 0))) {
        ensureBlankLine();
      }
      out_ += statement.text.substr(first);
      previous = statement.node;
    }
  }

  // --- small helpers -----------------------------------------------------

  /** Returns the last source line covered by a position span. */
  static int endLineOf(const SourceLocation& p) {
    return p.endLine.value_or(p.line);
  }

  /** Reports whether a source span crosses a line boundary. */
  static bool isMultiLine(const SourceLocation& p) {
    return p.endLine.has_value() && *p.endLine > p.line;
  }

  /** Returns the original source text within a position span. */
  std::string slice(const SourceLocation& p) const {
    if (!p.endOffset.has_value()) {
      return "";
    }
    return src_.substr(p.offset, *p.endOffset - p.offset);
  }

  /** Writes indentation for the current formatting depth. */
  void writeIndent() { out_.append(indent_ * kIndentWidth, ' '); }

  /** Tries a compact layout, restoring output and comments if it needs
   * wrapping. Reserves room for a statement terminator or an opening body
   * brace. */
  template <typename Print>
  bool tryInline(Print print) {
    const auto start = out_.size();
    const auto comments = next_;
    const auto lastLine = lastLine_;
    const auto indent = indent_;
    const auto newline = out_.rfind('\n');
    const auto lineStart = newline == std::string::npos ? 0 : newline + 1;
    print();
    if (out_.find('\n', start) == std::string::npos &&
        out_.size() - lineStart + 2 <= kLineWidth) {
      return true;
    }
    out_.resize(start);
    next_ = comments;
    lastLine_ = lastLine;
    indent_ = indent;
    return false;
  }

  /** Tokenizes manifest text with comments retained for each formatting pass.
   */
  static std::vector<Token> manifestTokens(const std::string& source) {
    std::istringstream input(source);
    Lexer lexer(input);
    lexer.setEmitComments(true);
    std::vector<Token> tokens;
    for (auto token = lexer.getNextToken(); token.kind != TokenKind::TOK_EOF;
         token = lexer.getNextToken()) {
      tokens.push_back(std::move(token));
    }
    return tokens;
  }

  /** Identifies comments that must remain attached to manifest fields. */
  static bool isComment(const Token& token) {
    return token.kind == TokenKind::COMMENT ||
           token.kind == TokenKind::BLOCK_COMMENT;
  }

  /** Orders manifest sections while retaining their source tokens and comments.
   * Target names and dependency entries retain their original order. */
  static std::string orderManifest(const std::string& source) {
    const auto tokens = manifestTokens(source);
    /** Rewrites one brace-delimited object, including nested target objects. */
    const auto object = [&](auto&& self, size_t open, size_t close,
                            bool sections) -> std::string {
      /** A section and the source text that moves with it. */
      struct Field {
        std::string name;
        std::string text;
      };
      std::vector<Field> fields;
      std::string footer;
      size_t cursor = open + 1;
      while (cursor < close) {
        const size_t begin = cursor;
        while (cursor < close && isComment(tokens[cursor])) {
          ++cursor;
        }
        if (cursor == close) {
          footer = source.substr(
              tokens[begin].start.offset,
              tokens[close - 1].end.offset - tokens[begin].start.offset);
          break;
        }
        const auto name = tokens[cursor].getIdentifier();
        size_t colon = cursor + 1;
        while (colon < close && isComment(tokens[colon])) {
          ++colon;
        }
        size_t value = colon + 1;
        while (value < close && isComment(tokens[value])) {
          ++value;
        }
        if (!name || value >= close || tokens[colon].kind != TokenKind::COLON) {
          return source.substr(
              tokens[open].start.offset,
              tokens[close].end.offset - tokens[open].start.offset);
        }
        size_t finish = value;
        int depth = 0;
        do {
          auto kind = tokens[finish].kind;
          if (kind == TokenKind::BRACE_OPEN ||
              kind == TokenKind::BRACKET_OPEN) {
            ++depth;
          }
          if (kind == TokenKind::BRACE_CLOSE ||
              kind == TokenKind::BRACKET_CLOSE) {
            --depth;
          }
          ++finish;
        } while (finish < close && depth > 0);
        std::string text = source.substr(
            tokens[begin].start.offset,
            tokens[value].start.offset - tokens[begin].start.offset);
        if (tokens[value].kind == TokenKind::BRACE_OPEN) {
          text += self(self, value, finish - 1, !sections);
        } else {
          text += source.substr(
              tokens[value].start.offset,
              tokens[finish - 1].end.offset - tokens[value].start.offset);
        }
        size_t tail = finish;
        size_t separator = finish;
        while (separator < close && isComment(tokens[separator])) {
          ++separator;
        }
        if (separator < close &&
            (tokens[separator].kind == TokenKind::COMMA ||
             tokens[separator].kind == TokenKind::SEMI_COLON)) {
          tail = separator + 1;
        }
        while (tail < close && isComment(tokens[tail]) &&
               tokens[tail].start.line == tokens[tail - 1].end.line) {
          ++tail;
        }
        text += source.substr(
            tokens[finish - 1].end.offset,
            tokens[tail - 1].end.offset - tokens[finish - 1].end.offset);
        fields.push_back({*name, std::move(text)});
        cursor = tail;
      }
      if (sections) {
        const std::vector<std::string> order = {"source_files", "test_files",
                                                "libraries",    "protos",
                                                "archives",     "target"};
        std::stable_sort(
            fields.begin(), fields.end(), [&](const Field& a, const Field& b) {
              return std::find(order.begin(), order.end(), a.name) <
                     std::find(order.begin(), order.end(), b.name);
            });
      }
      std::string result = "{";
      for (const auto& field : fields) {
        result += "\n" + field.text;
      }
      if (!footer.empty()) {
        result += "\n" + footer;
      }
      return result + (result == "{" ? "}" : "\n}");
    };
    if (tokens.size() < 3) {
      return source;
    }
    size_t open = 1;
    while (open < tokens.size() && tokens[open].kind != TokenKind::BRACE_OPEN) {
      ++open;
    }
    if (open == tokens.size()) {
      return source;
    }
    return source.substr(0, tokens[open].start.offset) +
           object(object, open, tokens.size() - 1, true);
  }

  /** Expands manifest blocks and lists without changing literals or comments.
   */
  static std::string expandManifestLayout(const std::string& source) {
    const auto tokens = manifestTokens(source);
    std::string result;
    std::vector<TokenKind> delimiters;
    size_t end = 0;
    for (size_t i = 0; i < tokens.size(); ++i) {
      const auto& token = tokens[i];
      const bool inList =
          !delimiters.empty() && delimiters.back() == TokenKind::BRACKET_OPEN;
      bool split = false;
      if (i > 0) {
        const auto& previous = tokens[i - 1];
        const bool comment = token.kind == TokenKind::COMMENT ||
                             token.kind == TokenKind::BLOCK_COMMENT;
        split = inList && (previous.kind == TokenKind::BRACKET_OPEN ||
                           previous.kind == TokenKind::COMMA ||
                           previous.kind == TokenKind::COMMENT ||
                           previous.kind == TokenKind::BLOCK_COMMENT ||
                           token.kind == TokenKind::BRACKET_CLOSE);
        split = split || previous.kind == TokenKind::BRACE_OPEN ||
                token.kind == TokenKind::BRACE_CLOSE;
        if ((previous.kind == TokenKind::BRACKET_OPEN &&
             token.kind == TokenKind::BRACKET_CLOSE) ||
            (previous.kind == TokenKind::BRACE_OPEN &&
             token.kind == TokenKind::BRACE_CLOSE)) {
          split = false;
        }
        // Keep comments attached to the entry they describe.
        if (comment && previous.kind != TokenKind::BRACKET_OPEN &&
            previous.kind != TokenKind::BRACE_OPEN &&
            token.start.line == previous.end.line) {
          split = false;
        }
      }
      const auto gap = source.substr(end, token.start.offset - end);
      result += split && gap.find('\n') == std::string::npos ? "\n" : gap;
      result.append(source, token.start.offset,
                    token.end.offset - token.start.offset);
      end = token.end.offset;
      if (token.kind == TokenKind::BRACKET_OPEN ||
          token.kind == TokenKind::BRACE_OPEN) {
        delimiters.push_back(token.kind);
      } else if (token.kind == TokenKind::BRACKET_CLOSE ||
                 token.kind == TokenKind::BRACE_CLOSE) {
        delimiters.pop_back();
      }
    }
    result.append(source, end, source.size() - end);
    return result;
  }

  /** Reindents manifest lines using delimiters outside strings and comments.
   * Expands lists and preserves token contents, including multiline literals.
   */
  void printManifest(const SourceLocation& location) {
    const std::string source =
        expandManifestLayout(orderManifest(slice(location)));
    const auto tokens = manifestTokens(source);
    size_t tokenIndex = 0;
    int depth = 0;
    for (size_t start = 0; start < source.size();) {
      auto end = source.find('\n', start);
      if (end == std::string::npos) {
        end = source.size();
      }
      auto first = source.find_first_not_of(" \t\r", start);
      if (first == std::string::npos || first > end) {
        first = end;
      }
      const bool insideToken =
          tokenIndex > 0 &&
          static_cast<size_t>(tokens[tokenIndex - 1].end.offset) > start;
      int lineDepth = depth;
      if (tokenIndex < tokens.size() &&
          static_cast<size_t>(tokens[tokenIndex].start.offset) == first &&
          (tokens[tokenIndex].kind == TokenKind::BRACE_CLOSE ||
           tokens[tokenIndex].kind == TokenKind::BRACKET_CLOSE)) {
        --lineDepth;
      }
      if (insideToken) {
        out_.append(source, start, end - start);
      } else if (first < end) {
        if (start != 0) {
          out_.append((indent_ + std::max(0, lineDepth)) * kIndentWidth, ' ');
        }
        out_.append(source, first, end - first);
      }
      while (tokenIndex < tokens.size() &&
             static_cast<size_t>(tokens[tokenIndex].start.offset) < end) {
        const auto kind = tokens[tokenIndex++].kind;
        if (kind == TokenKind::BRACE_OPEN || kind == TokenKind::BRACKET_OPEN) {
          ++depth;
        }
        if (kind == TokenKind::BRACE_CLOSE ||
            kind == TokenKind::BRACKET_CLOSE) {
          --depth;
        }
      }
      if (end < source.size()) {
        out_ += '\n';
      }
      start = end + 1;
    }
    while (next_ != comments_.end() &&
           next_->first < location.endOffset.value_or(location.offset)) {
      ++next_;
    }
  }

  /** Inserts a blank line unless the output already ends with one. */
  void ensureBlankLine() {
    if (!out_.empty() &&
        (out_.size() < 2 || out_.compare(out_.size() - 2, 2, "\n\n") != 0)) {
      out_ += '\n';
    }
  }

  /**
   * Preserve at most one blank line from the source
   */
  void blankGap(int nextStartLine) {
    if (lastLine_ >= 0 && nextStartLine - lastLine_ >= 2) {
      ensureBlankLine();
    }
  }

  /** Reports whether this object has comment before. */
  bool hasCommentBefore(int offset) const {
    return next_ != comments_.end() && next_->first < offset;
  }

  /**
   * Own-line emission of every comment starting before `offset`
   */
  void flushCommentsBefore(int offset) {
    while (next_ != comments_.end() && next_->first < offset) {
      const sun::parsing::Comment& c = next_->second;
      blankGap(c.span.line);
      writeIndent();
      out_ += c.text;  // multi-line block comments keep their raw interior
      out_ += '\n';
      lastLine_ = endLineOf(c.span);
      ++next_;
    }
  }

  /**
   * Comments on the same source line as the element just printed are
   * appended as trailing comments (two spaces before, gofmt-style)
   */
  void emitTrailingComments(int elemEndLine) {
    while (next_ != comments_.end() && !next_->second.ownLine &&
           next_->second.span.line == elemEndLine) {
      const sun::parsing::Comment& c = next_->second;
      out_ += "  ";
      out_ += c.text;
      lastLine_ = endLineOf(c.span);
      ++next_;
    }
  }

  // --- statements ---------------------------------------------------------

  /** Identifies declarations that need visual separation from one another. */
  static bool isSpacedDeclaration(const ExprAST& expr) {
    switch (expr.getType()) {
      case ASTNodeType::FUNCTION:
      case ASTNodeType::CLASS_DEFINITION:
      case ASTNodeType::INTERFACE_DEFINITION:
      case ASTNodeType::ENUM_DEFINITION:
      case ASTNodeType::MODULE:
        return true;
      default:
        return false;
    }
  }

  /** Formats statements in order, beginning at the requested index. */
  void printStmts(const std::vector<std::unique_ptr<ExprAST>>& stmts,
                  size_t start = 0, size_t end = std::string::npos) {
    bool separateNextDeclaration = false;
    for (size_t i = start; i < std::min(end, stmts.size()); ++i) {
      const auto& stmt = stmts[i];
      if (!stmt || stmt->isPrecompiled()) {
        continue;
      }
      const SourceLocation& loc = stmt->getLocation();
      const bool isDeclaration = isSpacedDeclaration(*stmt);
      if (separateNextDeclaration && isDeclaration) {
        ensureBlankLine();
      }
      separateNextDeclaration =
          isDeclaration || stmt->getType() == ASTNodeType::USING;
      flushCommentsBefore(loc.offset);
      blankGap(loc.line);
      writeIndent();
      printStmt(*stmt);
      lastLine_ = endLineOf(loc);
      emitTrailingComments(endLineOf(loc));
      out_ += '\n';
    }
  }

  /** Formats a statement and its required terminator. */
  void printStmt(const ExprAST& e) {
    printVisibility(e.getVisibility());
    printExpr(e);
    if (needsSemicolon(e)) {
      out_ += ';';
    }
  }

  /** Writes the access modifier for a declaration. */
  void printVisibility(sun::semantic_analysis::Visibility v) {
    if (v == sun::semantic_analysis::Visibility::Public) {
      out_ += "public ";
    }
  }

  /**
   * Drop a leading `public` from a verbatim slice; the modifier is re-emitted
   * by printVisibility so it is not doubled.
   */
  static std::string stripPublic(std::string s) {
    static const std::string kw = "public";
    if (s.compare(0, kw.size(), kw) == 0 && s.size() > kw.size() &&
        std::isspace(static_cast<unsigned char>(s[kw.size()]))) {
      size_t i = kw.size();
      while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) {
        ++i;
      }
      s.erase(0, i);
    }
    return s;
  }

  /** Reports whether a formatted expression requires a statement terminator. */
  static bool needsSemicolon(const ExprAST& e) {
    switch (e.getType()) {
      case ASTNodeType::FUNCTION:
        return static_cast<const FunctionAST&>(e).isExtern();
      case ASTNodeType::CLASS_DEFINITION:
      case ASTNodeType::INTERFACE_DEFINITION:
      case ASTNodeType::ENUM_DEFINITION:
      case ASTNodeType::MODULE:
      case ASTNodeType::MANIFEST:
      case ASTNodeType::MOON_SCOPE:
      case ASTNodeType::IMPORT_SCOPE:
      case ASTNodeType::TRY_CATCH:
      case ASTNodeType::IF:
      case ASTNodeType::WHILE_LOOP:
      case ASTNodeType::FOR_LOOP:
      case ASTNodeType::FOR_IN_LOOP:
      case ASTNodeType::BLOCK:
        return false;
      default:
        return true;
    }
  }

  // --- blocks -------------------------------------------------------------

  /**
   * Prints an indented block, optionally separating a module's opening brace.
   */
  void printBlockML(const BlockExprAST& b, size_t start = 0,
                    bool blankAfterOpening = false) {
    const SourceLocation& loc = b.getLocation();
    int endOffset = loc.endOffset.value_or(static_cast<int>(src_.size()));
    if (b.getBody().size() == start && !hasCommentBefore(endOffset)) {
      out_ += "{}";
      return;
    }
    out_ += blankAfterOpening ? "{\n\n" : "{\n";
    ++indent_;
    int savedLast = lastLine_;
    lastLine_ = -1;  // no blank line right after '{'
    printStmts(b.getBody(), start);
    flushCommentsBefore(endOffset);
    --indent_;
    writeIndent();
    out_ += '}';
    lastLine_ = savedLast;
  }

  /**
   * Block that may stay on one line when the source kept it on one line
   * (lambda and unsafe bodies); comments force the multiline form
   */
  void printBlockAuto(const BlockExprAST& b) {
    const SourceLocation& loc = b.getLocation();
    int endOffset = loc.endOffset.value_or(static_cast<int>(src_.size()));
    if (!isMultiLine(loc) && !hasCommentBefore(endOffset) && tryInline([&] {
          if (b.isEmpty()) {
            out_ += "{}";
            return;
          }
          out_ += "{ ";
          for (const auto& stmt : b.getBody()) {
            if (!stmt) {
              continue;
            }
            printStmt(*stmt);
            out_ += ' ';
          }
          out_ += '}';
        })) {
      return;
    }
    printBlockML(b);
  }

  // --- types & prototypes ---------------------------------------------------

  /** Writes a type annotation using Sun source syntax. */
  void printType(const sun::ast::TypeAnnotation& t) {
    if (t.isFunction()) {
      if (t.requiresUnsafe) {
        out_ += "unsafe ";
      }
      out_ += "function (";
      for (size_t i = 0; i < t.paramTypes.size(); ++i) {
        if (i) {
          out_ += ", ";
        }
        printType(*t.paramTypes[i]);
      }
      out_ += ") ";
      if (t.returnType) {
        printType(*t.returnType);
      } else {
        out_ += "void";
      }
      if (t.canError) {
        out_ += " throws";
      }
      return;
    }
    if (t.span.endOffset.has_value()) {
      out_ += slice(t.span);
    } else {
      out_ += t.toString();  // fallback; parsed types always carry spans
    }
  }

  /**
   * `<'a, T, U: _Numeric>`, or nothing at all when the declaration has no
   * parameters. Lifetimes come first, as they are written.
   */
  void printTypeParams(
      const std::vector<sun::ast::TypeParameter>& typeParams,
      const std::vector<sun::ast::LifetimeParameter>& lifetimes = {}) {
    if (typeParams.empty() && lifetimes.empty()) {
      return;
    }
    out_ += '<';
    bool first = true;
    for (const auto& lifetime : lifetimes) {
      if (!first) {
        out_ += ", ";
      }
      out_ += lifetime.toString();
      first = false;
    }
    for (const auto& typeParam : typeParams) {
      if (!first) {
        out_ += ", ";
      }
      out_ += typeParam.name;
      if (typeParam.constraint) {
        const auto& constraint = *typeParam.constraint;
        out_ += ": " + constraint.name;
        if (!constraint.typeArguments.empty()) {
          out_ += '<';
          for (size_t i = 0; i < constraint.typeArguments.size(); ++i) {
            if (i) {
              out_ += ", ";
            }
            printType(constraint.typeArguments[i]);
          }
          out_ += '>';
        }
      }
      first = false;
    }
    out_ += '>';
  }

  /** Writes the selected parts of a function signature. */
  void printProtoSig(const sun::ast::PrototypeAST& p,
                     bool includeParameters = true,
                     bool includeReturnType = true) {
    out_ += p.getName();
    if (includeParameters) {
      printTypeParams(p.getTypeParameters(), p.getLifetimeParameters());
    }
    /** Writes the same parameter tokens in compact or expanded form. */
    auto printArguments = [&](bool multiline) {
      out_ += multiline ? "(\n" : "(";
      if (multiline) {
        ++indent_;
        writeIndent();
      }
      const auto& args = p.getArgs();
      bool first = true;
      for (const auto& [name, type] : args) {
        if (!first) {
          out_ += multiline ? ",\n" : ", ";
          if (multiline) {
            writeIndent();
          }
        }
        first = false;
        out_ += name;
        out_ += ": ";
        printType(type);
      }
      if (p.hasVariadicParam()) {
        if (!first) {
          out_ += multiline ? ",\n" : ", ";
          if (multiline) {
            writeIndent();
          }
        }
        out_ += p.getVariadicParamName();
        out_ += "...";
        if (p.hasVariadicTypeAnnotation()) {
          out_ += ": ";
          printType(p.getVariadicTypeAnnotation());
        }
      }
      if (p.isCVariadic()) {
        if (!first) {
          out_ += multiline ? ",\n" : ", ";
          if (multiline) {
            writeIndent();
          }
        }
        out_ += "...";
      }
      if (multiline) {
        out_ += '\n';
        --indent_;
        writeIndent();
      }
      out_ += ')';
    };
    /** Appends the source-spelled return and error contract. */
    auto printResult = [&] {
      // Span-less return types are parser-synthesized (init and deinit get an
      // implicit void); only source-spelled types are printed
      if (includeReturnType && p.getReturnType().has_value() &&
          p.getReturnType()->span.endOffset.has_value()) {
        out_ += ' ';
        printType(*p.getReturnType());
        if (p.canThrow()) {
          out_ += " throws";
        }
      } else if (includeReturnType && p.getReturnType().has_value() &&
                 p.getReturnType()->canError) {
        // A throwing constructor spells only the error part:
        // init(...) throws
        out_ += " throws";
      }
    };
    if (!tryInline([&] {
          printArguments(false);
          printResult();
        })) {
      printArguments(true);
      printResult();
    }
  }

  /**
   * `asMethod` prints the class/interface member keyword instead of
   * 'function'; the rest of the signature is spelled the same way.
   */
  void printFunction(const FunctionAST& f, bool asMethod = false) {
    if (f.isExtern()) {
      // Bodyless functions are `extern` or `declare` forward declarations
      if (f.isCExtern()) {
        // Preserve an explicit ABI string; it is optional in the source and
        // not stored on the AST, so recover it from the span.
        std::string s = stripPublic(slice(f.getLocation()));
        out_ += s.rfind("extern \"C\"", 0) == 0 ? "extern \"C\" function "
                                                : "extern function ";
      } else {
        out_ += "declare function ";
      }
      printProtoSig(f.getProto());
      if (f.getProto().hasLinkName()) {
        out_ += " as \"" + f.getProto().getLinkName() + '"';
      }
      return;  // ';' comes from needsSemicolon
    }
    out_ += asMethod ? "method " : f.isTest() ? "test_function " : "function ";
    printProtoSig(f.getProto(), /*includeParameters=*/true,
                  /*includeReturnType=*/!f.isTest());
    out_ += ' ';
    printBlockML(f.getBody());
  }

  // --- expression lists -----------------------------------------------------

  /**
   * Keeps short lists compact; long lists and existing multiline lists use
   * one element per line, with the closing bracket at the parent indent.
   */
  void printExprList(const std::vector<std::unique_ptr<ExprAST>>& items,
                     char open, char close, const SourceLocation& constructSpan,
                     bool forceMultiline = false) {
    if (items.empty()) {
      out_ += open;
      out_ += close;
      return;
    }
    if (!forceMultiline && !isMultiLine(constructSpan) && tryInline([&] {
          out_ += open;
          for (size_t i = 0; i < items.size(); ++i) {
            if (i) {
              out_ += ", ";
            }
            printExpr(*items[i]);
          }
          out_ += close;
        })) {
      return;
    }
    out_ += open;
    out_ += '\n';
    ++indent_;
    for (size_t i = 0; i < items.size(); ++i) {
      const SourceLocation& loc = items[i]->getLocation();
      flushCommentsBefore(loc.offset);
      writeIndent();
      printExpr(*items[i]);
      if (i + 1 < items.size()) {
        out_ += ',';
      }
      lastLine_ = endLineOf(loc);
      emitTrailingComments(endLineOf(loc));
      out_ += '\n';
    }
    int endOffset =
        constructSpan.endOffset.value_or(static_cast<int>(src_.size()));
    flushCommentsBefore(endOffset - 1);
    --indent_;
    writeIndent();
    out_ += close;
  }

  // --- declarations ---------------------------------------------------------

  /** Borrows a field or method and records its position for source ordering. */
  template <typename Field, typename Method>
  struct Member {
    int offset;
    int line;
    int endLine;
    const Field* field;
    const Method* method;
  };

  /** Sorts members by source position and prints their spacing and comments. */
  template <typename Field, typename Method, typename PrintMember>
  void printMembers(std::vector<Member<Field, Method>>& members,
                    PrintMember printMember) {
    std::sort(members.begin(), members.end(),
              [](const auto& a, const auto& b) { return a.offset < b.offset; });
    for (size_t i = 0; i < members.size(); ++i) {
      const auto& member = members[i];
      if (i > 0 && (members[i - 1].method || member.method)) {
        ensureBlankLine();
      }
      flushCommentsBefore(member.offset);
      blankGap(member.line);
      writeIndent();
      printMember(member);
      lastLine_ = member.endLine;
      emitTrailingComments(member.endLine);
      out_ += '\n';
    }
  }

  /** Writes a class declaration, including its fields and methods. */
  void printClass(const sun::ast::ClassDefinitionAST& c) {
    if (c.isPartial()) {
      out_ += "partial ";
    }
    out_ += c.classKeyword();
    out_ += ' ';
    out_ += c.getName();
    printTypeParams(c.getTypeParameters(), c.getLifetimeParameters());
    if (c.getExceptionParent()) {
      out_ += " extends ";
      printType(*c.getExceptionParent());
    }
    const auto& ifaces = c.getImplementedInterfaces();
    if (!ifaces.empty()) {
      out_ += " implements ";
      for (size_t i = 0; i < ifaces.size(); ++i) {
        if (i) {
          out_ += ", ";
        }
        out_ += ifaces[i].name;
        if (!ifaces[i].typeArguments.empty()) {
          out_ += '<';
          for (size_t j = 0; j < ifaces[i].typeArguments.size(); ++j) {
            if (j) {
              out_ += ", ";
            }
            printType(ifaces[i].typeArguments[j]);
          }
          out_ += '>';
        }
      }
    }
    out_ += " {\n";
    ++indent_;
    int savedLast = lastLine_;
    lastLine_ = -1;

    if (c.getAlignment()) {
      writeIndent();
      out_ += "alignment: " + std::to_string(c.getAlignment()) + "\n";
    }
    std::vector<Member<sun::ast::ClassFieldDecl, FunctionAST>> members;
    for (const auto& f : c.getFields()) {
      members.push_back(
          {f.location.offset, f.location.line,
           endLineOf(f.initializer ? f.initializer->getLocation() : f.location),
           &f, nullptr});
    }
    for (const auto& m : c.getMethods()) {
      if (m.function->isSynthesizedConstructor()) {
        continue;
      }
      const SourceLocation& loc = m.function->getLocation();
      members.push_back(
          {loc.offset, loc.line, endLineOf(loc), nullptr, m.function.get()});
    }
    /** Prints exception fields without their implicit public modifier. */
    printMembers(members, [this, &c](const auto& m) {
      if (m.field) {
        if (!c.isException()) {
          printVisibility(m.field->visibility);
        }
        out_ += "var ";
        out_ += m.field->name;
        out_ += ": ";
        printType(m.field->type);
        if (m.field->initializer) {
          out_ += " = ";
          printExpr(*m.field->initializer);
        }
        out_ += ';';
      } else {
        const std::string& methodName = m.method->getProto().getName();
        if (methodName == "init" || methodName == "deinit") {
          // Constructors and destructors are written bare: init(...) { }
          if (m.method->getProto().isUnsafeMethod()) {
            out_ += "unsafe ";
          }
          printProtoSig(m.method->getProto());
          out_ += ' ';
          printBlockML(m.method->getBody(),
                       m.method->getFieldInitializerCount());
        } else {
          printVisibility(m.method->getVisibility());
          if (m.method->getProto().isConstMethod()) {
            out_ += "const ";
          }
          if (m.method->getProto().isUnsafeMethod()) {
            out_ += "unsafe ";
          }
          printFunction(*m.method, /*asMethod=*/true);
          if (m.method->isExtern()) {
            out_ += ';';
          }
        }
      }
    });

    int endOffset =
        c.getLocation().endOffset.value_or(static_cast<int>(src_.size()));
    flushCommentsBefore(endOffset);
    --indent_;
    writeIndent();
    out_ += '}';
    lastLine_ = savedLast;
  }

  /** Writes an interface declaration and its member requirements. */
  void printInterface(const sun::ast::InterfaceDefinitionAST& n) {
    out_ += "interface ";
    out_ += n.getName();
    printTypeParams(n.getTypeParameters(), n.getLifetimeParameters());
    if (n.getParent()) {
      out_ += " extends ";
      printType(*n.getParent());
    }
    out_ += " {\n";
    ++indent_;
    int savedLast = lastLine_;
    lastLine_ = -1;

    std::vector<
        Member<sun::ast::InterfaceFieldDecl, sun::ast::InterfaceMethodDecl>>
        members;
    for (const auto& f : n.getFields()) {
      members.push_back({f.location.offset, f.location.line,
                         endLineOf(f.location), &f, nullptr});
    }
    for (const auto& m : n.getMethods()) {
      const SourceLocation& loc = m.function->getLocation();
      members.push_back({loc.offset, loc.line, endLineOf(loc), nullptr, &m});
    }
    printMembers(members, [this](const auto& m) {
      if (m.field) {
        printVisibility(m.field->visibility);
        out_ += "var ";
        out_ += m.field->name;
        out_ += ": ";
        printType(m.field->type);
        out_ += ';';
      } else {
        printVisibility(m.method->visibility());
        if (m.method->isConst) {
          out_ += "const ";
        }
        if (m.method->function->getProto().isUnsafeMethod()) {
          out_ += "unsafe ";
        }
        if (m.method->hasDefaultImpl) {
          printFunction(*m.method->function, /*asMethod=*/true);
        } else {
          // Signature-only method (the parser synthesizes an empty body)
          out_ += "method ";
          printProtoSig(m.method->function->getProto());
          out_ += ';';
        }
      }
    });

    int endOffset =
        n.getLocation().endOffset.value_or(static_cast<int>(src_.size()));
    flushCommentsBefore(endOffset);
    --indent_;
    writeIndent();
    out_ += '}';
    lastLine_ = savedLast;
  }

  /** Writes an enum alternative and any payload fields. */
  void printVariant(const sun::ast::EnumVariantDecl& v,
                    const EnumDefinitionAST& n) {
    out_ += v.name;
    if (v.hasPayload()) {
      out_ += '(';
      for (size_t j = 0; j < v.payloadTypes.size(); ++j) {
        if (j) {
          out_ += ", ";
        }
        printType(v.payloadTypes[j]);
      }
      out_ += ')';
    }
    if (v.hasExplicitValue) {
      out_ += " = " + n.getValueText(v);
    }
  }

  /** Writes an enum declaration and its alternatives. */
  void printEnum(const EnumDefinitionAST& n) {
    out_ += "enum ";
    out_ += n.getName();
    const auto& typeParams = n.getTypeParameters();
    printTypeParams(typeParams);
    if (!n.getUnderlyingType().empty()) {
      out_ += " " + n.getUnderlyingType();
    }
    const auto& variants = n.getVariants();
    if (!isMultiLine(n.getLocation())) {
      out_ += " { ";
      for (size_t i = 0; i < variants.size(); ++i) {
        if (i) {
          out_ += ", ";
        }
        printVariant(variants[i], n);
      }
      out_ += " }";
      return;
    }
    out_ += " {\n";
    ++indent_;
    lastLine_ = -1;  // no blank line right after '{'
    for (size_t i = 0; i < variants.size(); ++i) {
      flushCommentsBefore(variants[i].location.offset);
      writeIndent();
      printVariant(variants[i], n);
      if (i + 1 < variants.size()) {
        out_ += ',';
      }
      lastLine_ = endLineOf(variants[i].location);
      emitTrailingComments(lastLine_);
      out_ += '\n';
    }
    int endOffset =
        n.getLocation().endOffset.value_or(static_cast<int>(src_.size()));
    flushCommentsBefore(endOffset);
    --indent_;
    writeIndent();
    out_ += '}';
  }

  /** Writes a module declaration using formatted Sun source syntax. */
  void printModule(const ModuleAST& m) {
    const ModuleAST* cur = &m;
    std::string dotted = cur->getName();
    while (const auto* inner = cur->getShorthandChild()) {
      dotted += '.';
      dotted += inner->getName();
      cur = inner;
    }
    out_ += "module ";
    out_ += dotted;
    out_ += ' ';
    printBlockML(cur->getBody(), 0, true);
  }

  /** Writes a pattern match using formatted Sun source syntax. */
  void printMatch(const sun::ast::MatchExprAST& m) {
    out_ += "match ";
    printExpr(*m.getDiscriminant());
    out_ += " {\n";
    ++indent_;
    lastLine_ = -1;  // no blank line right after '{'
    const auto& arms = m.getArms();
    for (size_t i = 0; i < arms.size(); ++i) {
      const auto& arm = arms[i];
      if (arm.pattern) {
        flushCommentsBefore(arm.pattern->getLocation().offset);
      }
      writeIndent();
      int armEndLine = -1;
      if (arm.bindingType) {
        out_ += '(';
        out_ +=
            arm.bindings.front().isWildcard ? "_" : arm.bindings.front().name;
        out_ += ": ";
        printType(*arm.bindingType);
        out_ += ')';
      } else if (arm.isWildcard) {
        out_ += '_';
      } else {
        printExpr(*arm.pattern);
        if (arm.hasPayloadParens) {
          out_ += '(';
          for (size_t j = 0; j < arm.bindings.size(); ++j) {
            if (j) {
              out_ += ", ";
            }
            out_ += arm.bindings[j].isWildcard ? "_" : arm.bindings[j].name;
          }
          out_ += ')';
        }
      }
      out_ += " => ";
      if (arm.body) {
        printExpr(*arm.body);
        armEndLine = endLineOf(arm.body->getLocation());
      }
      if (i + 1 < arms.size()) {
        out_ += ',';
      }
      if (armEndLine >= 0) {
        lastLine_ = armEndLine;
        emitTrailingComments(armEndLine);
      }
      out_ += '\n';
    }
    int endOffset =
        m.getLocation().endOffset.value_or(static_cast<int>(src_.size()));
    flushCommentsBefore(endOffset);
    --indent_;
    writeIndent();
    out_ += '}';
  }

  /** Writes a conditional expression using formatted Sun source syntax. */
  void printIf(const IfExprAST& n) {
    out_ += "if ";
    printExpr(*n.getCond());
    out_ += ' ';
    // Bodies are always blocks in the lossless tree
    printBlockML(static_cast<const BlockExprAST&>(*n.getThen()));
    const ExprAST* elseNode = n.getElse();
    if (!elseNode) {
      return;
    }
    if (elseNode->getType() == ASTNodeType::IF) {
      out_ += " else ";
      printIf(static_cast<const IfExprAST&>(*elseNode));
    } else {
      out_ += " else ";
      printBlockML(static_cast<const BlockExprAST&>(*elseNode));
    }
  }

  /** Writes a lambda expression using formatted Sun source syntax. */
  void printLambda(const sun::ast::LambdaAST& l) {
    printTypeParams(l.getProto().getTypeParameters(),
                    l.getProto().getLifetimeParameters());
    const auto& caps = l.getProto().getRefCaptureNames();
    const auto& owned = l.getProto().getOwnedCaptureNames();
    if (!caps.empty() || !owned.empty()) {
      if (!l.getProto().getLifetimeParameters().empty()) {
        out_ += ' ';
      }
      out_ += "[";
      for (size_t i = 0; i < caps.size(); ++i) {
        if (i) {
          out_ += ", ";
        }
        if (l.getProto().isConstRefCapture(caps[i])) {
          out_ += "const ";
        }
        out_ += "ref ";
        out_ += caps[i];
      }
      for (size_t i = 0; i < owned.size(); ++i) {
        if (i || !caps.empty()) {
          out_ += ", ";
        }
        out_ += owned[i];
      }
      out_ += "]";
    }
    // Lambda prototypes have no name. Their return type follows the fat arrow.
    printProtoSig(l.getProto(), false, false);
    out_ += " => ";
    printType(*l.getProto().getReturnType());
    if (l.getProto().canThrow()) {
      out_ += " throws";
    }
    out_ += ' ';
    printBlockAuto(l.getBody());
  }

  // --- the big dispatch -----------------------------------------------------

  /** Writes an expression using formatted Sun source syntax. */
  void printExpr(const ExprAST& e) {
    const SourceLocation& loc = e.getLocation();
    switch (e.getType()) {
      // Literals: verbatim source slice (escapes, float spellings preserved)
      case ASTNodeType::NUMBER:
      case ASTNodeType::STRING_LITERAL:
      case ASTNodeType::CHAR_LITERAL:
      case ASTNodeType::BOOL_LITERAL:
      case ASTNodeType::NULL_LITERAL:
      case ASTNodeType::INTERPOLATED_STRING: {
        std::string s = slice(loc);
        out_ += s.empty() ? e.toString() : s;
        break;
      }

      case ASTNodeType::STRUCT_LITERAL: {
        const auto& lit = static_cast<const sun::ast::StructLiteralAST&>(e);
        /** Writes fields with their names in either list layout. */
        auto printFields = [&](bool multiline) {
          out_ += multiline ? "{\n" : "{";
          if (multiline) {
            ++indent_;
          }
          const auto& fields = lit.getFields();
          for (size_t i = 0; i < fields.size(); ++i) {
            if (multiline) {
              flushCommentsBefore(fields[i].value->getLocation().offset);
              writeIndent();
            } else {
              out_ += i == 0 ? " " : ", ";
            }
            out_ += fields[i].name + ": ";
            printExpr(*fields[i].value);
            if (multiline) {
              if (i + 1 < fields.size()) {
                out_ += ',';
              }
              emitTrailingComments(endLineOf(fields[i].value->getLocation()));
              out_ += '\n';
            }
          }
          if (multiline) {
            flushCommentsBefore(loc.endOffset.value_or(loc.offset) - 1);
            --indent_;
            writeIndent();
          } else if (!fields.empty()) {
            out_ += ' ';
          }
          out_ += '}';
        };
        if (!tryInline([&] { printFields(false); })) {
          printFields(true);
        }
        break;
      }
      case ASTNodeType::ARRAY_LITERAL: {
        const auto& n = static_cast<const sun::ast::ArrayLiteralAST&>(e);
        printExprList(n.getElements(), '[', ']', loc);
        break;
      }

      case ASTNodeType::PAREN_EXPR: {
        const auto& n = static_cast<const sun::ast::ParenExprAST&>(e);
        out_ += '(';
        printExpr(*n.getInner());
        out_ += ')';
        break;
      }

      case ASTNodeType::VARIABLE_REFERENCE:
        out_ += static_cast<const sun::ast::VariableReferenceAST&>(e).getName();
        break;

      case ASTNodeType::VARIABLE_CREATION: {
        const auto& n = static_cast<const sun::ast::VariableCreationAST&>(e);
        if (n.isCExtern()) {
          // Preserve the optional ABI spelling from the source span.
          std::string s = stripPublic(slice(n.getLocation()));
          bool explicitAbi =
              n.hasExplicitCAbi() || s.rfind("extern \"C\"", 0) == 0;
          out_ += explicitAbi ? "extern \"C\" var " : "extern var ";
        } else {
          out_ += n.isConst() ? "const " : "var ";
        }
        out_ += n.getName();
        if (n.hasTypeAnnotation()) {
          out_ += ": ";
          printType(*n.getTypeAnnotation());
        }
        if (n.getValue()) {
          out_ += " = ";
          printExpr(*n.getValue());
        }
        if (n.hasLinkName()) {
          out_ += " as \"" + n.getLinkName() + '"';
        }
        break;
      }

      case ASTNodeType::VARIABLE_ASSIGNMENT: {
        const auto& n = static_cast<const sun::ast::VariableAssignmentAST&>(e);
        out_ += n.getName();
        out_ += " = ";
        printExpr(*n.getValue());
        break;
      }

      case ASTNodeType::REFERENCE_CREATION: {
        const auto& n = static_cast<const sun::ast::ReferenceCreationAST&>(e);
        out_ += n.isMutable() ? "ref " : "const ref ";
        out_ += n.getName();
        out_ += " = ";
        printExpr(*n.getTarget());
        break;
      }

      case ASTNodeType::BINARY: {
        const auto& n = static_cast<const sun::ast::BinaryExprAST&>(e);
        printExpr(*n.getLHS());
        out_ += ' ';
        out_ += n.getOp().text;
        out_ += ' ';
        if (!tryInline([&] { printExpr(*n.getRHS()); })) {
          out_.pop_back();
          out_ += '\n';
          ++indent_;
          writeIndent();
          printExpr(*n.getRHS());
          --indent_;
        }
        break;
      }

      case ASTNodeType::UNARY: {
        const auto& n = static_cast<const sun::ast::UnaryExprAST&>(e);
        out_ += n.getOp().text;
        // Word operators (not) need a separating space
        if (std::isalpha(static_cast<unsigned char>(n.getOp().text[0]))) {
          out_ += ' ';
        }
        printExpr(*n.getOperand());
        break;
      }

      case ASTNodeType::TERNARY: {
        const auto& n = static_cast<const sun::ast::TernaryExprAST&>(e);
        printExpr(*n.getCond());
        out_ += " ? ";
        printExpr(*n.getThen());
        out_ += " : ";
        printExpr(*n.getElse());
        break;
      }

      case ASTNodeType::COMPOUND_ASSIGNMENT: {
        const auto& n = static_cast<const sun::ast::CompoundAssignmentAST&>(e);
        printExpr(*n.getTarget());
        out_ += ' ';
        out_ += n.getOp().text;
        out_ += ' ';
        printExpr(*n.getValue());
        break;
      }

      case ASTNodeType::INDEXED_ASSIGNMENT: {
        const auto& n = static_cast<const sun::ast::IndexedAssignmentAST&>(e);
        printExpr(*n.getTarget());
        out_ += " = ";
        printExpr(*n.getValue());
        break;
      }

      case ASTNodeType::MEMBER_ASSIGNMENT: {
        const auto& n = static_cast<const sun::ast::MemberAssignmentAST&>(e);
        printExpr(*n.getObject());
        out_ += '.';
        out_ += n.getMemberName();
        out_ += " = ";
        printExpr(*n.getValue());
        break;
      }

      case ASTNodeType::INDEX: {
        const auto& n = static_cast<const sun::ast::IndexAST&>(e);
        printExpr(*n.getTarget());
        out_ += '[';
        const auto& indices = n.getIndices();
        for (size_t i = 0; i < indices.size(); ++i) {
          if (i) {
            out_ += ", ";
          }
          printSlice(*indices[i]);
        }
        out_ += ']';
        break;
      }

      case ASTNodeType::CALL: {
        const auto& n = static_cast<const sun::ast::CallExprAST&>(e);
        const auto start = out_.size();
        printExpr(*n.getCallee());
        printExprList(n.getArgs(), '(', ')', loc,
                      out_.find('\n', start) != std::string::npos);
        break;
      }

      case ASTNodeType::GENERIC_CALL: {
        const auto& n = static_cast<const sun::ast::GenericCallAST&>(e);
        out_ += n.getFunctionName();
        out_ += '<';
        const auto& typeArgs = n.getTypeArguments();
        for (size_t i = 0; i < typeArgs.size(); ++i) {
          if (i) {
            out_ += ", ";
          }
          printType(*typeArgs[i]);
        }
        out_ += '>';
        printExprList(n.getArgs(), '(', ')', loc);
        break;
      }

      case ASTNodeType::MEMBER_ACCESS: {
        const auto& n = static_cast<const sun::ast::MemberAccessAST&>(e);
        printExpr(*n.getObject());
        out_ += '.';
        out_ += n.getMemberName();
        if (n.hasTypeArguments()) {
          out_ += '<';
          const auto& typeArgs = n.getTypeArguments();
          for (size_t i = 0; i < typeArgs.size(); ++i) {
            if (i) {
              out_ += ", ";
            }
            printType(*typeArgs[i]);
          }
          out_ += '>';
        }
        break;
      }

      case ASTNodeType::THIS:
        out_ += "this";
        break;

      case ASTNodeType::QUALIFIED_NAME:
        out_ += static_cast<const sun::ast::QualifiedNameAST&>(e).getFullName();
        break;

      case ASTNodeType::PACK_EXPANSION:
        out_ += static_cast<const sun::ast::PackExpansionAST&>(e).getPackName();
        out_ += "...";
        break;

      case ASTNodeType::LAMBDA:
        printLambda(static_cast<const sun::ast::LambdaAST&>(e));
        break;

      case ASTNodeType::FUNCTION:
        printFunction(static_cast<const FunctionAST&>(e));
        break;

      case ASTNodeType::IF:
        printIf(static_cast<const IfExprAST&>(e));
        break;

      case ASTNodeType::WHILE_LOOP: {
        // While parens are structural (eaten by the parser), unlike if
        // conditions where they arrive as a ParenExprAST
        const auto& n = static_cast<const sun::ast::WhileExprAST&>(e);
        out_ += "while (";
        printExpr(*n.getCondition());
        out_ += ") ";
        printBlockML(static_cast<const BlockExprAST&>(*n.getBody()));
        break;
      }

      case ASTNodeType::FOR_LOOP: {
        const auto& n = static_cast<const sun::ast::ForExprAST&>(e);
        out_ += "for (";
        if (n.getInit()) {
          printExpr(*n.getInit());
        }
        out_ += "; ";
        if (n.getCondition()) {
          printExpr(*n.getCondition());
        }
        out_ += "; ";
        if (n.getIncrement()) {
          printExpr(*n.getIncrement());
        }
        out_ += ") ";
        printBlockML(static_cast<const BlockExprAST&>(*n.getBody()));
        break;
      }

      case ASTNodeType::FOR_IN_LOOP: {
        const auto& n = static_cast<const sun::ast::ForInExprAST&>(e);
        out_ += n.isConst() ? "for (const " : "for (var ";
        out_ += n.getLoopVar();
        out_ += ": ";
        printType(n.getLoopVarType());
        out_ += " in ";
        printExpr(*n.getIterable());
        out_ += ") ";
        printBlockML(static_cast<const BlockExprAST&>(*n.getBody()));
        break;
      }

      case ASTNodeType::BLOCK:
        printBlockML(static_cast<const BlockExprAST&>(e));
        break;
      case ASTNodeType::SOURCE_FILE:
        printStmts(static_cast<const BlockExprAST&>(e).getBody());
        break;

      case ASTNodeType::UNSAFE_BLOCK: {
        const auto& n = static_cast<const sun::ast::UnsafeBlockAST&>(e);
        out_ += "unsafe ";
        if (n.isExpressionForm()) {
          printExpr(*n.getBody().getLastExpr());
        } else {
          printBlockAuto(n.getBody());
        }
        break;
      }

      case ASTNodeType::THROW: {
        const auto& statement = static_cast<const sun::ast::ThrowAST&>(e);
        out_ += "throw";
        if (statement.value) {
          out_ += ' ';
          printExpr(*statement.value);
        }
        break;
      }
      case ASTNodeType::TRY_CATCH: {
        const auto& statement = static_cast<const sun::ast::TryCatchAST&>(e);
        out_ += "try ";
        printBlockML(static_cast<const BlockExprAST&>(*statement.body));
        for (const auto& handler : statement.handlers) {
          out_ += " catch";
          if (handler.binding) {
            const auto& binding =
                static_cast<const sun::ast::VariableCreationAST&>(
                    *handler.binding);
            out_ += " (" + binding.getName() + ": ";
            printType(*binding.getTypeAnnotation());
            out_ += ')';
          }
          out_ += ' ';
          printBlockML(static_cast<const BlockExprAST&>(*handler.body));
        }
        break;
      }
      case ASTNodeType::RETURN: {
        const auto& n = static_cast<const sun::ast::ReturnExprAST&>(e);
        out_ += "return";
        if (n.hasValue()) {
          out_ += ' ';
          printExpr(*n.getValue());
        }
        break;
      }

      case ASTNodeType::BREAK_STMT:
        out_ += "break";
        break;

      case ASTNodeType::CONTINUE_STMT:
        out_ += "continue";
        break;

      case ASTNodeType::MATCH:
        printMatch(static_cast<const sun::ast::MatchExprAST&>(e));
        break;

      case ASTNodeType::CLASS_DEFINITION:
        printClass(static_cast<const sun::ast::ClassDefinitionAST&>(e));
        break;

      case ASTNodeType::INTERFACE_DEFINITION:
        printInterface(static_cast<const sun::ast::InterfaceDefinitionAST&>(e));
        break;

      case ASTNodeType::ENUM_DEFINITION:
        printEnum(static_cast<const EnumDefinitionAST&>(e));
        break;

      case ASTNodeType::MODULE:
        printModule(static_cast<const ModuleAST&>(e));
        break;

      case ASTNodeType::MANIFEST:
        printManifest(loc);
        break;

      // Statement forms without structured spans on their parts (using,
      // declare, import): verbatim slice, normalized ';'
      default: {
        std::string s = stripPublic(slice(loc));
        if (s.empty()) {
          out_ += stripPublic(e.toString());
          break;
        }
        while (!s.empty() &&
               (std::isspace(static_cast<unsigned char>(s.back())) ||
                s.back() == ';')) {
          s.pop_back();
        }
        out_ += s;
        break;
      }
    }
  }

  /** Writes a slice expression using formatted Sun source syntax. */
  void printSlice(const sun::ast::SliceExprAST& s) {
    if (!s.isRange()) {
      if (s.hasStart()) {
        printExpr(*s.getStart());
      }
      return;
    }
    if (s.hasStart()) {
      printExpr(*s.getStart());
    }
    out_ += ':';
    if (s.hasEnd()) {
      printExpr(*s.getEnd());
    }
  }
};

}  // namespace

/** Formats a parsed program with its original comments and source context. */
std::string formatProgram(const BlockExprAST& program,
                          const std::map<int, sun::parsing::Comment>& comments,
                          const std::string& source) {
  Formatter fmt(source, comments);
  return fmt.format(program);
}

/** Parses and formats Sun source text for the supplied file. */
std::string formatSource(const std::string& source,
                         const std::string& filePath) {
  std::istringstream dummy("");
  sun::parsing::Parser parser(dummy);
  parser.setCollectComments(true);
  parser.setFilePath(filePath);
  auto program = parser.parseString(source);
  if (!program) {
    throw sun::support::SunError(
        sun::support::SunError::Kind::Parse,
        "formatting failed: could not parse " + filePath);
  }
  return formatProgram(*program, parser.getComments(), source);
}

}  // namespace sun::parsing
