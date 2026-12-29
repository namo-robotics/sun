#pragma once

#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdlib>  // for strtod
#include <format>
#include <istream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "parsing/escapes.h"
#include "parsing/nfa.h"
#include "parsing/token_table.h"
#include "support/error.h"

/** Turns source text into syntax trees and provides source formatting. */
namespace sun::parsing {

/** Identifies the lexical categories recognized by the Sun parser. */
enum class TokenKind {
  TOK_EOF,
  COMMENT,        // // comment (skipped unless emitComments is set)
  BLOCK_COMMENT,  // /* comment */ (non-nested; skipped unless emitComments)
  DECLARE,        // declare keyword for explicit generic instantiation
  DEF,
  EXTERN,
  VAR,
  MANIFEST,      // manifest keyword for module metadata
  MODULE,        // module keyword (preferred over namespace)
  USING,         // using keyword for name lookup bindings
  EXCEPTION,     // bounded exception declaration
  CLASS,         // class keyword
  PARTIAL,       // partial keyword for class extensions
  PUBLIC,        // public keyword: visibility modifier (private is the default)
  PACKED_CLASS,  // packed_class keyword: class with no inter-field padding
  INTERFACE,     // interface keyword
  ENUM,          // enum keyword
  EXTENDS,       // single interface parent
  IMPLEMENTS,    // implements keyword
  THIS,          // this keyword
  NULL_LITERAL,  // null keyword
  TRUE_LITERAL,  // true keyword
  FALSE_LITERAL,  // false keyword
  IF,
  MATCH,  // match keyword for pattern matching
  ELSE,
  FOR,
  WHILE,
  BREAK,     // break keyword for loop control
  CONTINUE,  // continue keyword for loop control
  RETURN,
  FUNCTION,       // function keyword
  TEST_FUNCTION,  // test_function keyword: a function compiled only into the
                  // test binary
  TRY,            // try keyword for error handling
  CATCH,          // exception handler
  THROW,          // exception transfer
  THROWS,         // function may propagate an exception
  UNSAFE,         // unsafe keyword for unsafe blocks
  // Type keywords (must come before IDENTIFIER for priority)
  STATIC_PTR,       // static_ptr (pointer to immortal static data)
  PTR,              // ptr (unique/owning pointer with RAII)
  RAW_PTR,          // raw_ptr (non-owning pointer for C interop)
  REF,              // ref (reference type)
  CONST,            // const (constant variable / const ref / const method)
  ARRAY,            // array (fixed-size array type)
  ARROW,            // ->
  FAT_ARROW,        // =>
  UNDERSCORE,       // _
  TYPE_I8,          // i8
  TYPE_I16,         // i16
  TYPE_I32,         // i32
  TYPE_I64,         // i64
  TYPE_U8,          // u8
  TYPE_U16,         // u16
  TYPE_U32,         // u32
  TYPE_U64,         // u64
  TYPE_F32,         // f32
  TYPE_F64,         // f64
  TYPE_BOOL,        // bool
  TYPE_VOID,        // void
  TYPE_CHAR,        // char
  STRING,           // string literal "..."
  CHAR_LITERAL,     // character literal 'a' (one Unicode scalar value)
  BYTE_LITERAL,     // byte literal b'a' (one u8)
  TEMPLATE_STRING,  // template string literal `...` (may contain ${expr})
  BRACE_OPEN,       // {
  BRACE_CLOSE,      // }
  BRACKET_OPEN,     // [
  BRACKET_CLOSE,    // ]
  PLUS,             // +
  MINUS,            // -
  STAR,             // *
  SLASH,            // /
  PERCENT,          // %
  AMPERSAND,        // & (bitwise AND)
  PIPE,             // | (bitwise OR)
  CARET,            // ^ (bitwise XOR)
  LEFT_SHIFT,       // <<
  RIGHT_SHIFT,      // >>
  TILDE,            // ~ (bitwise NOT)
  // Compound assignment operators (desugared in the parser; never serialized)
  PLUS_ASSIGN,           // +=
  MINUS_ASSIGN,          // -=
  STAR_ASSIGN,           // *=
  SLASH_ASSIGN,          // /=
  PERCENT_ASSIGN,        // %=
  AMP_ASSIGN,            // &=
  PIPE_ASSIGN,           // |=
  CARET_ASSIGN,          // ^=
  LEFT_SHIFT_ASSIGN,     // <<=
  RIGHT_SHIFT_ASSIGN,    // >>=
  AND,                   // and (logical AND)
  OR,                    // or (logical OR)
  NOT,                   // not (logical NOT)
  LESS,                  // <
  LESS_EQUAL,            // <=
  GREATER,               // >
  GREATER_EQUAL,         // >=
  EQUAL,                 // =
  EQUAL_EQUAL,           // ==
  NOT_EQUAL,             // !=
  PAREN_OPEN,            // (
  PAREN_CLOSE,           // )
  COMMA,                 // ,
  SEMI_COLON,            // ;
  DOUBLE_COLON,          // ::
  COLON,                 // :
  QUESTION,              // ?
  ELLIPSIS,              // ...
  DOT,                   // .
  INTEGER,               // integer literal: 0, 1, 42, etc.
  FLOAT,                 // floating-point literal: 3.14, 1e5, 2.0, etc.
  INTRINSIC_IDENTIFIER,  // _name - intrinsic identifiers
  IDENTIFIER,
  // Suffixed numeric literals: 21u8, 1.5f32. Kept after FLOAT/INTEGER so an
  // equal-length match ties toward the plain literal (1e5 stays a FLOAT), and
  // TYPED_FLOAT before TYPED_INTEGER so 1e5f32 reads as a float with an f32
  // suffix, not an integer with an e5f32 one.
  TYPED_FLOAT,    // float literal with a type suffix: 1.5f32
  TYPED_INTEGER,  // integer literal with a type suffix: 21u8
  LIFETIME,       // lifetime name 'a (leading apostrophe, no closing quote)
  UNKNOWN,
  COUNT
};

inline const std::map<TokenKind, std::string> tokenRegexes = {
    {TokenKind::COMMENT, "//[^\r\n]*"},  // Line comments
    // Non-nested block comments; cannot match past the first */
    {TokenKind::BLOCK_COMMENT, "/\\*[^*]*\\*+([^/*][^*]*\\*+)*/"},
    {TokenKind::DECLARE, "declare"},
    {TokenKind::DEF, "def"},
    {TokenKind::EXTERN, "extern"},
    {TokenKind::VAR, "var"},
    {TokenKind::MANIFEST, "manifest"},
    {TokenKind::MODULE, "module"},
    {TokenKind::USING, "using"},
    {TokenKind::EXCEPTION, "exception"},
    {TokenKind::CLASS, "class"},
    {TokenKind::PARTIAL, "partial"},
    {TokenKind::PUBLIC, "public"},
    // Must precede CLASS's regex conceptually; longest-match makes
    // "packed_class" win over both "class" and IDENTIFIER
    {TokenKind::PACKED_CLASS, "packed_class"},
    {TokenKind::INTERFACE, "interface"},
    {TokenKind::ENUM, "enum"},
    {TokenKind::EXTENDS, "extends"},
    {TokenKind::IMPLEMENTS, "implements"},
    {TokenKind::THIS, "this"},
    {TokenKind::NULL_LITERAL, "null"},
    {TokenKind::TRUE_LITERAL, "true"},
    {TokenKind::FALSE_LITERAL, "false"},
    {TokenKind::IF, "if"},
    {TokenKind::MATCH, "match"},
    {TokenKind::ELSE, "else"},
    {TokenKind::FOR, "for"},
    {TokenKind::WHILE, "while"},
    {TokenKind::BREAK, "break"},
    {TokenKind::CONTINUE, "continue"},
    {TokenKind::FUNCTION, "function"},
    // Longest-match makes "test_function" win over IDENTIFIER
    {TokenKind::TEST_FUNCTION, "test_function"},
    {TokenKind::TRY, "try"},
    {TokenKind::CATCH, "catch"},
    {TokenKind::THROWS, "throws"},  // Must come before throw
    {TokenKind::THROW, "throw"},
    {TokenKind::UNSAFE, "unsafe"},
    {TokenKind::FAT_ARROW, "=>"},
    {TokenKind::ARROW, "->"},
    {TokenKind::UNDERSCORE, "_"},
    {TokenKind::STATIC_PTR, "static_ptr"},  // Must come before ptr
    {TokenKind::RAW_PTR, "raw_ptr"},        // Must come before ptr
    {TokenKind::PTR, "ptr"},
    {TokenKind::REF, "ref"},
    {TokenKind::CONST, "const"},
    {TokenKind::ARRAY, "array"},
    {TokenKind::BRACE_OPEN, "\\{"},
    {TokenKind::BRACE_CLOSE, "\\}"},
    {TokenKind::BRACKET_OPEN, "\\["},
    {TokenKind::BRACKET_CLOSE, "\\]"},
    {TokenKind::RETURN, "return"},
    // Type keywords (must come before IDENTIFIER)
    {TokenKind::TYPE_I8, "i8"},
    {TokenKind::TYPE_I16, "i16"},
    {TokenKind::TYPE_I32, "i32"},
    {TokenKind::TYPE_I64, "i64"},
    {TokenKind::TYPE_U8, "u8"},
    {TokenKind::TYPE_U16, "u16"},
    {TokenKind::TYPE_U32, "u32"},
    {TokenKind::TYPE_U64, "u64"},
    {TokenKind::TYPE_F32, "f32"},
    {TokenKind::TYPE_F64, "f64"},
    {TokenKind::TYPE_BOOL, "bool"},
    {TokenKind::TYPE_VOID, "void"},
    {TokenKind::TYPE_CHAR, "char"},
    {TokenKind::STRING, "\"([^\"\\\\]|\\\\.)*\""},
    // Deliberately permissive: the body is validated while decoding so that
    // 'ab', '' and a bad escape get a real diagnostic instead of the generic
    // "unrecognized token". b'…' outruns the IDENTIFIER match on `b` because
    // the longest match wins.
    {TokenKind::CHAR_LITERAL, "'([^'\\\\]|\\\\.)*'"},
    {TokenKind::BYTE_LITERAL, "b'([^'\\\\]|\\\\.)*'"},
    {TokenKind::TEMPLATE_STRING, "`([^`\\\\]|\\\\.)*`"},
    {TokenKind::INTRINSIC_IDENTIFIER, "_[a-zA-Z0-9_]+"},
    {TokenKind::IDENTIFIER, "[a-zA-Z][a-zA-Z0-9_]*"},
    // FLOAT must come before INTEGER so longer match wins (3.0 matches FLOAT,
    // not INTEGER)
    {TokenKind::FLOAT,
     "(0|[1-9][0-9]*)(\\.[0-9]+([eE][+-]?[0-9]+)?|[eE][+-]?[0-9]+)"},
    {TokenKind::INTEGER, "0[xb][a-zA-Z0-9_]*|0(_[0-9_]*)?|[1-9][0-9_]*"},
    // Accept unknown suffixes so decoding can report a useful diagnostic.
    // Prefixed integers are matched above and decoded with the same checks.
    {TokenKind::TYPED_FLOAT,
     "(0|[1-9][0-9]*)(\\.[0-9]+([eE][+-]?[0-9]+)?|[eE][+-]?[0-9]+)"
     "[a-zA-Z][a-zA-Z0-9]*"},
    {TokenKind::TYPED_INTEGER,
     "(0(_[0-9_]*)?|[1-9][0-9_]*)[a-zA-Z][a-zA-Z0-9_]*"},
    {TokenKind::PLUS, "\\+"},
    {TokenKind::MINUS, "-"},
    {TokenKind::STAR, "\\*"},
    {TokenKind::SLASH, "/"},
    {TokenKind::PERCENT, "%"},
    {TokenKind::AND, "and"},
    {TokenKind::OR, "or"},
    {TokenKind::NOT, "not"},
    {TokenKind::LEFT_SHIFT, "<<"},
    {TokenKind::RIGHT_SHIFT, ">>"},
    {TokenKind::TILDE, "~"},
    {TokenKind::PLUS_ASSIGN, "\\+="},
    {TokenKind::MINUS_ASSIGN, "-="},
    {TokenKind::STAR_ASSIGN, "\\*="},
    {TokenKind::SLASH_ASSIGN, "/="},
    {TokenKind::PERCENT_ASSIGN, "%="},
    {TokenKind::AMP_ASSIGN, "&="},
    {TokenKind::PIPE_ASSIGN, "\\|="},
    {TokenKind::CARET_ASSIGN, "\\^="},
    {TokenKind::LEFT_SHIFT_ASSIGN, "<<="},
    {TokenKind::RIGHT_SHIFT_ASSIGN, ">>="},
    {TokenKind::AMPERSAND, "&"},
    {TokenKind::PIPE, "\\|"},
    {TokenKind::CARET, "\\^"},
    {TokenKind::LESS_EQUAL, "<="},
    {TokenKind::LESS, "<"},
    {TokenKind::GREATER_EQUAL, ">="},
    {TokenKind::GREATER, ">"},
    {TokenKind::EQUAL_EQUAL, "=="},
    {TokenKind::NOT_EQUAL, "!="},
    {TokenKind::EQUAL, "="},
    {TokenKind::PAREN_OPEN, "\\("},
    {TokenKind::PAREN_CLOSE, "\\)"},
    {TokenKind::COMMA, ","},
    {TokenKind::SEMI_COLON, ";"},
    {TokenKind::DOUBLE_COLON, "::"},
    {TokenKind::COLON, ":"},
    {TokenKind::QUESTION, "\\?"},
    {TokenKind::ELLIPSIS, "\\.\\.\\."},
    {TokenKind::DOT, "\\."}};

/**
 * Map compound-assignment token kinds (+=, -=, ...) to the underlying
 * binary operator; nullopt for anything else. Shared by the parser,
 * semantic analysis, and codegen.
 */
inline std::optional<TokenKind> compoundToBinaryOp(TokenKind kind) {
  switch (kind) {
    case TokenKind::PLUS_ASSIGN:
      return TokenKind::PLUS;
    case TokenKind::MINUS_ASSIGN:
      return TokenKind::MINUS;
    case TokenKind::STAR_ASSIGN:
      return TokenKind::STAR;
    case TokenKind::SLASH_ASSIGN:
      return TokenKind::SLASH;
    case TokenKind::PERCENT_ASSIGN:
      return TokenKind::PERCENT;
    case TokenKind::AMP_ASSIGN:
      return TokenKind::AMPERSAND;
    case TokenKind::PIPE_ASSIGN:
      return TokenKind::PIPE;
    case TokenKind::CARET_ASSIGN:
      return TokenKind::CARET;
    case TokenKind::LEFT_SHIFT_ASSIGN:
      return TokenKind::LEFT_SHIFT;
    case TokenKind::RIGHT_SHIFT_ASSIGN:
      return TokenKind::RIGHT_SHIFT;
    default:
      return std::nullopt;
  }
}

/**
 * The spelling of a keyword token (a token whose regex is a bare word, so it
 * would otherwise lex as an identifier); nullopt for any other kind. Derived
 * from the regex table so a new keyword is covered without a second list.
 */
inline std::optional<std::string_view> getKeywordSpelling(TokenKind kind) {
  static const std::array<std::optional<std::string_view>,
                          static_cast<size_t>(TokenKind::COUNT)>
      table = [] {
        std::array<std::optional<std::string_view>,
                   static_cast<size_t>(TokenKind::COUNT)>
            a{};
        for (const auto& [k, re] : tokenRegexes) {
          if (k == TokenKind::IDENTIFIER || re.empty() ||
              !std::isalpha(static_cast<unsigned char>(re[0]))) {
            continue;
          }
          bool word = true;
          for (char c : re) {
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') {
              word = false;
              break;
            }
          }
          if (word) {
            a[static_cast<size_t>(k)] = std::string_view(re);
          }
        }
        return a;
      }();
  return table[static_cast<size_t>(kind)];
}

/** Reports whether the token category is a language keyword. */
inline bool isKeyword(TokenKind kind) {
  return getKeywordSpelling(kind).has_value();
}

/**
 * Lookup table for simple token metadata (text and precedence)
 */
struct TokenInfo {
  std::string_view text;
  int precedence = -1;
};

/** Returns the token category information. */
inline const std::map<TokenKind, TokenInfo>& getTokenInfo() {
  static const std::map<TokenKind, TokenInfo> tokenInfo = {
      {TokenKind::TOK_EOF, {""}},
      {TokenKind::DECLARE, {"declare"}},
      {TokenKind::DEF, {"def"}},
      {TokenKind::EXTERN, {"extern"}},
      {TokenKind::VAR, {"var"}},
      {TokenKind::MANIFEST, {"manifest"}},
      {TokenKind::MODULE, {"module"}},
      {TokenKind::USING, {"using"}},
      {TokenKind::EXCEPTION, {"exception"}},
      {TokenKind::CLASS, {"class"}},
      {TokenKind::PARTIAL, {"partial"}},
      {TokenKind::PUBLIC, {"public"}},
      {TokenKind::PACKED_CLASS, {"packed_class"}},
      {TokenKind::INTERFACE, {"interface"}},
      {TokenKind::ENUM, {"enum"}},
      {TokenKind::EXTENDS, {"extends"}},
      {TokenKind::IMPLEMENTS, {"implements"}},
      {TokenKind::THIS, {"this"}},
      {TokenKind::NULL_LITERAL, {"null"}},
      {TokenKind::TRUE_LITERAL, {"true"}},
      {TokenKind::FALSE_LITERAL, {"false"}},
      {TokenKind::IF, {"if"}},
      {TokenKind::MATCH, {"match"}},
      {TokenKind::ELSE, {"else"}},
      {TokenKind::FOR, {"for"}},
      {TokenKind::WHILE, {"while"}},
      {TokenKind::BREAK, {"break"}},
      {TokenKind::CONTINUE, {"continue"}},
      {TokenKind::RETURN, {"return"}},
      {TokenKind::FUNCTION, {"function"}},
      {TokenKind::TEST_FUNCTION, {"test_function"}},
      {TokenKind::TRY, {"try"}},
      {TokenKind::CATCH, {"catch"}},
      {TokenKind::THROWS, {"throws"}},
      {TokenKind::THROW, {"throw"}},
      {TokenKind::UNSAFE, {"unsafe"}},
      {TokenKind::STATIC_PTR, {"static_ptr"}},
      {TokenKind::PTR, {"ptr"}},
      {TokenKind::RAW_PTR, {"raw_ptr"}},
      {TokenKind::REF, {"ref"}},
      {TokenKind::CONST, {"const"}},
      {TokenKind::ARRAY, {"array"}},
      {TokenKind::ARROW, {"->"}},
      {TokenKind::FAT_ARROW, {"=>"}},
      {TokenKind::UNDERSCORE, {"_"}},
      {TokenKind::TYPE_I8, {"i8"}},
      {TokenKind::TYPE_I16, {"i16"}},
      {TokenKind::TYPE_I32, {"i32"}},
      {TokenKind::TYPE_I64, {"i64"}},
      {TokenKind::TYPE_U8, {"u8"}},
      {TokenKind::TYPE_U16, {"u16"}},
      {TokenKind::TYPE_U32, {"u32"}},
      {TokenKind::TYPE_U64, {"u64"}},
      {TokenKind::TYPE_F32, {"f32"}},
      {TokenKind::TYPE_F64, {"f64"}},
      {TokenKind::TYPE_BOOL, {"bool"}},
      {TokenKind::TYPE_VOID, {"void"}},
      {TokenKind::TYPE_CHAR, {"char"}},
      {TokenKind::BRACE_OPEN, {"{"}},
      {TokenKind::BRACE_CLOSE, {"}"}},
      {TokenKind::BRACKET_OPEN, {"["}},
      {TokenKind::BRACKET_CLOSE, {"]"}},
      {TokenKind::PAREN_OPEN, {"("}},
      {TokenKind::PAREN_CLOSE, {")"}},
      {TokenKind::COMMA, {","}},
      {TokenKind::SEMI_COLON, {";"}},
      {TokenKind::DOUBLE_COLON, {"::"}},
      {TokenKind::COLON, {":"}},
      {TokenKind::QUESTION, {"?"}},
      {TokenKind::ELLIPSIS, {"..."}},
      {TokenKind::DOT, {"."}},
      {TokenKind::EQUAL, {"="}},
      {TokenKind::UNKNOWN, {""}},
      // Operators with precedence
      {TokenKind::PLUS, {"+", 20}},
      {TokenKind::MINUS, {"-", 20}},
      {TokenKind::STAR, {"*", 40}},
      {TokenKind::SLASH, {"/", 40}},
      {TokenKind::PERCENT, {"%", 40}},
      {TokenKind::LEFT_SHIFT, {"<<", 15}},
      {TokenKind::RIGHT_SHIFT, {">>", 15}},
      {TokenKind::AMPERSAND, {"&", 8}},
      {TokenKind::CARET, {"^", 7}},
      {TokenKind::PIPE, {"|", 6}},
      {TokenKind::AND, {"and", 5}},
      {TokenKind::OR, {"or", 4}},
      {TokenKind::NOT, {"not", -1}},
      {TokenKind::TILDE, {"~", -1}},
      {TokenKind::PLUS_ASSIGN, {"+=", -1}},
      {TokenKind::MINUS_ASSIGN, {"-=", -1}},
      {TokenKind::STAR_ASSIGN, {"*=", -1}},
      {TokenKind::SLASH_ASSIGN, {"/=", -1}},
      {TokenKind::PERCENT_ASSIGN, {"%=", -1}},
      {TokenKind::AMP_ASSIGN, {"&=", -1}},
      {TokenKind::PIPE_ASSIGN, {"|=", -1}},
      {TokenKind::CARET_ASSIGN, {"^=", -1}},
      {TokenKind::LEFT_SHIFT_ASSIGN, {"<<=", -1}},
      {TokenKind::RIGHT_SHIFT_ASSIGN, {">>=", -1}},
      {TokenKind::LESS, {"<", 10}},
      {TokenKind::LESS_EQUAL, {"<=", 10}},
      {TokenKind::GREATER, {">", 10}},
      {TokenKind::GREATER_EQUAL, {">=", 10}},
      {TokenKind::EQUAL_EQUAL, {"==", 10}},
      {TokenKind::NOT_EQUAL, {"!=", 10}},
  };
  return tokenInfo;
}

/** A scanned token with its category, source position, and spelling. */
struct Token {
  TokenKind kind;
  std::variant<std::monostate,  // No value: EOF, keywords, operators, UNKNOWN
               std::string,     // IDENTIFIER, STRING
               uint64_t,        // INTEGER (digits only, never negative),
                                // CHAR_LITERAL, BYTE_LITERAL
               double           // FLOAT
               >
      value;
  sun::support::SourceLocation start;
  sun::support::SourceLocation end;
  std::string text;
  int precedence = -1;
  // Type suffix of a TYPED_INTEGER/TYPED_FLOAT literal ("u8", "f32"); empty
  // for every other kind.
  std::string suffix;

  /**
   * Generic factory for simple tokens (uses lookup table).
   * Indexes a flat array rather than searching getTokenInfo()'s std::map:
   * this runs once per operator/keyword/punctuation token, and a red-black
   * tree walk per token was measurable in the lexer's profile.
   */
  static Token make(TokenKind k, const sun::support::SourceLocation& s,
                    const sun::support::SourceLocation& e) {
    static const std::array<const TokenInfo*,
                            static_cast<size_t>(TokenKind::COUNT)>
        byKind = [] {
          std::array<const TokenInfo*, static_cast<size_t>(TokenKind::COUNT)>
              a{};
          for (const auto& [kind, info] : getTokenInfo()) {
            a[static_cast<size_t>(kind)] = &info;
          }
          return a;
        }();

    const TokenInfo* info = byKind[static_cast<size_t>(k)];
    if (info) {
      return {k, std::monostate{},        s,
              e, std::string(info->text), info->precedence};
    }
    return {k, std::monostate{}, s, e, "", -1};
  }

  /**
   * Factories for value-carrying tokens
   */
  static Token eof(const sun::support::SourceLocation& pos) {
    return make(TokenKind::TOK_EOF, pos, pos);
  }

  /** Creates an identifier token with its spelling and source range. */
  static Token identifier(std::string id, const sun::support::SourceLocation& s,
                          const sun::support::SourceLocation& e) {
    return {TokenKind::IDENTIFIER, id, s, e, std::move(id)};
  }

  /** Creates a built-in identifier token with its source range. */
  static Token intrinsicIdentifier(std::string id,
                                   const sun::support::SourceLocation& s,
                                   const sun::support::SourceLocation& e) {
    return {TokenKind::INTRINSIC_IDENTIFIER, id, s, e, std::move(id)};
  }

  /** Creates an integer token retaining its value and original spelling. */
  static Token integer(uint64_t num, const sun::support::SourceLocation& s,
                       const sun::support::SourceLocation& e, std::string txt) {
    return {TokenKind::INTEGER, num, s, e, std::move(txt)};
  }

  /** Creates a floating-point token retaining its value and spelling. */
  static Token floatNum(double num, const sun::support::SourceLocation& s,
                        const sun::support::SourceLocation& e,
                        std::string txt) {
    return {TokenKind::FLOAT, num, s, e, std::move(txt)};
  }

  /**
   * Factories for suffixed numeric literals (21u8, 1.5f32); the lexer has
   * already validated the suffix.
   */
  static Token typedInteger(uint64_t num, std::string suffix,
                            const sun::support::SourceLocation& s,
                            const sun::support::SourceLocation& e,
                            std::string txt) {
    Token t{TokenKind::TYPED_INTEGER, num, s, e, std::move(txt)};
    t.suffix = std::move(suffix);
    return t;
  }

  /** Creates a floating-point token with an explicit numeric type suffix. */
  static Token typedFloat(double num, std::string suffix,
                          const sun::support::SourceLocation& s,
                          const sun::support::SourceLocation& e,
                          std::string txt) {
    Token t{TokenKind::TYPED_FLOAT, num, s, e, std::move(txt)};
    t.suffix = std::move(suffix);
    return t;
  }

  /** Creates a string token with its decoded contents and source range. */
  static Token stringLiteral(std::string str,
                             const sun::support::SourceLocation& s,
                             const sun::support::SourceLocation& e) {
    return {TokenKind::STRING, std::move(str), s, e, ""};
  }

  /**
   * Character ('a') and byte (b'a') literal factory; `value` is the decoded
   * Unicode scalar value or byte.
   */
  static Token charLiteral(TokenKind k, uint64_t value,
                           const sun::support::SourceLocation& s,
                           const sun::support::SourceLocation& e,
                           std::string txt) {
    return {k, value, s, e, std::move(txt)};
  }

  /**
   * Lifetime name factory; `name` carries the bare name without the
   * apostrophe ('a lexes as LIFETIME with name "a").
   */
  static Token lifetime(std::string name, const sun::support::SourceLocation& s,
                        const sun::support::SourceLocation& e) {
    return {TokenKind::LIFETIME, name, s, e, "'" + std::move(name)};
  }

  /**
   * Comment token factory (COMMENT or BLOCK_COMMENT); text is the raw
   * comment including delimiters
   */
  static Token comment(TokenKind k, std::string txt,
                       const sun::support::SourceLocation& s,
                       const sun::support::SourceLocation& e) {
    return {k, txt, s, e, std::move(txt)};
  }

  /**
   * Template string token factory
   */
  static Token templateString(std::string str,
                              const sun::support::SourceLocation& s,
                              const sun::support::SourceLocation& e) {
    return {TokenKind::TEMPLATE_STRING, std::move(str), s, e, ""};
  }

  /** Reports whether this token marks the end of the input. */
  bool isEof() const { return kind == TokenKind::TOK_EOF; }

  /** Returns the identifier stored by this object. */
  std::optional<std::string> getIdentifier() const {
    if (kind == TokenKind::IDENTIFIER ||
        kind == TokenKind::INTRINSIC_IDENTIFIER) {
      return std::get<std::string>(value);
    }
    return std::nullopt;
  }

  /** Reports whether this token names a built-in operation. */
  bool isIntrinsicIdentifier() const {
    return kind == TokenKind::INTRINSIC_IDENTIFIER;
  }

  /**
   * Digits of an integer literal as a value. The lexer has already rejected
   * anything above the u64 maximum, and a leading minus is a separate token.
   */
  std::optional<uint64_t> getInteger() const {
    if (kind == TokenKind::INTEGER || kind == TokenKind::TYPED_INTEGER) {
      return std::get<uint64_t>(value);
    }
    return std::nullopt;
  }

  /** Returns the floating-point token value. */
  std::optional<double> getFloat() const {
    if (kind == TokenKind::FLOAT || kind == TokenKind::TYPED_FLOAT) {
      return std::get<double>(value);
    }
    return std::nullopt;
  }

  /**
   * Bare name of a lifetime token ('a yields "a").
   */
  std::optional<std::string> getLifetimeName() const {
    if (kind == TokenKind::LIFETIME) {
      return std::get<std::string>(value);
    }
    return std::nullopt;
  }

  /**
   * Decoded scalar value of a character literal, or byte of a byte literal.
   */
  std::optional<uint64_t> getCharValue() const {
    if (kind == TokenKind::CHAR_LITERAL || kind == TokenKind::BYTE_LITERAL) {
      return std::get<uint64_t>(value);
    }
    return std::nullopt;
  }

  /** Returns the string token value. */
  std::optional<std::string> getString() const {
    if (kind == TokenKind::STRING) {
      return std::get<std::string>(value);
    }
    return std::nullopt;
  }

  /**
   * Get template string content
   */
  std::optional<std::string> getTemplateString() const {
    if (kind == TokenKind::TEMPLATE_STRING) {
      return std::get<std::string>(value);
    }
    return std::nullopt;
  }
};

/** Creates a token scanner reading from the supplied input stream. */
class Lexer {
 public:
  // End of input. Distinct from any byte value: currentChar is an int so that
  // byte 0xFF does not alias EOF the way a signed char would.
  static constexpr int kEof = -1;

 private:
  // The whole input is read up front, so scanning never touches the stream.
  // Reading byte-at-a-time through istream::get() cost ~70% of lexing time
  // (virtual streambuf dispatch + sentry per byte, plus growing the buffer one
  // char at a time); a slurped buffer makes advance() a load and two adds.
  int currentChar = ' ';
  const TokenTable* dfa_ = &getTokenTable();
  sun::support::SourceLocation currentPos{1, 1, 0};
  // When set, comments are returned as tokens instead of skipped
  // (deliberately preserved across resetInput)
  bool emitComments_ = false;

  std::string buffer;

  /** Reports whether a byte separates tokens as whitespace. */
  static bool isTokenWhitespace(int c) {
    return c == ' ' || c == '\n' || c == '\t' || c == '\r';
  }

  /**
   * The valid type suffixes of a numeric literal: one per integer type
   * (21u8), and f32/f64 for floats (1.5f32).
   */
  static bool isIntegerSuffix(std::string_view s) {
    return s == "i8" || s == "i16" || s == "i32" || s == "i64" || s == "u8" ||
           s == "u16" || s == "u32" || s == "u64";
  }

  /** Reports whether a literal suffix denotes a floating-point type. */
  static bool isFloatSuffix(std::string_view s) {
    return s == "f32" || s == "f64";
  }

  /** Reports a malformed literal at its source position. */
  [[noreturn]] void literalError(const sun::support::SourceLocation& at,
                                 const std::string& message) const {
    sun::support::logParsingError(
        at, message, getSourceLine(at.line),
        at.line > 1 ? getSourceLine(at.line - 1) : "");
  }

  /**
   * Decode the body of a character literal ('a') or a byte literal (b'a') --
   * the text between the quotes, which the token regex has already delimited.
   *
   * A character literal holds one Unicode scalar value: the source is UTF-8,
   * `\xNN` reaches U+0000..U+007F, and `\u{...}` names anything above that. A
   * byte literal holds one byte: the source must be ASCII and `\xNN` covers
   * 00..FF.
   */
  uint64_t decodeLiteralBody(std::string_view body, bool isByte,
                             const sun::support::SourceLocation& at) const {
    const std::string what = isByte ? "byte literal" : "character literal";
    const std::string quoted = isByte ? "b'...'" : "'...'";

    if (body.empty()) {
      literalError(at, "Empty " + what + "; " + quoted +
                           " must hold exactly one " +
                           (isByte ? "byte" : "character"));
    }

    uint32_t value = 0;
    size_t consumed = 0;

    if (body[0] != '\\') {
      int length = 1;
      if (isByte) {
        if (static_cast<unsigned char>(body[0]) >= 0x80) {
          literalError(at,
                       "A byte literal holds a single byte, so it cannot hold "
                       "a non-ASCII character; write the character as '...' or "
                       "the byte as b'\\xNN'");
        }
        value = static_cast<unsigned char>(body[0]);
      } else {
        auto scalar = sun::parsing::decodeUtf8(body, length);
        if (!scalar) {
          literalError(at, "Character literal is not valid UTF-8");
        }
        value = *scalar;
      }
      consumed = static_cast<size_t>(length);
    } else {
      if (body.size() < 2) {
        literalError(at, "Unfinished escape sequence in " + what);
      }
      const char next = body[1];
      consumed = 2;

      if (next == '\'') {
        value = '\'';
      } else if (next == '"') {
        value = '"';
      } else if (auto simple = sun::parsing::simple(next)) {
        value = static_cast<unsigned char>(*simple);
      } else if (next == 'x') {
        if (body.size() < 4 || sun::parsing::hexDigit(body[2]) < 0 ||
            sun::parsing::hexDigit(body[3]) < 0) {
          literalError(at, "\\x needs exactly two hex digits, as in " +
                               std::string(isByte ? "b'\\x7F'" : "'\\x7F'"));
        }
        value = static_cast<uint32_t>(sun::parsing::hexDigit(body[2]) * 16 +
                                      sun::parsing::hexDigit(body[3]));
        // Above 0x7F a byte and a scalar value stop agreeing, so a character
        // literal spells those with \u{...} instead.
        if (!isByte && value > 0x7F) {
          literalError(at,
                       "\\x in a character literal only reaches \\x7F; write "
                       "\\u{" +
                           toHex(value) + "} for U+" + toHex(value));
        }
        consumed = 4;
      } else if (next == 'u') {
        if (isByte) {
          literalError(at,
                       "\\u{...} names a Unicode scalar value, which does not "
                       "fit in a byte; use a character literal '\\u{...}'");
        }
        if (body.size() < 4 || body[2] != '{') {
          literalError(at,
                       "\\u must be followed by a braced hex scalar "
                       "value, as in '\\u{1F600}'");
        }
        size_t i = 3;
        int digits = 0;
        uint32_t scalar = 0;
        while (i < body.size() && body[i] != '}') {
          int digit = sun::parsing::hexDigit(body[i]);
          if (digit < 0) {
            literalError(at, "'" + std::string(1, body[i]) +
                                 "' is not a hex digit in \\u{...}");
          }
          if (++digits > 6) {
            literalError(at, "\\u{...} takes at most six hex digits");
          }
          scalar = scalar * 16 + static_cast<uint32_t>(digit);
          ++i;
        }
        if (digits == 0) {
          literalError(at, "\\u{} needs at least one hex digit");
        }
        if (i >= body.size()) {
          literalError(at, "\\u{...} is missing its '}'");
        }
        if (scalar > sun::parsing::kMaxScalar) {
          literalError(at, "U+" + toHex(scalar) +
                               " is above the highest Unicode scalar value, "
                               "U+10FFFF");
        }
        if (sun::parsing::isSurrogate(scalar)) {
          literalError(at, "U+" + toHex(scalar) +
                               " is a UTF-16 surrogate, not a Unicode scalar "
                               "value");
        }
        value = scalar;
        consumed = i + 1;  // past the '}'
      } else {
        literalError(
            at, "Unknown escape '\\" + std::string(1, next) + "' in " + what);
      }
    }

    if (consumed != body.size()) {
      literalError(at, "A " + what + " holds exactly one " +
                           (isByte ? "byte" : "character") + "; " + quoted +
                           " has more than one");
    }
    return value;
  }

  /**
   * Decode an integer body while checking separators and overflow.
   */
  uint64_t decodeIntegerDigits(const std::string& digits,
                               const sun::support::SourceLocation& at,
                               int base = 10, size_t start = 0) const {
    uint64_t value = 0;
    bool previousDigit = false;
    for (size_t i = start; i < digits.size(); ++i) {
      if (digits[i] == '_') {
        int next =
            i + 1 < digits.size() ? sun::parsing::hexDigit(digits[i + 1]) : -1;
        if (!previousDigit || next < 0 || next >= base) {
          literalError(at, "Digit separators must appear between digits");
        }
        previousDigit = false;
        continue;
      }
      int digit = sun::parsing::hexDigit(digits[i]);
      if (digit < 0 || digit >= base) {
        literalError(at, "Malformed integer literal '" + digits + "'");
      }
      if (value > (UINT64_MAX - digit) / base) {
        literalError(at, "Integer literal " + digits +
                             " is too large; the largest integer literal is " +
                             std::to_string(UINT64_MAX) + " (the u64 maximum)");
      }
      value = value * base + digit;
      previousDigit = true;
    }
    if (!previousDigit) {
      literalError(at, "Malformed integer literal '" + digits + "'");
    }
    return value;
  }

  /** Formats a code point as hexadecimal for diagnostic messages. */
  static std::string toHex(uint32_t value) {
    static const char* kDigits = "0123456789ABCDEF";
    std::string out;
    do {
      out.insert(out.begin(), kDigits[value % 16]);
      value /= 16;
    } while (value != 0);
    return out;
  }

  /**
   * Process escape sequences in regular string literals.
   * Mirrors InterpolatedStringParser::processEscapes (template strings),
   * with \" instead of the template-specific \` and \$. The shared core
   * for control-character and backslash escapes comes from
   * sun::parsing::simple.
   */
  std::string processStringEscapes(
      std::string_view raw, const sun::support::SourceLocation& at) const {
    std::string result;
    result.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); i++) {
      if (raw[i] == '\\' && i + 1 < raw.size()) {
        char next = raw[i + 1];
        if (next == '"') {
          result += '"';
        } else if (auto c = sun::parsing::simple(next)) {
          result += *c;
        } else if (next == 'x') {
          auto byte = sun::parsing::hexByte(raw.substr(i + 2));
          if (!byte) {
            literalError(at, "\\x needs exactly two hex digits");
          }
          result += *byte;
          i += 2;
        } else {
          // Unknown escape - keep as-is
          result += raw[i];
          result += next;
        }
        i++;  // Skip the escaped character
      } else {
        result += raw[i];
      }
    }
    return result;
  }

  /**
   * Read the entire stream into buffer. Called once per input.
   * Bulk reads, not istreambuf_iterator: the iterator form goes through the
   * streambuf one character at a time and cost ~20% of total lexing
   * instructions, which is the very per-byte overhead the slurp exists to
   * avoid. istream::read() hands off to sgetn() and memcpys whole chunks.
   */
  void slurp(std::istream& in) {
    buffer.clear();
    char chunk[64 * 1024];
    while (in.read(chunk, sizeof chunk) || in.gcount() > 0) {
      buffer.append(chunk, static_cast<size_t>(in.gcount()));
    }
  }

  /**
   * Consume one byte and advance line/column. Returns kEof at end of input,
   * otherwise the byte value in 0..255. This is the single owner of the
   * lexer's position: nothing else moves currentPos forward.
   */
  int advance() {
    if (currentPos.offset >= static_cast<int>(buffer.size())) {
      currentChar = kEof;
      return kEof;
    }
    currentChar = static_cast<unsigned char>(buffer[currentPos.offset]);

    ++currentPos.offset;
    if (currentChar == '\n') {
      ++currentPos.line;
      currentPos.column = 1;
    } else {
      ++currentPos.column;
    }

    return currentChar;
  }

  /** Reads the next input byte without consuming it. */
  int peekByte() const {
    if (currentPos.offset >= static_cast<int>(buffer.size())) {
      return kEof;
    }
    return static_cast<unsigned char>(buffer[currentPos.offset]);
  }

  /**
   * Commit a scan position without a whole-SourceLocation copy-assign.
   * SourceLocation carries an optional<std::string> filePath and three
   * optional<int>s that the lexer never sets, and assigning them cost one
   * optional<string> copy-assignment per token. Only the three coordinates
   * actually change.
   */
  void commitPosition(int line, int col, int off) {
    currentPos.line = line;
    currentPos.column = col;
    currentPos.offset = off;
    currentChar = static_cast<unsigned char>(buffer[off]);
  }

 public:
  /** Updates the position stored by this object. */
  void setPosition(const sun::support::SourceLocation& pos) {
    currentPos = pos;
    // pos.offset == buffer.size() is routine (rewinding to the end of the last
    // token at EOF); indexing the terminating null there is well-defined.
    currentChar = static_cast<unsigned char>(buffer[pos.offset]);
  }

  /** Returns the position stored by this object. */
  sun::support::SourceLocation getPosition() const { return currentPos; }

  /**
   * Extract source text substring from buffer (for storing generic method
   * source)
   */
  std::string getSourceText(int startOffset, int endOffset) const {
    if (startOffset < 0 || endOffset > static_cast<int>(buffer.size()) ||
        startOffset >= endOffset) {
      return "";
    }
    return buffer.substr(startOffset, endOffset - startOffset);
  }

  /**
   * Get a specific line from the source buffer (1-indexed)
   */
  std::string getSourceLine(int lineNum) const {
    if (lineNum < 1 || buffer.empty()) {
      return "";
    }

    int currentLine = 1;
    size_t lineStart = 0;

    // Find the start of the requested line
    for (size_t i = 0; i < buffer.size(); ++i) {
      if (currentLine == lineNum) {
        lineStart = i;
        break;
      }
      if (buffer[i] == '\n') {
        ++currentLine;
        if (currentLine == lineNum) {
          lineStart = i + 1;
          break;
        }
      }
    }

    if (currentLine < lineNum) {
      return "";  // Line not found
    }

    // Find the end of the line
    size_t lineEnd = lineStart;
    while (lineEnd < buffer.size() && buffer[lineEnd] != '\n') {
      ++lineEnd;
    }

    return buffer.substr(lineStart, lineEnd - lineStart);
  }

 public:
  /**
   * Build the full regex string once (expensive string operations).
   * Public so tests can determinize the same pattern the lexer uses.
   */
  static const std::string& getStaticFullRegex() {
    static std::string fullRegex = []() {
      std::string regex = "[ \n\t\r]*(";
      int N = static_cast<int>(TokenKind::COUNT);
      std::vector<std::string> regexes;
      for (auto i = 0; i < N; ++i) {
        TokenKind kind = static_cast<TokenKind>(i);
        if (tokenRegexes.find(kind) == tokenRegexes.end()) {
          continue;
        }
        std::string regexStr = tokenRegexes.at(kind);
        regexes.push_back(std::format("(?<{}>{})", i, regexStr));
      }
      for (size_t i = 0; i < regexes.size(); ++i) {
        regex += regexes[i];
        if (i < regexes.size() - 1) {
          regex += "|";
        }
      }
      regex += ")";
      return regex;
    }();
    return fullRegex;
  }

  /** Returns a lazy reference matcher for regex capture tests and diagnostics.
   * Token scanning uses the immutable build-generated table instead.
   */
  static DFA& getTokenDFA() {
    static DFA tokenDFA = RegexParser().parse(getStaticFullRegex());
    return tokenDFA;
  }

  /** Creates a token scanner reading from the supplied input stream. */
  explicit Lexer(std::istream& in) { slurp(in); }

  /** Controls whether the lexer emits comments as tokens. */
  void setEmitComments(bool emit) { emitComments_ = emit; }

  /** Reports whether scanning retains comments as tokens. */
  bool emitComments() const { return emitComments_; }

  /**
   * Point the lexer at a new input. There is no per-lexer scan state beyond
   * the buffer and position; the token DFA is shared and stateless.
   */
  void resetInput(std::istream& in) {
    currentChar = ' ';
    currentPos = sun::support::SourceLocation{1, 1, 0};
    slurp(in);
  }

  /**
   * Copying a Lexer would duplicate a position into a shared stream; move only
   */
  Lexer(const Lexer&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  Lexer& operator=(const Lexer&) = delete;
  /** Creates a token scanner reading from the supplied input stream. */
  Lexer(Lexer&&) noexcept = default;
  /** Transfers the stored state from another instance during move assignment.
   */
  Lexer& operator=(Lexer&&) noexcept = default;
  /** Destroys this object and releases its owned members. */
  ~Lexer() = default;

  /** Scans and returns the next token from the input. */
  Token getNextToken() {
    const TokenTable& dfa = *dfa_;

    // The scan runs on locals rather than through advance(), so the position
    // triple stays in registers instead of being written to members on every
    // byte; currentPos is committed once, at the end, via setPosition().
    // buffer never grows during a scan (the input is slurped up front), so
    // data stays valid throughout.
    const char* const data = buffer.data();
    const int size = static_cast<int>(buffer.size());
    int off = currentPos.offset;
    int line = currentPos.line;
    int col = currentPos.column;

    // Skip leading whitespace directly. Equivalent to the master regex's
    // "[ \n\t\r]*" prefix: no token pattern starts with whitespace, and the
    // prefix sits outside every named group, so the match starts here.
    while (off < size) {
      const char c = data[off];
      if (c == ' ' || c == '\t' || c == '\r') {
        ++off;
        ++col;
      } else if (c == '\n') {
        ++off;
        ++line;
        col = 1;
      } else {
        break;
      }
    }

    const int startOffset = off;
    const int startLine = line;
    const int startCol = col;

    if (off >= size) {
      commitPosition(line, col, off);
      return Token::eof(currentPos);
    }

    // A leading apostrophe is either a lifetime name ('a) or a character
    // literal ('a', '\n'). The two cannot share the regex table: the
    // character-literal pattern runs to the NEXT apostrophe anywhere in the
    // input, so longest-match would swallow "'a>(... '" whole. Decided by
    // hand instead: an apostrophe followed by a name with no closing quote
    // right after it is a lifetime; everything else falls through to the
    // table, which owns character literals and their diagnostics.
    if (data[off] == '\'' && off + 1 < size &&
        (std::isalpha(static_cast<unsigned char>(data[off + 1])) ||
         data[off + 1] == '_')) {
      int nameEnd = off + 1;
      while (nameEnd < size &&
             (std::isalnum(static_cast<unsigned char>(data[nameEnd])) ||
              data[nameEnd] == '_')) {
        ++nameEnd;
      }
      if (nameEnd >= size || data[nameEnd] != '\'') {
        std::string name(data + off + 1,
                         static_cast<size_t>(nameEnd - off - 1));
        sun::support::SourceLocation startPos{line, col, off};
        sun::support::SourceLocation endPos{line, col + (nameEnd - off),
                                            nameEnd};
        commitPosition(line, col + (nameEnd - off), nameEnd);
        return Token::lifetime(std::move(name), startPos, endPos);
      }
    }

    // Longest match wins; ties go to the lowest TokenKind index, which the DFA
    // precomputes as each state's acceptKind. The position triple is
    // snapshotted at every accept -- so rewinding to the last accept restores
    // the right line/column even for a match spanning newlines (block
    // comments, multi-line strings) with no recomputation.
    int32_t st = dfa.startState();
    int32_t bestKind = DFA::kNoAccept;
    int bestOffset = startOffset;
    int bestLine = startLine;
    int bestCol = startCol;

    while (off < size) {
      const unsigned char c = static_cast<unsigned char>(data[off]);
      st = dfa.step(st, c);
      ++off;
      if (c == '\n') {
        ++line;
        col = 1;
      } else {
        ++col;
      }
      if (DFA::isDead(st)) {
        break;
      }
      const int32_t kindHere = dfa.acceptKind(st);
      if (kindHere >= 0) {
        bestKind = kindHere;
        bestOffset = off;
        bestLine = line;
        bestCol = col;
      }
    }

    if (bestKind < 0 || bestOffset == startOffset) {
      sun::support::SourceLocation at{startLine, startCol, startOffset};
      commitPosition(startLine, startCol, startOffset);
      std::string sourceLine = getSourceLine(at.line);
      sun::support::logParsingError(
          at,
          "Unrecognized token '" + std::string(1, buffer[startOffset]) + "'",
          sourceLine, at.line > 1 ? getSourceLine(at.line - 1) : "");
    }

    sun::support::SourceLocation startPos{startLine, startCol, startOffset};
    sun::support::SourceLocation endPos{bestLine, bestCol, bestOffset};
    TokenKind kind = static_cast<TokenKind>(bestKind);
    commitPosition(bestLine, bestCol, bestOffset);

    /**
     * The matched bytes, as a view into the lexer's own buffer. Only the
     * value-carrying kinds below materialize a string from it -- operators,
     * keywords and punctuation take their text from the static table, and a
     * skipped comment needs no text at all.
     */
    const std::string_view matched(
        buffer.data() + startOffset,
        static_cast<size_t>(bestOffset - startOffset));

    switch (kind) {
      case TokenKind::COMMENT:
      case TokenKind::BLOCK_COMMENT:
        if (emitComments_) {
          return Token::comment(kind, std::string(matched), startPos, endPos);
        }
        // Skip comments by recursively getting the next token
        return getNextToken();
      case TokenKind::INTRINSIC_IDENTIFIER:
        return Token::intrinsicIdentifier(std::string(matched), startPos,
                                          endPos);
      case TokenKind::IDENTIFIER:
        return Token::identifier(std::string(matched), startPos, endPos);
      case TokenKind::FLOAT: {
        std::string text(matched);
        double val = std::strtod(text.c_str(), nullptr);
        return Token::floatNum(val, startPos, endPos, std::move(text));
      }
      case TokenKind::INTEGER:
      case TokenKind::TYPED_INTEGER: {
        // Consume base digits before looking for a suffix: f32 is itself hex.
        std::string text(matched);
        int base = 10;
        size_t start = 0;
        if (text.size() >= 2 && text[0] == '0' &&
            (text[1] == 'x' || text[1] == 'b')) {
          base = text[1] == 'x' ? 16 : 2;
          start = 2;
        }
        size_t cut = start;
        while (cut < text.size()) {
          int digit = sun::parsing::hexDigit(text[cut]);
          if (text[cut] != '_' && (digit < 0 || digit >= base)) {
            break;
          }
          ++cut;
        }
        std::string digits = text.substr(0, cut);
        uint64_t val = decodeIntegerDigits(digits, startPos, base, start);
        std::string suffix = text.substr(cut);
        if (suffix.empty()) {
          return Token::integer(val, startPos, endPos, std::move(text));
        }
        if (base != 10 && suffix[0] >= '0' && suffix[0] <= '9') {
          literalError(startPos, "Invalid digit in base-" +
                                     std::to_string(base) + " integer literal");
        }
        if (isFloatSuffix(suffix)) {
          literalError(startPos,
                       "A float suffix needs a float literal; write " +
                           std::to_string(val) + ".0" + suffix);
        }
        if (!isIntegerSuffix(suffix)) {
          literalError(startPos,
                       "Invalid numeric literal suffix '" + suffix +
                           "' (valid suffixes: i8, i16, i32, i64, u8, u16, "
                           "u32, u64, f32, f64)");
        }
        return Token::typedInteger(val, std::move(suffix), startPos, endPos,
                                   std::move(text));
      }
      case TokenKind::TYPED_FLOAT: {
        // Walk the float grammar (digits, optional fraction, optional
        // exponent) to find where the suffix starts: in 1e5f32 the body is
        // 1e5, not 1e5f3.
        std::string text(matched);
        auto isDig = [](char c) { return c >= '0' && c <= '9'; };
        size_t i = 0;
        while (i < text.size() && isDig(text[i])) {
          ++i;
        }
        if (i < text.size() && text[i] == '.') {
          ++i;
          while (i < text.size() && isDig(text[i])) {
            ++i;
          }
        }
        if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
          size_t j = i + 1;
          if (j < text.size() && (text[j] == '+' || text[j] == '-')) {
            ++j;
          }
          if (j < text.size() && isDig(text[j])) {
            i = j;
            while (i < text.size() && isDig(text[i])) {
              ++i;
            }
          }
        }
        std::string body = text.substr(0, i);
        std::string suffix = text.substr(i);
        if (!isFloatSuffix(suffix)) {
          literalError(startPos,
                       "Invalid suffix '" + suffix +
                           "' on a float literal; a float takes f32 or f64");
        }
        double val = std::strtod(body.c_str(), nullptr);
        return Token::typedFloat(val, std::move(suffix), startPos, endPos,
                                 std::move(text));
      }
      case TokenKind::STRING: {
        // Drop the surrounding quotes and process escape sequences
        return Token::stringLiteral(
            processStringEscapes(matched.substr(1, matched.size() - 2),
                                 startPos),
            startPos, endPos);
      }
      case TokenKind::CHAR_LITERAL:
      case TokenKind::BYTE_LITERAL: {
        // 'a' keeps one quote either side; b'a' has the leading b as well.
        const bool isByte = kind == TokenKind::BYTE_LITERAL;
        const size_t open = isByte ? 2 : 1;
        std::string_view body = matched.substr(open, matched.size() - open - 1);
        return Token::charLiteral(kind,
                                  decodeLiteralBody(body, isByte, startPos),
                                  startPos, endPos, std::string(matched));
      }
      case TokenKind::TEMPLATE_STRING: {
        // Remove the surrounding backticks from the matched string
        return Token::templateString(
            std::string(matched.substr(1, matched.size() - 2)), startPos,
            endPos);
      }
      default:
        // All other tokens use the lookup table
        return Token::make(kind, startPos, endPos);
    }
  }
};
}  // namespace sun::parsing
