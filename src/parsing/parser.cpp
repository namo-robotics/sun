// src/parsing/parser.cpp
#include "parsing/parser.h"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "abi/abi_compatibility_checker.h"
#include "ast.pb.h"
#include "ast/array_literal_ast.h"
#include "ast/ast_common.h"
#include "ast/binary_expr_ast.h"
#include "ast/block_expr_ast.h"
#include "ast/source_file_ast.h"
#include "ast/bool_literal_ast.h"
#include "ast/break_ast.h"
#include "ast/call_expr_ast.h"
#include "ast/char_literal_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/compound_assignment_ast.h"
#include "ast/continue_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/exception_ast.h"
#include "ast/for_expr_ast.h"
#include "ast/for_in_expr_ast.h"
#include "ast/function_ast.h"
#include "ast/generic_call_ast.h"
#include "ast/if_expr_ast.h"
#include "ast/index_ast.h"
#include "ast/indexed_assignment_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/lambda_ast.h"
#include "ast/manifest_ast.h"
#include "ast/match_expr_ast.h"
#include "ast/member_access_ast.h"
#include "ast/member_assignment_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/null_literal_ast.h"
#include "ast/number_expr_ast.h"
#include "ast/pack_expansion_ast.h"
#include "ast/paren_expr_ast.h"
#include "ast/prototype_ast.h"
#include "ast/qualified_name_ast.h"
#include "ast/reference_creation_ast.h"
#include "ast/return_expr_ast.h"
#include "ast/slice_expr_ast.h"
#include "ast/string_literal_ast.h"
#include "ast/struct_literal_ast.h"
#include "ast/ternary_expr_ast.h"
#include "ast/this_expr_ast.h"
#include "ast/type_annotation.h"
#include "ast/type_constraint.h"
#include "ast/unary_expr_ast.h"
#include "ast/unsafe_block_ast.h"
#include "ast/using_ast.h"
#include "ast/variable_assignment_ast.h"
#include "ast/variable_creation_ast.h"
#include "ast/variable_reference_ast.h"
#include "ast/while_expr_ast.h"
#include "moon.pb.h"
#include "moon_bundling/library_cache.h"
#include "moon_bundling/metadata_extractor.h"
#include "moon_bundling/moon.h"
#include "moon_bundling/moon_import.h"
#include "parsing/interpolated_string_parser.h"
#include "parsing/lexer.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/visibility.h"
#include "serialization/ast_deserializer.h"
#include "serialization/metadata_references.h"
#include "serialization/source_file_ids.h"
#include "support/error.h"
#include "support/source_file.h"
#include "support/source_location.h"
#include "support/sun_path.h"
#include "support/target_os.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_stage.h"
#include "types/type_factory.h"

using sun::support::TimingStage;
/** Short name for the centrally defined timing stages. */
namespace TimingStages = sun::support::timing_stages;

using sun::semantic_analysis::QualifiedName;
using sun::semantic_analysis::Visibility;

using sun::ast::ASTNodeType;
using sun::ast::BlockExprAST;
using sun::ast::BlockKind;
using sun::ast::ClassDefinitionAST;
using sun::ast::ClassMethodDecl;
using sun::ast::CompoundAssignmentAST;
using sun::ast::EnumDefinitionAST;
using sun::ast::ExprAST;
using sun::ast::FunctionAST;
using sun::ast::InterfaceDefinitionAST;
using sun::ast::LambdaAST;
using sun::ast::ManifestArchiveDependency;
using sun::ast::ManifestMoonDependency;
using sun::ast::ManifestProtoDependency;
using sun::ast::ManifestSunDependency;
using sun::ast::ManifestTargetBlock;
using sun::ast::MemberAccessAST;
using sun::ast::ModuleAST;
using sun::ast::MoonScopeAST;
using sun::ast::NumberExprAST;
using sun::ast::PrototypeAST;
using sun::ast::SliceExprAST;
using sun::ast::StructLiteralAST;
using sun::ast::UsingAST;
using sun::ast::VariableCreationAST;
using sun::ast::VariableReferenceAST;
using sun::ast::VariadicParam;
using sun::support::logAndThrowError;
using sun::support::SourceLocation;

/** Turns source text into syntax trees and provides source formatting. */
namespace sun::parsing {

#define PARSER_TIMER_START(name) \
  auto parser_timer_##name = std::chrono::high_resolution_clock::now()
#define PARSER_TIMER_END(name)                            \
  do {                                                    \
    auto end = std::chrono::high_resolution_clock::now(); \
    (void)end;                                            \
    (void)parser_timer_##name;                            \
  } while (0)

// === Implement all parsing functions ===

std::unique_ptr<ExprAST> Parser::parseNumberExpr() {
  SourceLocation start = captureStart();
  std::unique_ptr<ExprAST> result;
  if (curTok.kind == TokenKind::INTEGER ||
      curTok.kind == TokenKind::TYPED_INTEGER) {
    result = std::make_unique<NumberExprAST>(curTok.getInteger().value(),
                                             NumberExprAST::Sign::Positive,
                                             curTok.suffix);
  } else {
    result = std::make_unique<NumberExprAST>(curTok.getFloat().value(),
                                             curTok.suffix);
  }
  getNextToken();  // consume the number
  return finishNode(std::move(result), start);
}

// 'a' (a char) and b'a' (a u8); the lexer has already decoded the escape.
std::unique_ptr<ExprAST> Parser::parseCharLiteral() {
  SourceLocation start = captureStart();
  bool isByte = curTok.kind == TokenKind::BYTE_LITERAL;
  auto result = std::make_unique<sun::ast::CharLiteralAST>(
      static_cast<uint32_t>(curTok.getCharValue().value()), isByte);
  getNextToken();  // consume the literal
  return finishNode(std::move(result), start);
}

std::unique_ptr<ExprAST> Parser::parseStringLiteral() {
  SourceLocation start = captureStart();
  auto result =
      std::make_unique<sun::ast::StringLiteralAST>(curTok.getString().value());
  getNextToken();  // consume the string
  return finishNode(std::move(result), start);
}

std::unique_ptr<ExprAST> Parser::parseArrayLiteral() {
  assert(curTok.kind == TokenKind::BRACKET_OPEN);
  SourceLocation start = captureStart();
  getNextToken();  // eat '['

  std::vector<std::unique_ptr<ExprAST>> elements;

  // Handle empty array
  if (curTok.kind == TokenKind::BRACKET_CLOSE) {
    getNextToken();  // eat ']'
    return finishNode(
        std::make_unique<sun::ast::ArrayLiteralAST>(std::move(elements)),
        start);
  }

  // Parse comma-separated elements
  while (true) {
    auto elem = parseExpression();
    if (!elem) {
      return nullptr;
    }
    elements.push_back(std::move(elem));

    if (curTok.kind == TokenKind::BRACKET_CLOSE) {
      break;
    }

    if (curTok.kind != TokenKind::COMMA) {
      parsingError("expected ',' or ']' in array literal");
      return nullptr;
    }
    getNextToken();  // eat ','
  }

  getNextToken();  // eat ']'
  return finishNode(
      std::make_unique<sun::ast::ArrayLiteralAST>(std::move(elements)), start);
}

std::unique_ptr<ExprAST> Parser::parseParenExpr() {
  assert(curTok.kind == TokenKind::PAREN_OPEN);
  SourceLocation start = captureStart();
  getNextToken();  // eat (
  auto v = parseExpression();
  if (!v) {
    return nullptr;
  }

  expectCurrentTokenKind(TokenKind::PAREN_CLOSE, "expected ')'");
  getNextToken();  // eat )
  return finishNode(std::make_unique<sun::ast::ParenExprAST>(std::move(v)),
                    start);
}

unique_ptr<sun::ast::IfExprAST> Parser::parseIfStatement() {
  SourceLocation start = captureStart();
  getNextToken();  // eat the 'if'

  auto Cond = parseExpression();
  if (!Cond) {
    return nullptr;
  }

  // Require curly braces for then block
  expectCurrentTokenKind(TokenKind::BRACE_OPEN,
                         "expected '{' after if condition");

  auto ThenBlock = parseBlock(BlockKind::If);
  if (!ThenBlock) {
    return nullptr;
  }

  // Body kept as a block for losslessness; LoweringPass normalizes it
  unique_ptr<ExprAST> Then = std::move(ThenBlock);

  // Optional else
  unique_ptr<ExprAST> Else;
  if (curTok.kind == TokenKind::ELSE) {
    getNextToken();  // eat 'else'

    // Check for else-if
    if (curTok.kind == TokenKind::IF) {
      Else = parseIfStatement();
      if (!Else) {
        return nullptr;
      }
    } else {
      // Require curly braces for else block
      expectCurrentTokenKind(TokenKind::BRACE_OPEN, "expected '{' after else");

      auto ElseBlock = parseBlock(BlockKind::If);
      if (!ElseBlock) {
        return nullptr;
      }
      Else = std::move(ElseBlock);
    }
  }
  // No else - Else remains nullptr

  return finishNode(std::make_unique<sun::ast::IfExprAST>(
                        std::move(Cond), std::move(Then), std::move(Else)),
                    start);
}

// Parse a match arm pattern: '_', an enum-variant path with an optional
// binding list (Shape.Circle(r, _)), or a plain unary expression compared by
// equality. A dotted path is parsed manually so a trailing '(' means
// destructuring bindings rather than a call expression.
Parser::ParsedPattern Parser::parsePattern() {
  ParsedPattern result;

  if (curTok.kind == TokenKind::PAREN_OPEN) {
    Token savedCurTok = curTok;
    Token savedPrevTok = prevTok_;
    auto savedLexerPos = lexer.getPosition();
    auto savedTokenStack = tokenStack;
    SourceLocation start = captureStart();
    getNextToken();
    if (curTok.kind == TokenKind::IDENTIFIER ||
        curTok.kind == TokenKind::UNDERSCORE) {
      sun::ast::PatternBinding binding;
      binding.location = captureStart();
      binding.location.setEnd(curTok.end.line, curTok.end.column,
                              curTok.end.offset);
      binding.isWildcard = curTok.kind == TokenKind::UNDERSCORE;
      if (!binding.isWildcard) {
        binding.name = curTok.getIdentifier().value();
      }
      getNextToken();
      if (curTok.kind == TokenKind::COLON) {
        getNextToken();
        result.bindingType = parseTypeAnnotation();
        expectCurrentTokenKind(TokenKind::PAREN_CLOSE,
                               "expected ')' after typed match binding");
        getNextToken();
        result.pattern =
            finishNode(std::make_unique<VariableReferenceAST>(
                           binding.isWildcard ? "_" : binding.name),
                       start);
        result.bindings.push_back(std::move(binding));
        result.hasPayloadParens = true;
        result.ok = true;
        return result;
      }
    }
    curTok = savedCurTok;
    prevTok_ = savedPrevTok;
    lexer.setPosition(savedLexerPos);
    tokenStack = savedTokenStack;
  }

  if (curTok.kind == TokenKind::UNDERSCORE) {
    getNextToken();  // eat '_'
    result.isWildcard = true;
    result.ok = true;
    return result;
  }

  if (curTok.kind == TokenKind::IDENTIFIER ||
      curTok.kind == TokenKind::INTRINSIC_IDENTIFIER) {
    // Save state: if this is not a dotted path, backtrack to parseUnary
    Token savedCurTok = curTok;
    Token savedPrevTok = prevTok_;
    auto savedLexerPos = lexer.getPosition();
    auto savedTokenStack = tokenStack;

    SourceLocation start = captureStart();
    SourceLocation idLoc = start;
    idLoc.setEnd(curTok.end.line, curTok.end.column, curTok.end.offset);
    std::string firstName = curTok.getIdentifier().value();
    getNextToken();  // eat identifier

    if (curTok.kind == TokenKind::DOT) {
      auto base = std::make_unique<VariableReferenceAST>(firstName);
      base->setLocation(idLoc);
      std::unique_ptr<ExprAST> path = std::move(base);

      while (curTok.kind == TokenKind::DOT) {
        getNextToken();  // eat '.'
        if (curTok.kind != TokenKind::IDENTIFIER) {
          throwIdentifierError(
              "expected identifier after '.' in match pattern");
          return result;
        }
        std::string member = curTok.getIdentifier().value();
        getNextToken();  // eat member name
        path = finishNode(
            std::make_unique<MemberAccessAST>(std::move(path), member), start);
      }

      // Optional payload binding list: (a, _, b)
      if (curTok.kind == TokenKind::PAREN_OPEN) {
        getNextToken();  // eat '('
        result.hasPayloadParens = true;
        if (curTok.kind == TokenKind::PAREN_CLOSE) {
          parsingError("payload pattern requires at least one binding");
          return result;
        }
        while (true) {
          sun::ast::PatternBinding binding;
          binding.location = captureStart();
          binding.location.setEnd(curTok.end.line, curTok.end.column,
                                  curTok.end.offset);
          if (curTok.kind == TokenKind::UNDERSCORE) {
            binding.isWildcard = true;
            getNextToken();  // eat '_'
          } else if (curTok.kind == TokenKind::IDENTIFIER) {
            binding.name = curTok.getIdentifier().value();
            getNextToken();  // eat binding name
          } else {
            throwIdentifierError(
                "match patterns bind payloads to fresh names; nested "
                "patterns and expressions are not supported here");
            return result;
          }
          result.bindings.push_back(std::move(binding));
          if (curTok.kind != TokenKind::COMMA) {
            break;
          }
          getNextToken();  // eat ','
        }
        expectCurrentTokenKind(TokenKind::PAREN_CLOSE,
                               "expected ')' after pattern bindings");
        getNextToken();  // eat ')'
      }

      result.pattern = std::move(path);
      result.ok = true;
      return result;
    }

    // Not a dotted path — backtrack and parse as a plain expression
    curTok = savedCurTok;
    prevTok_ = savedPrevTok;
    lexer.setPosition(savedLexerPos);
    tokenStack = savedTokenStack;
  }

  result.pattern = parseUnary();
  result.ok = result.pattern != nullptr;
  return result;
}

// Parse match expression: match value { pattern => expr, ... }
unique_ptr<sun::ast::MatchExprAST> Parser::parseMatchExpression() {
  SourceLocation start = captureStart();
  getNextToken();  // eat 'match'

  // Parse the discriminant expression
  auto discriminant = parseExpression();
  if (!discriminant) {
    parsingError("expected expression after 'match'");
    return nullptr;
  }

  // Expect opening brace
  expectCurrentTokenKind(TokenKind::BRACE_OPEN,
                         "expected '{' after match expression");
  getNextToken();  // eat '{'

  // Parse match arms
  std::vector<sun::ast::MatchArm> arms;
  while (curTok.kind != TokenKind::BRACE_CLOSE) {
    ParsedPattern parsed = parsePattern();
    if (!parsed.ok) {
      parsingError("expected pattern in match arm");
      return nullptr;
    }

    // Expect =>
    expectCurrentTokenKind(TokenKind::FAT_ARROW,
                           "expected '=>' after pattern in match arm");
    getNextToken();  // eat '=>'

    // Parse body expression
    // Check if body is a block
    std::unique_ptr<ExprAST> body;
    if (curTok.kind == TokenKind::BRACE_OPEN) {
      body = parseBlock(BlockKind::MatchArm);
    } else {
      body = parseExpression();
    }
    if (!body) {
      parsingError("expected expression after '=>' in match arm");
      return nullptr;
    }

    arms.emplace_back(std::move(parsed.pattern), parsed.isWildcard,
                      std::move(body));
    arms.back().hasPayloadParens = parsed.hasPayloadParens;
    arms.back().bindings = std::move(parsed.bindings);
    arms.back().bindingType = std::move(parsed.bindingType);

    // Check for comma (optional before closing brace)
    if (curTok.kind == TokenKind::COMMA) {
      getNextToken();  // eat ','
    } else if (curTok.kind != TokenKind::BRACE_CLOSE) {
      parsingError("expected ',' or '}' in match expression");
      return nullptr;
    }
  }

  getNextToken();  // eat '}'

  if (arms.empty()) {
    parsingError("match expression must have at least one arm");
    return nullptr;
  }

  return finishNode(std::make_unique<sun::ast::MatchExprAST>(
                        std::move(discriminant), std::move(arms)),
                    start);
}

// Parse function: function name(args) returnType { body }
// or: function name<T, U>(args) returnType { body }
// A class method is spelled the same way but opens with 'method'; a test is
// spelled the same way but opens with 'test_function' and takes no
// parameters, no return type and no type parameters.
unique_ptr<FunctionAST> Parser::parseFunction(bool isClassMethod, bool isTest) {
  SourceLocation start = captureStart();
  getNextToken();  // eat 'function' / 'method' / 'test_function'

  // Allow both regular identifiers and intrinsic identifiers (e.g., __index__)
  if (curTok.kind != TokenKind::IDENTIFIER &&
      curTok.kind != TokenKind::INTRINSIC_IDENTIFIER) {
    throwIdentifierError(isClassMethod ? "Expected method name after 'method'"
                         : isTest ? "Expected test name after 'test_function'"
                                  : "Expected function name after 'function'");
  }

  std::string funcName = curTok.getIdentifier().value();

  // The test binary's entry point is synthesized by the compiler, so a test
  // may not claim the entry point's name.
  if (isTest && funcName == "main") {
    parsingError("a test function cannot be named 'main'");
  }

  // Constructors and destructors are not methods; they have their own
  // member syntax without 'public' or 'method', and no other member may
  // take their names.
  if (isClassMethod && (funcName == "init" || funcName == "deinit")) {
    parsingError("'" + funcName + "' is the " +
                 (funcName == "init" ? std::string("constructor")
                                     : std::string("destructor")) +
                 " and is always public; declare it as '" + funcName +
                 "(...) { ... }' without 'public' or 'method'");
  }
  getNextToken();  // eat function name

  // A generic test has no call site to pick its type arguments, so it could
  // never be instantiated or run.
  if (isTest && curTok.kind == TokenKind::LESS) {
    parsingError("a test function cannot take type parameters");
  }

  // Parse optional type parameters: function name<'a, T>(...)
  std::vector<sun::ast::LifetimeParameter> lifetimeParameters;
  std::vector<sun::ast::TypeParameter> typeParameters =
      parseTypeParameterList(&lifetimeParameters);

  auto result =
      parseFunctionLiteral(funcName, std::move(typeParameters), false, false,
                           std::move(lifetimeParameters), isTest);
  auto func = finishNode(
      unique_ptr<FunctionAST>(static_cast<FunctionAST*>(result.release())),
      start);
  if (isTest) {
    func->setIsTest(true);
  }
  return func;
}

// Parse a constructor or destructor member: init(args) { } / deinit() { }.
// Neither takes 'public' or 'method', declares a return type, or has type
// parameters; both are always public. deinit takes no parameters.
unique_ptr<FunctionAST> Parser::parseLifecycleMethod() {
  SourceLocation start = captureStart();
  std::string name = curTok.getIdentifier().value();
  getNextToken();  // eat 'init' / 'deinit'

  auto result = parseFunctionLiteral(name, {}, /*isLambda=*/false,
                                     /*isLifecycleMethod=*/true);
  auto func = finishNode(
      unique_ptr<FunctionAST>(static_cast<FunctionAST*>(result.release())),
      start);
  if (name == "deinit" && (!func->getProto().getArgs().empty() ||
                           func->getProto().hasVariadicParam())) {
    parsingError("'deinit' takes no parameters");
  }
  func->setVisibility(Visibility::Public);
  return func;
}

// Return whether the current token begins a lambda literal. Parenthesized
// expressions and array literals share the same opening tokens, so this uses
// structural lookahead and restores the lexer and parser state before
// returning.
bool Parser::isLambdaLiteralStart() {
  if (curTok.kind != TokenKind::PAREN_OPEN &&
      curTok.kind != TokenKind::BRACKET_OPEN &&
      curTok.kind != TokenKind::LESS) {
    return false;
  }

  Token savedCurTok = curTok;
  Token savedPrevTok = prevTok_;
  auto savedLexerPos = lexer.getPosition();
  auto savedTokenStack = tokenStack;

  auto restore = [&]() {
    curTok = savedCurTok;
    prevTok_ = savedPrevTok;
    lexer.setPosition(savedLexerPos);
    tokenStack = savedTokenStack;
  };

  bool startsDirectlyWithParameters = savedCurTok.kind == TokenKind::PAREN_OPEN;
  bool hasExplicitPrefix = false;

  // Optional lifetime binder: <'a, 'b>
  if (curTok.kind == TokenKind::LESS) {
    hasExplicitPrefix = true;
    getNextToken();  // eat '<'
    while (curTok.kind != TokenKind::GREATER &&
           curTok.kind != TokenKind::TOK_EOF) {
      getNextToken();
    }
    if (curTok.kind != TokenKind::GREATER) {
      restore();
      return true;
    }
    getNextToken();  // eat '>'
  }

  // Optional capture list. Validate its small grammar so a numeric array
  // followed by a call, such as [1](), remains an array expression.
  if (curTok.kind == TokenKind::BRACKET_OPEN) {
    bool validCaptureList = true;
    bool hasCapture = false;
    getNextToken();  // eat '['
    while (curTok.kind != TokenKind::BRACKET_CLOSE &&
           curTok.kind != TokenKind::TOK_EOF) {
      bool isConst = curTok.kind == TokenKind::CONST;
      if (isConst) {
        getNextToken();
        if (curTok.kind != TokenKind::REF) {
          validCaptureList = false;
          break;
        }
      }
      if (curTok.kind == TokenKind::REF) {
        getNextToken();
      }
      if (curTok.kind != TokenKind::IDENTIFIER) {
        validCaptureList = false;
        break;
      }
      hasCapture = true;
      getNextToken();
      if (curTok.kind == TokenKind::COMMA) {
        getNextToken();
      } else if (curTok.kind != TokenKind::BRACKET_CLOSE) {
        validCaptureList = false;
        break;
      }
    }

    if (!validCaptureList) {
      int depth = 1;
      while (depth > 0 && curTok.kind != TokenKind::TOK_EOF) {
        if (curTok.kind == TokenKind::BRACKET_OPEN) {
          ++depth;
        }
        if (curTok.kind == TokenKind::BRACKET_CLOSE) {
          --depth;
        }
        getNextToken();
      }
    } else if (curTok.kind == TokenKind::BRACKET_CLOSE) {
      getNextToken();
    }

    if (curTok.kind != TokenKind::PAREN_OPEN) {
      restore();
      return hasExplicitPrefix;
    }
    hasExplicitPrefix = hasExplicitPrefix || (validCaptureList && hasCapture);
  }

  if (curTok.kind != TokenKind::PAREN_OPEN) {
    restore();
    return hasExplicitPrefix;
  }

  getNextToken();  // eat '('
  bool emptyParameters =
      startsDirectlyWithParameters && curTok.kind == TokenKind::PAREN_CLOSE;
  bool typedParameters = false;
  if ((startsDirectlyWithParameters || hasExplicitPrefix) &&
      curTok.kind == TokenKind::IDENTIFIER) {
    getNextToken();
    typedParameters =
        curTok.kind == TokenKind::COLON || curTok.kind == TokenKind::ELLIPSIS;
  }

  // Find the closing parenthesis while allowing callable types in parameter
  // annotations, such as cb: (i32) -> i32.
  int depth = 1;
  while (depth > 0 && curTok.kind != TokenKind::TOK_EOF) {
    if (curTok.kind == TokenKind::PAREN_OPEN) {
      ++depth;
    }
    if (curTok.kind == TokenKind::PAREN_CLOSE) {
      --depth;
    }
    getNextToken();
  }
  bool hasFatArrow = depth == 0 && curTok.kind == TokenKind::FAT_ARROW;

  restore();
  return hasExplicitPrefix || emptyParameters || typedParameters || hasFatArrow;
}

// Parse lambda: <'a> [ref x, const ref y, z](args) => returnType { body }
// An entry that says `ref` borrows: `[ref x]` mutably, `[const ref x]`
// read-only. An entry that says neither is owned by the closure — a compound
// value moves in, a scalar copies. Names left out of the list entirely are
// captured by value, and compound types may not be.
unique_ptr<LambdaAST> Parser::parseLambda() {
  SourceLocation lambdaLoc = captureStart();

  std::vector<sun::ast::LifetimeParameter> lifetimeParameters;
  auto typeParameters = parseTypeParameterList(&lifetimeParameters);
  if (!typeParameters.empty()) {
    parsingError(
        "lambda literals may declare lifetime parameters, but not type "
        "parameters");
  }

  // Optional capture list: [ ([const] ref)? IDENT (, ...)* ]
  std::vector<std::string> refCaptureNames;
  std::vector<std::string> constRefCaptureNames;
  std::vector<std::string> ownedCaptureNames;
  if (curTok.kind == TokenKind::BRACKET_OPEN) {
    getNextToken();  // eat '['
    while (curTok.kind != TokenKind::BRACKET_CLOSE) {
      bool isConst = curTok.kind == TokenKind::CONST;
      if (isConst) {
        getNextToken();  // eat 'const'
        if (curTok.kind != TokenKind::REF) {
          parsingError(
              "expected 'ref' after 'const' in lambda capture list (e.g. "
              "[const ref x])");
        }
      }
      bool byRef = curTok.kind == TokenKind::REF;
      if (byRef) {
        getNextToken();  // eat 'ref'
      }

      if (curTok.kind != TokenKind::IDENTIFIER) {
        throwIdentifierError(
            byRef ? "expected variable name after 'ref' in capture list"
                  : "expected a variable name in the lambda capture list");
      }
      const std::string name = curTok.getIdentifier().value();
      if (byRef) {
        refCaptureNames.push_back(name);
        if (isConst) {
          constRefCaptureNames.push_back(name);
        }
      } else {
        ownedCaptureNames.push_back(name);
      }
      getNextToken();  // eat identifier

      if (curTok.kind == TokenKind::COMMA) {
        getNextToken();  // eat ','
      } else if (curTok.kind != TokenKind::BRACKET_CLOSE) {
        parsingError("expected ',' or ']' in lambda capture list");
      }
    }
    getNextToken();  // eat ']'
  }

  auto result =
      parseFunctionLiteral("", {}, true, false, std::move(lifetimeParameters));
  auto lambda =
      unique_ptr<LambdaAST>(static_cast<LambdaAST*>(result.release()));
  lambda = finishNode(std::move(lambda), std::move(lambdaLoc));
  if (lambda) {
    auto& proto = const_cast<PrototypeAST&>(lambda->getProto());
    if (!refCaptureNames.empty()) {
      proto.setRefCaptureNames(std::move(refCaptureNames));
      proto.setConstRefCaptureNames(std::move(constRefCaptureNames));
    }
    if (!ownedCaptureNames.empty()) {
      proto.setOwnedCaptureNames(std::move(ownedCaptureNames));
    }
  }
  return lambda;
}

// Parse a function literal: (args) returnType { body }
unique_ptr<ExprAST> Parser::parseFunctionLiteral(
    const std::string& name,
    std::vector<sun::ast::TypeParameter> typeParameters, bool isLambda,
    bool isLifecycleMethod,
    std::vector<sun::ast::LifetimeParameter> lifetimeParameters,
    bool isTestFunction) {
  SourceLocation start = captureStart();
  expectCurrentTokenKind(TokenKind::PAREN_OPEN,
                         "Expected '(' in function literal");

  std::vector<std::pair<std::string, sun::ast::TypeAnnotation>> args;
  std::optional<VariadicParam> variadicParam;

  getNextToken();  // eat '('
  if (curTok.kind != TokenKind::PAREN_CLOSE) {
    while (curTok.kind == TokenKind::IDENTIFIER) {
      std::string argName = curTok.getIdentifier().value();
      getNextToken();  // eat identifier

      // A value pack ends the parameter list: args... or args...: _params_of<T>
      if (curTok.kind == TokenKind::ELLIPSIS) {
        variadicParam = parseVariadicParam(std::move(argName));
        break;
      }

      // Type annotation is required: arg: type
      expectCurrentTokenKind(
          TokenKind::COLON,
          "Expected ':' and type annotation for argument '" + argName + "'");
      getNextToken();  // eat ':'
      auto argType = parseTypeAnnotation();

      args.emplace_back(std::move(argName), std::move(argType));

      if (curTok.kind == TokenKind::COMMA) {
        getNextToken();
      } else {
        break;
      }
    }
  }

  // A bare `...` in a definition's parameter list is C varargs. Sun has no
  // va_arg, so only extern declarations (parsed via parsePrototype) can use it.
  if (curTok.kind == TokenKind::ELLIPSIS) {
    parsingError(
        "C varargs ('...') are only allowed on 'extern function' declarations");
  }

  if (curTok.kind != TokenKind::PAREN_CLOSE) {
    throwIdentifierError("Expected ')' in function literal");
  }

  getNextToken();  // eat ')'

  // The runner calls every test the same way, so a test cannot ask for
  // arguments; state is built inside the test body (fixtures are classes).
  if (isTestFunction && (!args.empty() || variadicParam)) {
    parsingError("a test function takes no parameters; write 'test_function " +
                 name + "() { ... }' and build state inside the body");
  }

  if (isLambda) {
    expectCurrentTokenKind(TokenKind::FAT_ARROW,
                           "expected '=>' after lambda parameters");
    getNextToken();  // eat '=>'
  }

  // Check for return type. Named functions place it directly after their
  // parameters; lambda literals put it after the fat arrow.
  // Syntax: function foo(args) ReturnType { ... }
  //         (args) => ReturnType { ... }
  // Lifecycle methods omit the return type. Fallible constructors declare
  // throws.
  std::optional<sun::ast::TypeAnnotation> retType;
  if (isTestFunction) {
    retType = sun::ast::TypeAnnotation("void");
    retType->canError = true;
    if (curTok.kind != TokenKind::BRACE_OPEN &&
        curTok.kind != TokenKind::THROWS) {
      retType = parseTypeAnnotation();
      if (!retType || retType->baseName != "void") {
        parsingError(
            "test functions return void and report failures by throwing");
      }
      retType->canError = true;
    }
    if (curTok.kind == TokenKind::THROWS) {
      getNextToken();
      if (curTok.kind == TokenKind::IDENTIFIER) {
        parsingError("'throws' does not take an error type; use bare throws");
      }
    }
  } else if (isLifecycleMethod) {
    retType = sun::ast::TypeAnnotation("void");
    if (curTok.kind == TokenKind::THROWS) {
      if (name == "deinit") {
        parsingError("deinit cannot declare throws; catch failures inside it");
      }
      getNextToken();
      if (curTok.kind == TokenKind::IDENTIFIER) {
        parsingError("'throws' does not take an error type; use bare throws");
      }
      retType->canError = true;
    }
    if (curTok.kind != TokenKind::BRACE_OPEN) {
      if (name == "deinit") {
        parsingError("'deinit' cannot declare a return type");
      }
      parsingError(
          "Constructors do not return status values; use init(...) throws");
    }
  } else if (curTok.kind != TokenKind::BRACE_OPEN) {
    retType = parseTypeAnnotation();

    if (curTok.kind == TokenKind::THROWS) {
      getNextToken();
      if (curTok.kind == TokenKind::IDENTIFIER) {
        parsingError("'throws' does not take an error type; use bare throws");
      }
      retType->canError = true;
    }
  } else {
    // No return type specified
    if (isLambda) {
      parsingError("Return type is required for lambda expression");
    } else {
      parsingError("Return type is required for function '" + name + "'");
    }
  }

  // Signature span ends at the last token before the body
  SourceLocation protoLoc = start;
  protoLoc.setEnd(prevTok_.end.line, prevTok_.end.column, prevTok_.end.offset);

  // Parse function body
  expectCurrentTokenKind(TokenKind::BRACE_OPEN,
                         "Expected '{' to start function body");

  auto body = parseBlock(BlockKind::Function);
  if (!body) {
    return nullptr;
  }

  auto proto = std::make_unique<PrototypeAST>(
      name, std::move(args), std::move(retType), std::move(typeParameters),
      std::move(variadicParam));
  proto->setLifetimeParameters(std::move(lifetimeParameters));
  proto->setLocation(std::move(protoLoc));
  if (isLambda) {
    return finishNode(
        std::make_unique<LambdaAST>(std::move(proto), std::move(body)), start);
  } else {
    return finishNode(
        std::make_unique<FunctionAST>(std::move(proto), std::move(body)),
        start);
  }
}

// Parse a struct literal: { color: "red", speed: 120 }
//
// Only reachable where an initializer is expected, so there is no ambiguity
// with a block: a bare block is not a value.
unique_ptr<StructLiteralAST> Parser::parseStructLiteral() {
  SourceLocation start = captureStart();
  getNextToken();  // eat '{'

  std::vector<sun::ast::StructLiteralAST::FieldInit> fields;

  while (curTok.kind != TokenKind::BRACE_CLOSE &&
         curTok.kind != TokenKind::TOK_EOF) {
    if (curTok.kind != TokenKind::IDENTIFIER) {
      throwIdentifierError("expected a field name in struct literal");
      return nullptr;
    }
    SourceLocation fieldLoc = captureStart();
    std::string fieldName = curTok.getIdentifier().value();
    getNextToken();  // eat field name

    expectCurrentTokenKind(TokenKind::COLON,
                           "expected ':' after field name '" + fieldName + "'");
    getNextToken();  // eat ':'

    // A nested literal initializes a class-typed field:
    // { inner: { a: 1, b: 2 }, tag: 3 }
    unique_ptr<ExprAST> value;
    if (curTok.kind == TokenKind::BRACE_OPEN) {
      value = parseStructLiteral();
    } else {
      value = parseExpression();
    }
    if (!value) {
      parsingError("expected a value for field '" + fieldName + "'");
      return nullptr;
    }
    fieldLoc.setEnd(prevTok_.end.line, prevTok_.end.column,
                    prevTok_.end.offset);
    fields.push_back(
        {std::move(fieldName), std::move(value), std::move(fieldLoc)});

    if (curTok.kind == TokenKind::COMMA) {
      getNextToken();  // eat ','
    } else {
      break;
    }
  }

  expectCurrentTokenKind(TokenKind::BRACE_CLOSE,
                         "expected '}' at end of struct literal");
  getNextToken();  // eat '}'

  return finishNode(std::make_unique<StructLiteralAST>(std::move(fields)),
                    start);
}

// Internal helper that parses var declaration without consuming trailing
// semicolon
unique_ptr<VariableCreationAST> Parser::parseVarDeclaration() {
  SourceLocation start = captureStart();
  bool isConst = curTok.kind == TokenKind::CONST;
  getNextToken();  // eat 'var' / 'const'

  // At least one variable name is required
  expectCurrentTokenKind(TokenKind::IDENTIFIER,
                         std::string("expected identifier after '") +
                             (isConst ? "const" : "var") + "'");

  std::string name = std::get<std::string>(curTok.value);
  getNextToken();  // eat identifier

  // Optional type annotation: var x: i32 = ...
  std::optional<sun::ast::TypeAnnotation> typeAnnot;
  if (curTok.kind == TokenKind::COLON) {
    getNextToken();  // eat ':'
    typeAnnot = parseTypeAnnotation();
  }

  expectCurrentTokenKind(TokenKind::EQUAL,
                         "expected '=' after variable declaration");

  getNextToken();  // eat '='

  // A '{' here starts a struct literal; the target type comes from the
  // annotation, which semantic analysis checks is present.
  unique_ptr<ExprAST> value;
  if (curTok.kind == TokenKind::BRACE_OPEN) {
    value = parseStructLiteral();
  } else {
    // parseExpression handles function/lambda keywords automatically
    value = parseExpression();
  }
  if (!value) {
    parsingError("variable initialization expression expected");
  }

  return finishNode(std::make_unique<VariableCreationAST>(
                        name, std::move(value), std::move(typeAnnot), isConst),
                    start);
}

unique_ptr<VariableCreationAST> Parser::parseVarStatement() {
  auto decl = parseVarDeclaration();

  expectCurrentTokenKind(TokenKind::SEMI_COLON,
                         "expected ';' after variable declaration");
  getNextToken();  // eat ';'

  return decl;
}

unique_ptr<sun::ast::ReferenceCreationAST> Parser::parseRefStatement(
    SourceLocation refLoc, bool isMutable) {
  getNextToken();  // eat the 'ref'

  // Require identifier
  expectCurrentTokenKind(TokenKind::IDENTIFIER,
                         "expected identifier after 'ref'");

  std::string name = std::get<std::string>(curTok.value);
  getNextToken();  // eat identifier

  expectCurrentTokenKind(TokenKind::EQUAL, "expected '=' after reference name");

  getNextToken();  // eat '='

  // Parse the target expression (must be an lvalue - variable reference)
  auto target = parseExpression();
  if (!target) {
    parsingError("reference target expression expected");
  }

  expectCurrentTokenKind(TokenKind::SEMI_COLON,
                         "expected ';' after reference declaration");
  getNextToken();  // eat ';'

  return finishNode(std::make_unique<sun::ast::ReferenceCreationAST>(
                        name, std::move(target), isMutable, refLoc),
                    refLoc);
}

unique_ptr<ExprAST> Parser::parseConstStatement() {
  SourceLocation start = captureStart();
  Token constTok = curTok;
  getNextToken();  // eat 'const'

  switch (curTok.kind) {
    case TokenKind::REF:
      return parseRefStatement(start, /*isMutable=*/false);
    case TokenKind::IDENTIFIER:
      // parseVarDeclaration eats the declaring keyword itself
      pushToken(constTok);
      return parseVarStatement();
    case TokenKind::FUNCTION:
      parsingError(
          "'const' before a function is only allowed on class and interface "
          "methods, which are declared with 'method'");
    default:
      throwIdentifierError("expected a variable name or 'ref' after 'const'");
  }
}

unique_ptr<ExprAST> Parser::parseIdentifierExpr() {
  std::string idName = std::get<std::string>(curTok.value);
  // Create position with file path and end position
  SourceLocation idLoc = captureStart();
  idLoc.setEnd(curTok.end.line, curTok.end.column, curTok.end.offset);

  getNextToken();  // eat identifier

  // Check for pack expansion: args...
  if (curTok.kind == TokenKind::ELLIPSIS) {
    getNextToken();  // eat '...'
    return finishNode(
        std::make_unique<sun::ast::PackExpansionAST>(std::move(idName)), idLoc);
  }

  // Note: We don't parse dot-based qualified names (like std.Vec) here.
  // In expression context, dots are member access (handled by postfix parsing).
  // For module-qualified types, use type annotations: var x: std.Vec<T>
  // For module symbols, use: using std; then refer to them unqualified

  // Check for generic function call: create<Type>(args...). A '<<' can be
  // the argument list opening straight onto a '<'a>' lambda type
  // (Box<<'a>() => i32>(f)); the backtrack below restores it as a shift
  // when the type parse fails.
  if (curTok.kind == TokenKind::LESS || curTok.kind == TokenKind::LEFT_SHIFT) {
    // Could be a generic call or a comparison - use backtracking to decide
    // Save parser state for backtracking
    Token savedCurTok = curTok;
    Token savedPrevTok = prevTok_;
    auto savedLexerPos = lexer.getPosition();
    auto savedTokenStack = tokenStack;

    splitLessIfShift();
    getNextToken();  // eat '<'

    // Try to parse type arguments (one or more separated by commas). A
    // lambda type argument starts with '(', '<'_>(' or '<'a>(', which a
    // comparison's right operand can also start with, so a failed type
    // parse falls through to the backtrack below rather than reporting an
    // error here.
    bool typeArgsParsed = false;
    std::vector<std::unique_ptr<sun::ast::TypeAnnotation>> typeArgs;
    if (isTypeToken(curTok.kind) || curTok.kind == TokenKind::IDENTIFIER ||
        curTok.kind == TokenKind::PAREN_OPEN ||
        curTok.kind == TokenKind::BRACKET_OPEN ||
        curTok.kind == TokenKind::LESS) {
      try {
        auto typeArg = parseTypeAnnotation();
        typeArgs.push_back(
            std::make_unique<sun::ast::TypeAnnotation>(std::move(typeArg)));

        // Parse additional type arguments separated by commas
        while (curTok.kind == TokenKind::COMMA) {
          getNextToken();  // eat ','
          if (!isTypeToken(curTok.kind) &&
              curTok.kind != TokenKind::IDENTIFIER &&
              curTok.kind != TokenKind::PAREN_OPEN &&
              curTok.kind != TokenKind::BRACKET_OPEN &&
              curTok.kind != TokenKind::LESS) {
            break;  // Not a type arg after comma, not a generic call
          }
          auto nextTypeArg = parseTypeAnnotation();
          typeArgs.push_back(std::make_unique<sun::ast::TypeAnnotation>(
              std::move(nextTypeArg)));
        }
        typeArgsParsed = true;
      } catch (const sun::support::SunError&) {
        typeArgsParsed = false;  // not types: treat the '<' as a comparison
      }
    }
    if (typeArgsParsed) {
      // Handle '>' or '>>' (for nested generics)
      if (isGreater()) {
        // Consume '>' (splits '>>', '>=', '>>=' if needed)
        consumeGreater("expected '>' after generic type arguments");

        // Must be followed by '(' for a function call
        if (curTok.kind == TokenKind::PAREN_OPEN) {
          getNextToken();  // eat '('

          // Parse arguments
          std::vector<std::unique_ptr<ExprAST>> args;
          if (curTok.kind != TokenKind::PAREN_CLOSE) {
            while (true) {
              auto arg = parseExpression();
              if (!arg) {
                return nullptr;
              }
              args.push_back(std::move(arg));

              if (curTok.kind == TokenKind::PAREN_CLOSE) {
                break;
              }
              if (curTok.kind != TokenKind::COMMA) {
                parsingError(
                    "expected ')' or ',' in generic function call arguments");
                return nullptr;
              }
              getNextToken();  // eat ','
            }
          }
          getNextToken();  // eat ')'

          // Create a GenericCallAST node
          return finishNode(
              std::make_unique<sun::ast::GenericCallAST>(
                  std::move(idName), std::move(typeArgs), std::move(args)),
              idLoc);
        }
      }
    }

    // Not a generic call - backtrack to before '<'
    curTok = savedCurTok;
    prevTok_ = savedPrevTok;
    lexer.setPosition(savedLexerPos);
    tokenStack = savedTokenStack;
  }

  // Just return a variable reference - call handling is done in postfix
  // parsing This allows for first-class function support where variables can
  // hold functions
  auto varRef = std::make_unique<VariableReferenceAST>(idName);
  varRef->setLocation(idLoc);  // end already set from the identifier token
  return varRef;
}

// Prefix operators: - (negation), not (logical), ~ (bitwise). Unary + is a
// no-op. Right-recursive, so `-(-x)` and `not not b` parse naturally; binds
// tighter than any binary operator.
unique_ptr<ExprAST> Parser::parseUnary() {
  if (curTok.kind == TokenKind::PLUS) {
    getNextToken();  // eat '+'
    return parseUnary();
  }

  if (curTok.kind == TokenKind::MINUS || curTok.kind == TokenKind::NOT ||
      curTok.kind == TokenKind::TILDE) {
    SourceLocation start = captureStart();
    Token opTok = curTok;
    getNextToken();  // eat the operator

    // Fold a minus directly on an integer into the literal so contextual
    // typing and range checks use its signed value, including signed minima.
    if (opTok.kind == TokenKind::MINUS &&
        (curTok.kind == TokenKind::INTEGER ||
         curTok.kind == TokenKind::TYPED_INTEGER)) {
      auto folded = std::make_unique<NumberExprAST>(
          curTok.getInteger().value(), NumberExprAST::Sign::Negative,
          curTok.suffix);
      getNextToken();  // consume the number
      return finishNode(std::move(folded), start);
    }

    auto operand = parseUnary();
    if (!operand) {
      return nullptr;
    }

    return finishNode(
        std::make_unique<sun::ast::UnaryExprAST>(opTok, std::move(operand)),
        start);
  }

  return parsePrimary();
}

unique_ptr<ExprAST> Parser::parsePrimary() {
  unique_ptr<ExprAST> base;

  // Regular primaries
  switch (curTok.kind) {
    default:
      parsingError("unknown token when expecting an expression");
    case TokenKind::IDENTIFIER:
    case TokenKind::INTRINSIC_IDENTIFIER:
      base = parseIdentifierExpr();
      break;
    case TokenKind::IF:
      base = parseIfStatement();
      break;
    case TokenKind::MATCH:
      base = parseMatchExpression();
      break;
    case TokenKind::INTEGER:
    case TokenKind::FLOAT:
    case TokenKind::TYPED_INTEGER:
    case TokenKind::TYPED_FLOAT:
      base = parseNumberExpr();
      break;
    case TokenKind::STRING:
      base = parseStringLiteral();
      break;
    case TokenKind::CHAR_LITERAL:
    case TokenKind::BYTE_LITERAL:
      base = parseCharLiteral();
      break;
    case TokenKind::TEMPLATE_STRING: {
      // Parse interpolated template string: `Hello ${name}!`
      std::string content = curTok.getTemplateString().value();
      SourceLocation tokStart = curTok.start;
      SourceLocation tokEnd = curTok.end;
      getNextToken();  // consume the template string token
      usesStringInterpolation_ = true;
      base = InterpolatedStringParser::parseToAst(
          content, tokStart, tokEnd, currentFilePath, sourceFileId_);
      break;
    }
    case TokenKind::PAREN_OPEN:
      base = parseParenExpr();
      break;
    case TokenKind::FOR:
      base = parseForLoop();
      break;
    case TokenKind::WHILE:
      base = parseWhileLoop();
      break;
    case TokenKind::VAR:
      base = parseVarStatement();
      break;
    case TokenKind::CONST:
      base = parseConstStatement();
      break;
    case TokenKind::THIS: {
      SourceLocation start = captureStart();
      base = std::make_unique<sun::ast::ThisExprAST>();
      getNextToken();  // eat 'this'
      base = finishNode(std::move(base), start);
      break;
    }
    case TokenKind::FUNCTION:
      parsingError(
          "'function' cannot be used as an expression; use a fat-arrow lambda "
          "such as '() => i32 { return 0; }' instead");
      break;
    case TokenKind::TRY: {
      SourceLocation start = captureStart();
      getNextToken();
      if (curTok.kind != TokenKind::BRACE_OPEN) {
        parsingError(
            "Prefix try was removed; use a try block with catch, or declare "
            "throws");
      }
      auto body = parseBlock(sun::ast::BlockKind::Try);
      std::vector<sun::ast::ExceptionHandler> handlers;
      while (curTok.kind == TokenKind::CATCH) {
        getNextToken();
        std::unique_ptr<ExprAST> binding;
        if (curTok.kind == TokenKind::PAREN_OPEN) {
          getNextToken();
          auto bindingStart = captureStart();
          expectCurrentTokenKind(TokenKind::IDENTIFIER,
                                 "expected catch binding name");
          auto name = curTok.getIdentifier().value();
          getNextToken();
          expectCurrentTokenKind(TokenKind::COLON,
                                 "expected ':' after catch binding");
          getNextToken();
          auto type = parseTypeAnnotation();
          binding = finishNode(std::make_unique<sun::ast::VariableCreationAST>(
                                   name, nullptr, std::move(type)),
                               bindingStart);
          expectCurrentTokenKind(TokenKind::PAREN_CLOSE,
                                 "expected ')' after catch type");
          getNextToken();
        }
        handlers.push_back(
            {std::move(binding), parseBlock(sun::ast::BlockKind::Catch)});
      }
      if (handlers.empty()) {
        parsingError("try block requires a catch handler");
      }
      return finishNode(std::make_unique<sun::ast::TryCatchAST>(
                            std::move(body), std::move(handlers)),
                        start);
      break;
    }
    case TokenKind::THROW:
      parsingError("'throw' is a statement and cannot be used as a value");
      break;
    case TokenKind::UNSAFE:
      base = parseUnsafeBlock();
      break;
    case TokenKind::NULL_LITERAL: {
      SourceLocation start = captureStart();
      base = std::make_unique<sun::ast::NullLiteralAST>();
      getNextToken();  // eat 'null'
      base = finishNode(std::move(base), start);
      break;
    }
    case TokenKind::TRUE_LITERAL: {
      SourceLocation start = captureStart();
      base = std::make_unique<sun::ast::BoolLiteralAST>(true);
      getNextToken();  // eat 'true'
      base = finishNode(std::move(base), start);
      break;
    }
    case TokenKind::FALSE_LITERAL: {
      SourceLocation start = captureStart();
      base = std::make_unique<sun::ast::BoolLiteralAST>(false);
      getNextToken();  // eat 'false'
      base = finishNode(std::move(base), start);
      break;
    }
    case TokenKind::BRACKET_OPEN:
      base = parseArrayLiteral();
      break;
  }

  if (!base) {
    return nullptr;
  }

  // Parse postfix expressions (array indexing)
  return parsePostfixExpr(std::move(base));
}

// Parse postfix expressions like obj.field or func(args) or arr[i, j]
unique_ptr<ExprAST> Parser::parsePostfixExpr(unique_ptr<ExprAST> base) {
  while (curTok.kind == TokenKind::PAREN_OPEN ||
         curTok.kind == TokenKind::DOT ||
         curTok.kind == TokenKind::BRACKET_OPEN) {
    if (curTok.kind == TokenKind::BRACKET_OPEN) {
      // Array indexing with optional slices: arr[i], arr[i, j], arr[1:10, :5]
      getNextToken();  // eat '['

      std::vector<std::unique_ptr<SliceExprAST>> indices;
      if (curTok.kind != TokenKind::BRACKET_CLOSE) {
        while (true) {
          // Parse slice component: either single index or range slice
          // Cases: expr, :, :expr, expr:, expr:expr
          SourceLocation compStart = captureStart();
          std::unique_ptr<ExprAST> start = nullptr;
          std::unique_ptr<ExprAST> end = nullptr;
          bool isRange = false;

          if (curTok.kind == TokenKind::COLON) {
            // Starts with colon: [:] or [:expr]
            isRange = true;
            getNextToken();  // eat ':'

            // Check if there's an end expression
            if (curTok.kind != TokenKind::COMMA &&
                curTok.kind != TokenKind::BRACKET_CLOSE) {
              end = parseExpression();
              if (!end) {
                return nullptr;
              }
            }
          } else {
            // Starts with expression: [expr] or [expr:] or [expr:expr]
            start = parseExpression();
            if (!start) {
              return nullptr;
            }

            if (curTok.kind == TokenKind::COLON) {
              // It's a range slice
              isRange = true;
              getNextToken();  // eat ':'

              // Check if there's an end expression
              if (curTok.kind != TokenKind::COMMA &&
                  curTok.kind != TokenKind::BRACKET_CLOSE) {
                end = parseExpression();
                if (!end) {
                  return nullptr;
                }
              }
            }
          }

          // Create the appropriate SliceExprAST
          if (isRange) {
            indices.push_back(
                finishNode(std::make_unique<SliceExprAST>(std::move(start),
                                                          std::move(end), true),
                           compStart));
          } else {
            indices.push_back(finishNode(
                std::make_unique<SliceExprAST>(std::move(start)), compStart));
          }

          if (curTok.kind == TokenKind::BRACKET_CLOSE) {
            break;
          }

          if (curTok.kind != TokenKind::COMMA) {
            parsingError("expected ']' or ',' in array index");
            return nullptr;
          }
          getNextToken();  // eat ','
        }
      }
      getNextToken();  // eat ']'

      if (indices.empty()) {
        parsingError("array index cannot be empty");
        return nullptr;
      }

      SourceLocation baseStart = base->getLocation();
      base = std::make_unique<sun::ast::IndexAST>(std::move(base),
                                                  std::move(indices));
      extendSpan(*base, baseStart);
    } else if (curTok.kind == TokenKind::DOT) {
      getNextToken();  // eat '.'

      if (curTok.kind != TokenKind::IDENTIFIER) {
        throwIdentifierError("expected member name after '.'");
        return nullptr;
      }

      std::string memberName = curTok.getIdentifier().value();
      getNextToken();  // eat identifier

      // Parse optional generic type arguments: .method<Type>()
      // Use backtracking to distinguish from comparison (e.g., this.x < 5)
      std::vector<std::unique_ptr<sun::ast::TypeAnnotation>> typeArgs;
      if (curTok.kind == TokenKind::LESS) {
        // Save parser state for backtracking
        Token savedCurTok = curTok;
        Token savedPrevTok = prevTok_;
        auto savedLexerPos = lexer.getPosition();
        auto savedTokenStack = tokenStack;

        getNextToken();  // eat '<'

        // Try to parse type arguments
        bool isGenericMethod = false;
        if (isTypeToken(curTok.kind) || curTok.kind == TokenKind::IDENTIFIER) {
          std::vector<std::unique_ptr<sun::ast::TypeAnnotation>> tempTypeArgs;
          tempTypeArgs.push_back(std::make_unique<sun::ast::TypeAnnotation>(
              parseTypeAnnotation()));

          // Parse additional type arguments separated by commas
          while (curTok.kind == TokenKind::COMMA) {
            getNextToken();  // eat ','
            if (!isTypeToken(curTok.kind) &&
                curTok.kind != TokenKind::IDENTIFIER) {
              break;  // Not a type arg after comma
            }
            tempTypeArgs.push_back(std::make_unique<sun::ast::TypeAnnotation>(
                parseTypeAnnotation()));
          }

          // Handle '>' or '>>' (for nested generics)
          if (isGreater()) {
            // Consume '>' (splits '>>', '>=', '>>=' if needed)
            consumeGreater("expected '>' after generic type arguments");

            // Must be followed by '(' for a method call
            if (curTok.kind == TokenKind::PAREN_OPEN) {
              isGenericMethod = true;
              typeArgs = std::move(tempTypeArgs);
            }
          }
        }

        if (!isGenericMethod) {
          // Not a generic method call - backtrack
          curTok = savedCurTok;
          prevTok_ = savedPrevTok;
          lexer.setPosition(savedLexerPos);
          tokenStack = savedTokenStack;
        }
      }

      SourceLocation baseStart = base->getLocation();
      base = std::make_unique<MemberAccessAST>(
          std::move(base), std::move(memberName), std::move(typeArgs));
      extendSpan(*base, baseStart);
    } else {
      // Function call as postfix: base(args)
      // This handles indirect calls through function pointer variables
      getNextToken();  // eat '('

      std::vector<std::unique_ptr<ExprAST>> args;
      if (curTok.kind != TokenKind::PAREN_CLOSE) {
        while (true) {
          if (auto arg = parseExpression()) {
            args.push_back(std::move(arg));
          } else {
            return nullptr;
          }

          if (curTok.kind == TokenKind::PAREN_CLOSE) {
            break;
          }

          if (curTok.kind != TokenKind::COMMA) {
            expectCurrentTokenKind(TokenKind::PAREN_CLOSE,
                                   "Expected ')' or ',' in argument list");
          }

          getNextToken();  // eat ','
        }
      }
      getNextToken();  // eat ')'

      // Create a unified call expression (callee is an expression)
      // The call spans from the callee's start to the closing ')'
      SourceLocation callLoc = base->getLocation();
      base = std::make_unique<sun::ast::CallExprAST>(std::move(base),
                                                     std::move(args));
      extendSpan(*base, callLoc);
    }
  }

  return base;
}

// Check if a token is a type keyword
bool Parser::isTypeToken(TokenKind kind) {
  switch (kind) {
    case TokenKind::TYPE_I8:
    case TokenKind::TYPE_I16:
    case TokenKind::TYPE_I32:
    case TokenKind::TYPE_I64:
    case TokenKind::TYPE_U8:
    case TokenKind::TYPE_U16:
    case TokenKind::TYPE_U32:
    case TokenKind::TYPE_U64:
    case TokenKind::TYPE_F32:
    case TokenKind::TYPE_F64:
    case TokenKind::TYPE_BOOL:
    case TokenKind::TYPE_VOID:
    case TokenKind::TYPE_CHAR:
    case TokenKind::ARRAY:
    case TokenKind::PTR:
    case TokenKind::RAW_PTR:
    case TokenKind::STATIC_PTR:
    case TokenKind::REF:
    case TokenKind::CONST:
    case TokenKind::FUNCTION:
    case TokenKind::IDENTIFIER:            // User-defined class types
    case TokenKind::INTRINSIC_IDENTIFIER:  // Intrinsic types like _params_of
      return true;
    default:
      return false;
  }
}

// Append the remaining segments of a dotted name after its first identifier.
void Parser::parseQualifiedNameTail(std::string& name) {
  while (curTok.kind == TokenKind::DOT) {
    getNextToken();  // eat '.'
    expectCurrentTokenKind(TokenKind::IDENTIFIER,
                           "expected identifier after '.'");
    name += "." + curTok.getIdentifier().value();
    getNextToken();  // eat identifier
  }
}

// Parse the constraint after the colon in `<T: _Numeric>`. Either a built-in
// trait (`_Numeric`, `_Lambda` — intrinsic identifiers) or an interface name (a
// possibly qualified identifier). Which kind a name denotes is settled in
// semantic analysis, not here.
sun::ast::TypeConstraint Parser::parseTypeConstraint(
    const std::string& paramName) {
  SourceLocation start = captureStart();

  if (curTok.kind == TokenKind::INTERFACE) {
    getNextToken();
    sun::ast::TypeConstraint constraint("interface");
    start.setEnd(prevTok_.end.line, prevTok_.end.column, prevTok_.end.offset);
    constraint.span = std::move(start);
    return constraint;
  }

  std::string name;
  if (curTok.kind == TokenKind::IDENTIFIER ||
      curTok.kind == TokenKind::INTRINSIC_IDENTIFIER) {
    name = std::get<std::string>(curTok.value);
  } else {
    parsingError("expected a constraint after ':' on type parameter '" +
                 paramName + "'");
  }
  getNextToken();  // eat the constraint
  parseQualifiedNameTail(name);

  sun::ast::TypeConstraint constraint(std::move(name));
  if (curTok.kind == TokenKind::LESS) {
    getNextToken();
    constraint.typeArguments.push_back(parseTypeAnnotation());
    while (curTok.kind == TokenKind::COMMA) {
      getNextToken();
      constraint.typeArguments.push_back(parseTypeAnnotation());
    }
    consumeGreater("expected '>' after constraint type arguments");
  }
  start.setEnd(prevTok_.end.line, prevTok_.end.column, prevTok_.end.offset);
  constraint.span = std::move(start);
  return constraint;
}

// Parse the trailing value pack in a parameter list: `args...`, or
// `args...: _params_of<T>`. The name is already consumed and '...' is current.
// Shared by function literals, prototypes and method declarations, so a pack
// written on any of them means the same thing.
VariadicParam Parser::parseVariadicParam(std::string name) {
  getNextToken();  // eat '...'

  std::optional<sun::ast::TypeAnnotation> constraint;
  if (curTok.kind == TokenKind::COLON) {
    getNextToken();  // eat ':'
    constraint = parseTypeAnnotation();
  }
  return VariadicParam(std::move(name), std::move(constraint));
}

// Parse a generic parameter list: <T>, <T, U>, <T: _Numeric>, <'a, T>.
// Shared by functions, classes, interfaces and interface methods, so a
// constraint written on any of them means the same thing. Lifetime
// parameters ('a) come first and land in lifetimesOut; a caller that
// passes nullptr does not accept them.
std::vector<sun::ast::TypeParameter> Parser::parseTypeParameterList(
    std::vector<sun::ast::LifetimeParameter>* lifetimesOut) {
  std::vector<sun::ast::TypeParameter> typeParameters;
  if (curTok.kind != TokenKind::LESS) {
    return typeParameters;
  }
  getNextToken();  // eat '<'

  bool sawLifetime = false;
  while (curTok.kind == TokenKind::LIFETIME) {
    if (!lifetimesOut) {
      parsingError("lifetime parameters are not supported here");
    }
    SourceLocation span = captureStart();
    span.setEnd(curTok.end.line, curTok.end.column, curTok.end.offset);
    std::string name = curTok.getLifetimeName().value();
    if (name == "this") {
      parsingError(
          "'this is a builtin lifetime and cannot be declared; use it "
          "directly in a class member signature");
    }
    if (name == "_") {
      parsingError(
          "'_ is the anonymous lifetime and cannot be declared; use it "
          "directly on a lambda type: <'_>(i32) => i32");
    }
    if (name[0] == '_') {
      parsingError("lifetime names starting with '_' are reserved");
    }
    lifetimesOut->emplace_back(std::move(name), std::move(span));
    sawLifetime = true;
    getNextToken();  // eat lifetime name

    if (curTok.kind == TokenKind::COMMA) {
      getNextToken();  // eat ','
    } else {
      break;
    }
  }

  while (curTok.kind == TokenKind::IDENTIFIER) {
    sun::ast::TypeParameter param(curTok.getIdentifier().value());
    getNextToken();  // eat type parameter name

    if (curTok.kind == TokenKind::COLON) {
      getNextToken();  // eat ':'
      param.constraint = parseTypeConstraint(param.name);
    }

    typeParameters.push_back(std::move(param));

    if (curTok.kind == TokenKind::COMMA) {
      getNextToken();  // eat ','
    } else {
      break;
    }
  }

  if (curTok.kind == TokenKind::LIFETIME) {
    parsingError("lifetime parameters come before type parameters: <'a, T>");
  }

  if (typeParameters.empty() && !sawLifetime) {
    throwIdentifierError("expected type parameter name after '<'");
  }

  consumeGreater("expected '>' after type parameters");
  return typeParameters;
}

// Parse a type annotation, including function and lambda callable types.
sun::ast::TypeAnnotation Parser::parseTypeAnnotation() {
  SourceLocation start = captureStart();
  sun::ast::TypeAnnotation type = parseTypeAnnotationImpl();
  start.setEnd(prevTok_.end.line, prevTok_.end.column, prevTok_.end.offset);
  type.span = std::move(start);
  return type;
}

sun::ast::TypeAnnotation Parser::parseTypeAnnotationImpl() {
  if (curTok.kind == TokenKind::UNSAFE) {
    getNextToken();
    auto type = parseTypeAnnotation();
    if ((!type.isFunction() && !type.isLambda()) || type.requiresUnsafe) {
      parsingError("'unsafe' must qualify a callable type exactly once");
    }
    type.requiresUnsafe = true;
    return type;
  }

  // Give the retired spelling a focused migration diagnostic.
  if (curTok.kind == TokenKind::UNDERSCORE) {
    parsingError(
        "function pointer types use 'function (i32) i32'; the "
        "'_(i32) -> i32' syntax was removed");
  }

  sun::ast::TypeAnnotation type;

  // A named function value is a thin, non-null function pointer.
  if (curTok.kind == TokenKind::FUNCTION) {
    type.baseName = "fn";
    getNextToken();  // eat 'function'

    expectCurrentTokenKind(TokenKind::PAREN_OPEN,
                           "expected '(' after 'function' in function type");
    getNextToken();  // eat '('

    // Parse parameter types
    if (curTok.kind != TokenKind::PAREN_CLOSE) {
      while (true) {
        auto paramType = parseTypeAnnotation();
        type.paramTypes.push_back(
            std::make_unique<sun::ast::TypeAnnotation>(std::move(paramType)));

        if (curTok.kind != TokenKind::COMMA) {
          break;
        }
        getNextToken();  // eat ','
      }
    }

    expectCurrentTokenKind(TokenKind::PAREN_CLOSE,
                           "expected ')' in function type");
    getNextToken();  // eat ')'

    if (!isTypeToken(curTok.kind) && curTok.kind != TokenKind::PAREN_OPEN &&
        curTok.kind != TokenKind::UNDERSCORE) {
      parsingError("expected return type after function pointer parameters");
    }

    type.returnType =
        std::make_unique<sun::ast::TypeAnnotation>(parseTypeAnnotation());

    if (curTok.kind == TokenKind::THROWS) {
      getNextToken();
      if (curTok.kind == TokenKind::IDENTIFIER) {
        parsingError("'throws' does not take an error type; use bare throws");
      }
      type.canError = true;
    }

    return type;
  }

  // A lifetime marker introduces a frame-bound lambda type - one whose
  // value carries a captured environment living in a stack frame (capture
  // lists, bound methods). <'a>(i32) => i32 names the frame; <'_>(i32) =>
  // i32 is a fresh anonymous lifetime related to nothing else. A plain
  // '(...) => ...' type is reserved for environment-free lambdas.
  bool refEnvMarker = false;
  std::string refEnvLifetime;
  if (curTok.kind == TokenKind::BRACKET_OPEN) {
    parsingError(
        "a frame-bound lambda type is written <'_>(i32) => i32 (or with a "
        "named lifetime, <'a>(i32) => i32); the '[ref]' marker was "
        "replaced by lifetime annotations");
  } else if (curTok.kind == TokenKind::LESS) {
    getNextToken();  // eat '<'
    expectCurrentTokenKind(TokenKind::LIFETIME,
                           "expected a lifetime after '<' in a lambda "
                           "type: <'_>(i32) => i32");
    refEnvLifetime = curTok.getLifetimeName().value();
    getNextToken();  // eat lifetime name
    consumeGreater(
        "expected '>' after the lifetime in a lambda type: <'_>(i32) => i32");
    expectCurrentTokenKind(TokenKind::PAREN_OPEN,
                           "expected a lambda type after the lifetime: "
                           "<'_>(i32) => i32");
    refEnvMarker = true;
  }

  // Check for lambda type: (param_types) => return_type [throws]
  if (curTok.kind == TokenKind::PAREN_OPEN) {
    type.baseName = "lambda";
    type.refEnv = refEnvMarker;
    type.lifetimeName = std::move(refEnvLifetime);
    getNextToken();  // eat '('

    // Parse parameter types
    if (curTok.kind != TokenKind::PAREN_CLOSE) {
      while (true) {
        auto paramType = parseTypeAnnotation();
        type.paramTypes.push_back(
            std::make_unique<sun::ast::TypeAnnotation>(std::move(paramType)));

        if (curTok.kind == TokenKind::COMMA) {
          getNextToken();  // eat ','
        } else {
          break;
        }
      }
    }

    expectCurrentTokenKind(TokenKind::PAREN_CLOSE,
                           "expected ')' in lambda type");
    getNextToken();  // eat ')'

    expectCurrentTokenKind(TokenKind::FAT_ARROW,
                           "expected '=>' before the return type of a "
                           "lambda type: (i32) => i32");
    getNextToken();  // eat '=>'

    type.returnType =
        std::make_unique<sun::ast::TypeAnnotation>(parseTypeAnnotation());

    // A lambda expresses failure through its return type.
    if (curTok.kind == TokenKind::THROWS) {
      getNextToken();
      if (curTok.kind == TokenKind::IDENTIFIER) {
        parsingError("'throws' does not take an error type; use bare throws");
      }
      type.canError = true;
    }

    return type;
  }

  if (curTok.kind == TokenKind::PTR) {
    // ptr<elementType> - owning pointer with unique_ptr semantics
    type.baseName = "ptr";
    getNextToken();  // eat 'ptr'

    expectCurrentTokenKind(TokenKind::LESS, "expected '<' after 'ptr'");
    getNextToken();  // eat '<'

    // Parse pointee type
    type.elementType =
        std::make_unique<sun::ast::TypeAnnotation>(parseTypeAnnotation());

    consumeGreater("expected '>' after ptr type");

    return type;
  }

  if (curTok.kind == TokenKind::RAW_PTR) {
    // raw_ptr<elementType> - non-owning pointer for C interop
    type.baseName = "raw_ptr";
    getNextToken();  // eat 'raw_ptr'

    expectCurrentTokenKind(TokenKind::LESS, "expected '<' after 'raw_ptr'");
    getNextToken();  // eat '<'

    // Parse pointee type
    type.elementType =
        std::make_unique<sun::ast::TypeAnnotation>(parseTypeAnnotation());

    consumeGreater("expected '>' after raw_ptr type");

    return type;
  }

  if (curTok.kind == TokenKind::STATIC_PTR) {
    // static_ptr<elementType> - pointer to immortal static data
    type.baseName = "static_ptr";
    getNextToken();  // eat 'static_ptr'

    expectCurrentTokenKind(TokenKind::LESS, "expected '<' after 'static_ptr'");
    getNextToken();  // eat '<'

    // Parse pointee type
    type.elementType =
        std::make_unique<sun::ast::TypeAnnotation>(parseTypeAnnotation());

    consumeGreater("expected '>' after static_ptr type");

    return type;
  }

  if (curTok.kind == TokenKind::CONST) {
    // const ref T - a reference whose referent cannot be changed
    getNextToken();  // eat 'const'
    expectCurrentTokenKind(
        TokenKind::REF, "expected 'ref' after 'const' in a type (const ref T)");
    type.constRef = true;
  }

  if (curTok.kind == TokenKind::REF) {
    // ref type - reference type with implicit dereferencing
    type.baseName = "ref";
    getNextToken();  // eat 'ref'

    // An optional lifetime names the referent's frame: ref 'a Bus
    if (curTok.kind == TokenKind::LIFETIME) {
      type.lifetimeName = curTok.getLifetimeName().value();
      if (type.lifetimeName == "_") {
        parsingError(
            "a plain 'ref T' is already anonymous; write it without '_");
      }
      getNextToken();  // eat lifetime name
    }

    // Parse referenced type directly (no parentheses)
    type.elementType =
        std::make_unique<sun::ast::TypeAnnotation>(parseTypeAnnotation());

    return type;
  }

  if (curTok.kind == TokenKind::ARRAY) {
    // array<T, N> or array<T, M, N> - fixed-size array type
    type.baseName = "array";
    getNextToken();  // eat 'array'

    expectCurrentTokenKind(TokenKind::LESS, "expected '<' after 'array'");
    getNextToken();  // eat '<'

    // Parse element type
    type.elementType =
        std::make_unique<sun::ast::TypeAnnotation>(parseTypeAnnotation());

    // Parse dimensions: each a number, or the name of a constant
    while (curTok.kind == TokenKind::COMMA) {
      getNextToken();  // eat ','

      sun::ast::ArrayDimension dimension;
      SourceLocation start = captureStart();
      if (curTok.kind == TokenKind::INTEGER) {
        dimension.size = static_cast<size_t>(curTok.getInteger().value());
        getNextToken();  // eat integer
      } else if (curTok.kind == TokenKind::IDENTIFIER) {
        // A constant, possibly named through its module: limits.N
        dimension.constantName = curTok.getIdentifier().value();
        getNextToken();  // eat the name
        while (curTok.kind == TokenKind::DOT) {
          getNextToken();  // eat '.'
          expectCurrentTokenKind(TokenKind::IDENTIFIER,
                                 "expected a name after '.' in array size");
          dimension.constantName += "." + curTok.getIdentifier().value();
          getNextToken();  // eat the name
        }
      } else {
        throwIdentifierError(
            "expected an array size: a number or the name of a constant");
      }
      start.setEnd(prevTok_.end.line, prevTok_.end.column, prevTok_.end.offset);
      dimension.position = std::move(start);
      type.arrayDimensions.push_back(std::move(dimension));
    }

    consumeGreater("expected '>' after array type");

    // Note: empty arrayDimensions is allowed - means "unsized" array
    // that accepts any array<T, ...> of the same element type

    return type;
  }

  {
    // Primitive type
    switch (curTok.kind) {
      case TokenKind::TYPE_I8:
        type.baseName = "i8";
        break;
      case TokenKind::TYPE_I16:
        type.baseName = "i16";
        break;
      case TokenKind::TYPE_I32:
        type.baseName = "i32";
        break;
      case TokenKind::TYPE_I64:
        type.baseName = "i64";
        break;
      case TokenKind::TYPE_U8:
        type.baseName = "u8";
        break;
      case TokenKind::TYPE_U16:
        type.baseName = "u16";
        break;
      case TokenKind::TYPE_U32:
        type.baseName = "u32";
        break;
      case TokenKind::TYPE_U64:
        type.baseName = "u64";
        break;
      case TokenKind::TYPE_F32:
        type.baseName = "f32";
        break;
      case TokenKind::TYPE_F64:
        type.baseName = "f64";
        break;
      case TokenKind::TYPE_BOOL:
        type.baseName = "bool";
        break;
      case TokenKind::TYPE_VOID:
        type.baseName = "void";
        break;
      case TokenKind::TYPE_CHAR:
        type.baseName = "char";
        break;
      case TokenKind::IDENTIFIER:
      case TokenKind::INTRINSIC_IDENTIFIER:
        // User-defined type (class name) or intrinsic type constraint (like
        // _params_of<T>)
        type.baseName = curTok.getIdentifier().value();
        break;
      default:
        parsingError("expected type name");
        type.baseName = "f64";  // default fallback
        return type;
    }
    getNextToken();  // eat type name

    parseQualifiedNameTail(type.baseName);

    // Check for generic type arguments: ClassName<'a, T, ...> (lifetime
    // arguments come first and never distinguish instantiations). A '<<'
    // here is the argument list opening straight onto a '<'a>' lambda
    // type (Box<<'a>() => i32>), so it splits into two '<'.
    splitLessIfShift();
    if (curTok.kind == TokenKind::LESS) {
      getNextToken();  // eat '<'

      while (curTok.kind == TokenKind::LIFETIME) {
        if (curTok.getLifetimeName().value() == "_") {
          parsingError(
              "the anonymous lifetime cannot be applied to a class; omit "
              "the lifetime arguments instead");
        }
        type.lifetimeArguments.push_back(curTok.getLifetimeName().value());
        getNextToken();  // eat lifetime name
        if (curTok.kind == TokenKind::COMMA) {
          getNextToken();  // eat ','
        } else {
          break;
        }
      }

      // Parse comma-separated list of type arguments (absent for an
      // application of lifetimes alone, e.g. Bus<'a>)
      if (curTok.kind != TokenKind::GREATER &&
          curTok.kind != TokenKind::RIGHT_SHIFT) {
        while (true) {
          if (curTok.kind == TokenKind::LIFETIME) {
            parsingError(
                "lifetime arguments come before type arguments: <'a, T>");
          }
          auto typeArg = parseTypeAnnotation();
          type.typeArguments.push_back(
              std::make_unique<sun::ast::TypeAnnotation>(std::move(typeArg)));

          if (curTok.kind == TokenKind::COMMA) {
            getNextToken();  // eat ','
          } else {
            break;
          }
        }
      }

      // Handle '>>' as two '>' for nested generics like Container<Container<T>>
      consumeGreater("expected '>' after generic type arguments");
    }
  }

  return type;
}

/**
 * True for '=' and every compound-assignment operator
 */
static bool isAssignmentOp(TokenKind kind) {
  return kind == TokenKind::EQUAL || compoundToBinaryOp(kind).has_value();
}

// Shared tail for `name = rhs` / `name op= rhs` once the target identifier
// has been consumed and curTok is the assignment operator. Does not consume
// the trailing ';' (the for-loop increment has none).
unique_ptr<ExprAST> Parser::finishVariableAssignment(
    const std::string& name, const SourceLocation& namePos) {
  Token opTok = curTok;
  getNextToken();  // eat '=' or 'op='
  auto value = parseExpression();
  if (!value) {
    return nullptr;
  }

  if (compoundToBinaryOp(opTok.kind)) {
    auto target = std::make_unique<VariableReferenceAST>(name);
    target->setLocation(namePos);
    return finishNode(std::make_unique<CompoundAssignmentAST>(
                          std::move(target), opTok, std::move(value)),
                      namePos);
  }
  return finishNode(
      std::make_unique<sun::ast::VariableAssignmentAST>(name, std::move(value)),
      namePos);
}

// Shared tail for `a.b = rhs` / `a.b op= rhs` / `this.f op= rhs` once the
// member-access target has been parsed and curTok is the assignment operator.
// Consumes the trailing ';'.
unique_ptr<ExprAST> Parser::finishMemberAssignment(unique_ptr<ExprAST> lhs) {
  Token opTok = curTok;
  getNextToken();  // eat '=' or 'op='
  auto value = parseExpression();
  if (!value) {
    return nullptr;
  }

  if (curTok.kind == TokenKind::SEMI_COLON) {
    getNextToken();
  } else {
    parsingError("expected ';' after member assignment");
  }

  SourceLocation start = lhs->getLocation();
  if (compoundToBinaryOp(opTok.kind)) {
    // Compound: keep the whole member access as the assignment target
    return finishNode(std::make_unique<CompoundAssignmentAST>(
                          std::move(lhs), opTok, std::move(value)),
                      start);
  }

  // Extract object and member from MemberAccessAST; releaseObject preserves
  // the full chain (e.g. this.a.b)
  auto* memberAccess = static_cast<MemberAccessAST*>(lhs.get());
  std::string memberName = memberAccess->getMemberName();
  auto object = memberAccess->releaseObject();

  return finishNode(
      std::make_unique<sun::ast::MemberAssignmentAST>(
          std::move(object), std::move(memberName), std::move(value)),
      start);
}

// The rest of `target[i] = value;` or `target[i] op= value;` once the indexed
// target has been parsed and the assignment operator is the current token
unique_ptr<ExprAST> Parser::finishIndexedAssignment(unique_ptr<ExprAST> expr) {
  Token opTok = curTok;
  getNextToken();  // eat '=' or 'op='
  auto value = parseExpression();
  if (!value) {
    return nullptr;
  }

  if (curTok.kind == TokenKind::SEMI_COLON) {
    getNextToken();
  } else {
    parsingError("expected ';' after indexed assignment");
  }

  SourceLocation start = expr->getLocation();
  if (compoundToBinaryOp(opTok.kind)) {
    return finishNode(std::make_unique<CompoundAssignmentAST>(
                          std::move(expr), opTok, std::move(value)),
                      start);
  }
  return finishNode(std::make_unique<sun::ast::IndexedAssignmentAST>(
                        std::move(expr), std::move(value)),
                    start);
}

unique_ptr<ExprAST> Parser::parseAssignmentOrExpression() {
  auto idToken = curTok;
  std::string idName = curTok.getIdentifier().value();

  getNextToken();  // eat identifier

  // Check for simple variable assignment: x = ... or x op= ...
  if (isAssignmentOp(curTok.kind)) {
    auto assign = finishVariableAssignment(idName, idToken.start);
    if (!assign) {
      return nullptr;
    }

    if (curTok.kind == TokenKind::SEMI_COLON) {
      getNextToken();
    } else {
      parsingError("expected ';' after variable assignment");
    }
    return assign;
  }

  // Not an assignment, parse as expression
  // Put back the identifier token for expression parsing
  pushToken(idToken);
  auto expr = parseExpression();

  // Check for indexed assignment: x[i] = value or x[i] op= value
  if (isAssignmentOp(curTok.kind) && expr->getType() == ASTNodeType::INDEX) {
    return finishIndexedAssignment(std::move(expr));
  }

  // Check for member assignment: a.b = value, a.b.c.d = value, a.b op= value
  if (isAssignmentOp(curTok.kind) &&
      expr->getType() == ASTNodeType::MEMBER_ACCESS) {
    return finishMemberAssignment(std::move(expr));
  }

  if (curTok.kind == TokenKind::SEMI_COLON) {
    getNextToken();
  } else {
    parsingError("expected ';' after expression statement");
  }
  return expr;
}

unique_ptr<ExprAST> Parser::parseExpression() {
  // Named functions are declarations. Lambdas are the function form that can
  // appear in expression position.
  if (curTok.kind == TokenKind::FUNCTION) {
    parsingError(
        "'function' cannot be used as an expression; use a fat-arrow lambda "
        "such as '() => i32 { return 0; }' instead");
  }
  if (isLambdaLiteralStart()) {
    return parseLambda();
  }

  auto lhs = parseUnary();
  if (!lhs) {
    return nullptr;
  }

  auto expr = parseBinOpRhs(0, std::move(lhs));
  if (!expr) {
    return nullptr;
  }

  // Ternary conditional: cond ? then : else (right-associative)
  if (curTok.kind == TokenKind::QUESTION) {
    SourceLocation qLoc = curTok.start;
    getNextToken();  // eat '?'
    auto thenExpr = parseExpression();
    if (!thenExpr) {
      return nullptr;
    }
    if (curTok.kind != TokenKind::COLON) {
      parsingError("expected ':' in ternary expression");
    }
    getNextToken();  // eat ':'
    auto elseExpr = parseExpression();
    if (!elseExpr) {
      return nullptr;
    }
    SourceLocation start = expr->getLocation();
    auto ternary = std::make_unique<sun::ast::TernaryExprAST>(
        std::move(expr), std::move(thenExpr), std::move(elseExpr), qLoc);
    extendSpan(*ternary, start);
    return ternary;
  }
  return expr;
}

std::unique_ptr<ExprAST> Parser::parseBinOpRhs(int exprPrec,
                                               std::unique_ptr<ExprAST> lhs) {
  while (true) {
    if (curTok.precedence < exprPrec) {
      return lhs;
    }

    Token binOp = curTok;
    getNextToken();  // eat binop

    // `&&` / `||` lex as two bitwise operators; point newcomers at `and`/`or`.
    if ((binOp.kind == TokenKind::AMPERSAND || binOp.kind == TokenKind::PIPE) &&
        curTok.kind == binOp.kind && curTok.start.offset == binOp.end.offset) {
      curTok = Token::make(binOp.kind, binOp.start, curTok.end);
      parsingError(binOp.kind == TokenKind::AMPERSAND
                       ? "unexpected '&&' - Sun spells logical and as 'and'"
                       : "unexpected '||' - Sun spells logical or as 'or'");
    }

    auto rhs = parseUnary();
    if (!rhs) {
      return nullptr;
    }

    if (binOp.precedence < curTok.precedence) {
      rhs = parseBinOpRhs(binOp.precedence + 1, std::move(rhs));
      if (!rhs) {
        return nullptr;
      }
    }

    SourceLocation start = lhs->getLocation();
    lhs = std::make_unique<sun::ast::BinaryExprAST>(binOp, std::move(lhs),
                                                    std::move(rhs));
    extendSpan(*lhs, start);
  }
}

std::unique_ptr<PrototypeAST> Parser::parsePrototype() {
  SourceLocation start = captureStart();
  std::string fnName;

  // Allow both regular identifiers and intrinsic identifiers (e.g., __index__)
  if (curTok.kind != TokenKind::IDENTIFIER &&
      curTok.kind != TokenKind::INTRINSIC_IDENTIFIER) {
    throwIdentifierError("Expected function name in prototype");
  }

  fnName = curTok.getIdentifier().value();
  getNextToken();

  // Parse optional type parameters: function name<T, U>(...)
  std::vector<sun::ast::TypeParameter> typeParameters =
      parseTypeParameterList();

  expectCurrentTokenKind(TokenKind::PAREN_OPEN, "Expected '(' in prototype");

  std::vector<std::pair<std::string, sun::ast::TypeAnnotation>> args;

  getNextToken();  // eat '('
  if (curTok.kind == TokenKind::PAREN_CLOSE) {
    getNextToken();  // eat ')'
    // Check for return type (only if followed by a type token)
    std::optional<sun::ast::TypeAnnotation> retType;
    if (curTok.kind != TokenKind::BRACE_OPEN &&
        curTok.kind != TokenKind::SEMI_COLON &&
        (isTypeToken(curTok.kind) || curTok.kind == TokenKind::PAREN_OPEN ||
         curTok.kind == TokenKind::UNDERSCORE)) {
      retType = parseTypeAnnotation();
    }
    auto proto = std::make_unique<PrototypeAST>(
        fnName, std::move(args), std::move(retType), std::move(typeParameters));
    start.setEnd(prevTok_.end.line, prevTok_.end.column, prevTok_.end.offset);
    proto->setLocation(std::move(start));
    return proto;
  }

  std::optional<VariadicParam> variadicParam;

  bool cVariadic = false;

  while (curTok.kind == TokenKind::IDENTIFIER ||
         curTok.kind == TokenKind::ELLIPSIS) {
    // C-style trailing varargs: `fn(fmt: raw_ptr<u8>, ...)`. Distinct from
    // Sun's `args...` pack below, which binds a name.
    if (curTok.kind == TokenKind::ELLIPSIS) {
      if (args.empty()) {
        parsingError(
            "'...' must follow at least one named parameter; C varargs "
            "cannot be the only parameter");
      }
      cVariadic = true;
      getNextToken();  // eat '...'
      break;           // must be last
    }

    std::string argName = curTok.getIdentifier().value();
    getNextToken();  // eat identifier

    // A value pack ends the parameter list: args... or args...: _params_of<T>
    if (curTok.kind == TokenKind::ELLIPSIS) {
      variadicParam = parseVariadicParam(std::move(argName));
      break;
    }

    // Type annotation is required: arg: type
    if (curTok.kind != TokenKind::COLON) {
      parsingError("Expected ':' and type annotation for argument '" + argName +
                   "'");
    }
    getNextToken();  // eat ':'
    auto argType = parseTypeAnnotation();

    args.emplace_back(std::move(argName), std::move(argType));

    if (curTok.kind == TokenKind::COMMA) {
      getNextToken();
    } else {
      break;
    }
  }

  if (curTok.kind != TokenKind::PAREN_CLOSE) {
    throwIdentifierError("Expected ')' in prototype");
  }

  // success.
  getNextToken();  // eat ')'."

  // Check for return type (only if followed by a type token, not semicolon)
  // Type can start with: type keywords, '(' for lambda type, '_' for fn type
  std::optional<sun::ast::TypeAnnotation> retType;
  if (curTok.kind != TokenKind::BRACE_OPEN &&
      curTok.kind != TokenKind::SEMI_COLON &&
      (isTypeToken(curTok.kind) || curTok.kind == TokenKind::PAREN_OPEN ||
       curTok.kind == TokenKind::UNDERSCORE)) {
    retType = parseTypeAnnotation();
  }

  auto proto = std::make_unique<PrototypeAST>(
      fnName, std::move(args), std::move(retType), std::move(typeParameters),
      std::move(variadicParam));
  proto->setCVariadic(cVariadic);
  start.setEnd(prevTok_.end.line, prevTok_.end.column, prevTok_.end.offset);
  proto->setLocation(std::move(start));
  return proto;
}

unique_ptr<BlockExprAST> Parser::parseBlock(BlockKind kind, bool itemLevel) {
  SourceLocation start = captureStart();
  std::vector<unique_ptr<ExprAST>> body;

  expectCurrentTokenKind(TokenKind::BRACE_OPEN, "expected '{'");
  getNextToken();  // eat {

  bool savedItemLevel = atItemLevel_;
  atItemLevel_ = itemLevel;
  while (curTok.kind != TokenKind::BRACE_CLOSE &&
         curTok.kind != TokenKind::TOK_EOF) {
    if (auto stmt = parseStatement()) {
      body.push_back(std::move(stmt));
    }
    // No error recovery needed - parseStatement handles its own token
    // consumption
  }
  atItemLevel_ = savedItemLevel;

  expectCurrentTokenKind(TokenKind::BRACE_CLOSE,
                         "expected '}' at end of block");

  getNextToken();  // eat }

  return finishNode(std::make_unique<BlockExprAST>(std::move(body), kind),
                    start);
}

unique_ptr<BlockExprAST> Parser::parseProgram() {
  TimingStage parseTiming(TimingStages::Parse);
  SourceLocation start = captureStart();
  std::vector<unique_ptr<ExprAST>> body;

  atItemLevel_ = true;
  while (curTok.kind != TokenKind::BRACE_CLOSE &&
         curTok.kind != TokenKind::TOK_EOF) {
    if (auto stmt = parseStatement()) {
      body.push_back(std::move(stmt));
    }
    // No error recovery needed - parseStatement handles its own token
    // consumption
  }

  return finishNode(
      std::make_unique<sun::ast::SourceFileAST>(std::move(body)),
      start);
}

bool Parser::parsePublic() {
  if (curTok.kind != TokenKind::PUBLIC) {
    return false;
  }
  getNextToken();  // eat 'public'
  if (curTok.kind == TokenKind::PUBLIC) {
    parsingError("duplicate 'public' modifier");
  }
  return true;
}

// True when the current token is the contextual `method` keyword. It is not a
// reserved word, so `var method: String;` and `req.method` keep working.
bool Parser::atMethodKeyword() const {
  return curTok.kind == TokenKind::IDENTIFIER &&
         curTok.getIdentifier() == "method";
}

bool Parser::parseConstModifier() {
  if (curTok.kind != TokenKind::CONST) {
    return false;
  }
  getNextToken();  // eat 'const'
  if (curTok.kind == TokenKind::CONST) {
    parsingError("duplicate 'const' modifier");
  }
  if (curTok.kind == TokenKind::PUBLIC) {
    parsingError("'public' must come before 'const'");
  }
  return true;
}

/**
 * Statement kinds that may carry a `public` modifier at item level.
 */
static bool isPublicableStatementStart(TokenKind kind) {
  switch (kind) {
    case TokenKind::MODULE:
    case TokenKind::PARTIAL:
    case TokenKind::PACKED_CLASS:
    case TokenKind::EXCEPTION:
    case TokenKind::CLASS:
    case TokenKind::INTERFACE:
    case TokenKind::ENUM:
    case TokenKind::VAR:
    case TokenKind::CONST:
    case TokenKind::EXTERN:
    case TokenKind::FUNCTION:
    case TokenKind::DECLARE:
      return true;
    default:
      return false;
  }
}

unique_ptr<ExprAST> Parser::parseStatement() {
  if (curTok.kind != TokenKind::PUBLIC) {
    return parseStatementCore();
  }

  SourceLocation start = captureStart();
  parsePublic();
  if (!atItemLevel_) {
    parsingError("'public' is only allowed on module-level declarations");
  }
  // Tests are never importable — they exist only in the test binary — so a
  // visibility modifier on one is always a mistake.
  if (curTok.kind == TokenKind::TEST_FUNCTION) {
    parsingError(
        "a test function cannot be 'public'; tests are never importable and "
        "are compiled only into the test binary");
  }
  if (!isPublicableStatementStart(curTok.kind)) {
    parsingError(
        "'public' must precede a declaration (module, class, interface, "
        "enum, function, extern, declare, var or const)");
  }

  auto node = parseStatementCore();
  if (node) {
    if (node->getType() == ASTNodeType::REFERENCE_CREATION) {
      parsingError("'public' cannot be applied to a reference");
    }
    // Apply the modifier to every module written in a dotted declaration.
    for (auto* current = node.get(); current;) {
      auto* module = dynamic_cast<ModuleAST*>(current);
      auto* inner = module ? module->getShorthandChild() : nullptr;
      current->setVisibility(Visibility::Public);
      extendSpanStart(*current, start);
      current = inner;
    }
  }
  return node;
}

unique_ptr<ExprAST> Parser::parseStatementCore() {
  switch (curTok.kind) {
    case TokenKind::DECLARE:
      return parseDeclareStatement();

    case TokenKind::MANIFEST:
      return parseManifest();

    case TokenKind::MODULE:
      return parseModuleDecl();

    case TokenKind::USING:
      return parseUsingStatement();

    case TokenKind::PARTIAL: {
      // partial class X { ... } - partial class (methods only)
      getNextToken();  // eat 'partial'
      if (curTok.kind == TokenKind::PACKED_CLASS) {
        // A partial carries methods only, so there is no layout to pack
        parsingError("'partial' cannot be combined with 'packed_class'");
        return nullptr;
      }
      if (curTok.kind != TokenKind::CLASS) {
        parsingError("expected 'class' after 'partial'");
        return nullptr;
      }
      auto classDef = parseClassDefinition();
      if (classDef) {
        classDef->setIsPartial(true);
        if (classDef->getAlignment()) {
          parsingError("partial class cannot declare alignment");
        }
        // Validate: no fields allowed in partial class
        if (!classDef->getFields().empty()) {
          parsingError("partial class cannot define fields");
          return nullptr;
        }
        // Validate: no constructors allowed in partial class
        for (const auto& method : classDef->getMethods()) {
          if (method.isConstructor) {
            parsingError("partial class cannot define constructors");
            return nullptr;
          }
        }
      }
      while (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();  // optional semicolons
      }
      return classDef;
    }

    case TokenKind::PACKED_CLASS:
    case TokenKind::EXCEPTION:
    case TokenKind::CLASS: {
      // packed_class lays fields out with no padding; otherwise identical
      bool isPacked = curTok.kind == TokenKind::PACKED_CLASS;
      auto classDef = parseClassDefinition();
      if (classDef) {
        classDef->setIsPacked(isPacked);
      }
      while (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();  // optional semicolons
      }
      return classDef;
    }

    case TokenKind::INTERFACE: {
      auto interfaceDef = parseInterfaceDefinition();
      while (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();  // optional semicolons
      }
      return interfaceDef;
    }

    case TokenKind::ENUM: {
      auto enumDef = parseEnumDefinition();
      while (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();  // optional semicolons
      }
      return enumDef;
    }

    case TokenKind::VAR:
      return parseVarStatement();  // returns VarDeclExprAST or similar

    case TokenKind::CONST:
      return parseConstStatement();

    case TokenKind::REF:
      return parseRefStatement(captureStart(), /*isMutable=*/true);

    case TokenKind::IF:
      return parseIfStatement();  // returns IfStmtAST (different from
                                  // if-expression!)
    case TokenKind::FOR:
      return parseForLoop();  // returns ForStmtAST
    case TokenKind::WHILE:
      return parseWhileLoop();  // returns WhileExprAST
    case TokenKind::BREAK:
      return parseBreak();  // returns BreakAST
    case TokenKind::CONTINUE:
      return parseContinue();  // returns ContinueAST
    case TokenKind::EXTERN: {
      if (!atItemLevel_) {
        parsingError("extern declarations are only allowed at module scope");
      }
      auto decl = parseExtern();
      if (decl && decl->getType() == ASTNodeType::VARIABLE_CREATION) {
        expectCurrentTokenKind(
            TokenKind::SEMI_COLON,
            "expected ';' after extern variable declaration");
        getNextToken();
      } else if (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();  // extern function semicolons remain optional
      }
      return decl;
    }
    case TokenKind::FUNCTION: {
      if (!atItemLevel_) {
        parsingError(
            "function declarations are only allowed at module scope; move "
            "the declaration to module scope and pass captured values as "
            "parameters, or use a lambda");
      }
      // Function definitions don't need trailing semicolons
      auto func = parseFunction();
      while (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();  // optional semicolons
      }
      return func;
    }
    case TokenKind::TEST_FUNCTION: {
      if (!atItemLevel_) {
        parsingError(
            "test declarations are only allowed at module scope; move the "
            "test to module scope");
      }
      auto func = parseFunction(/*isClassMethod=*/false, /*isTest=*/true);
      while (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();  // optional semicolons
      }
      return func;
    }
    case TokenKind::IDENTIFIER: {
      return parseAssignmentOrExpression();
    }
    case TokenKind::THIS: {
      // Handle this.field = value; or this.method(...);
      SourceLocation start = captureStart();
      auto thisExpr = std::make_unique<sun::ast::ThisExprAST>();
      getNextToken();  // eat 'this'
      thisExpr = finishNode(std::move(thisExpr), start);

      // Must be followed by '.'
      if (curTok.kind != TokenKind::DOT) {
        parsingError("expected '.' after 'this'");
        return nullptr;
      }

      // Parse postfix expressions (member accesses, method calls)
      auto lhs = parsePostfixExpr(std::move(thisExpr));
      if (!lhs) {
        return nullptr;
      }

      // Check for assignment: this.field = value or this.field op= value
      if (isAssignmentOp(curTok.kind) &&
          lhs->getType() == ASTNodeType::MEMBER_ACCESS) {
        return finishMemberAssignment(std::move(lhs));
      }
      // this.items[i] = value or this.items[i] op= value
      if (isAssignmentOp(curTok.kind) && lhs->getType() == ASTNodeType::INDEX) {
        return finishIndexedAssignment(std::move(lhs));
      }

      // Not an assignment - expression statement (like method call)
      if (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();
      } else {
        parsingError("expected ';' after expression statement");
      }
      return lhs;
    }
    case TokenKind::RETURN: {
      // parse return <expr>; or return;
      SourceLocation start = captureStart();
      getNextToken();  // eat 'return'
      {
        std::unique_ptr<ExprAST> expr;
        // Check if there's an expression after return (not just semicolon)
        if (curTok.kind != TokenKind::SEMI_COLON) {
          expr = parseExpression();
          if (!expr) {
            return nullptr;
          }
        }

        if (curTok.kind == TokenKind::SEMI_COLON) {
          getNextToken();
        } else {
          parsingError("expected ';' after return statement");
        }

        return finishNode(
            std::make_unique<sun::ast::ReturnExprAST>(std::move(expr)), start);
      }
    }
    case TokenKind::TRY: {
      auto tryExpr = parseExpression();
      if (!tryExpr) {
        return nullptr;
      }
      return tryExpr;
    }
    case TokenKind::THROW: {
      SourceLocation start = captureStart();
      getNextToken();
      auto value =
          curTok.kind == TokenKind::SEMI_COLON ? nullptr : parseExpression();
      expectCurrentTokenKind(TokenKind::SEMI_COLON, "expected ';' after throw");
      getNextToken();
      return finishNode(std::make_unique<sun::ast::ThrowAST>(std::move(value)),
                        start);
    }
    case TokenKind::CATCH:
      parsingError("'catch' must follow a try block");
      return nullptr;
    case TokenKind::SEMI_COLON:
      getNextToken();  // ignore empty statement
      return nullptr;
    default: {
      // expression statement
      auto expr = parseExpression();
      if (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();
        return expr;
      }
      // Many languages warn here: "missing semicolon" or make it optional in
      // some contexts
      parsingError("expected ';' after expression statement");
    }
  }
}

unique_ptr<ExprAST> Parser::parseForLoop() {
  SourceLocation forStart = captureStart();
  getNextToken();  // eat 'for'

  expectCurrentTokenKind(TokenKind::PAREN_OPEN, "Expected '(' after 'for'");
  getNextToken();  // eat '('

  // Check for for-in loop: for (var x: T in iterable) { ... }
  // We need to distinguish from for (var i: i32 = 0; ...; ...) { ... }
  if (curTok.kind == TokenKind::VAR || curTok.kind == TokenKind::CONST) {
    // Save state for potential backtracking
    Token savedCurTok = curTok;
    Token savedPrevTok = prevTok_;
    auto savedLexerPos = lexer.getPosition();
    auto savedTokenStack = tokenStack;
    bool isConst = curTok.kind == TokenKind::CONST;

    getNextToken();  // eat 'var' / 'const'

    if (curTok.kind == TokenKind::IDENTIFIER) {
      std::string varName = curTok.getIdentifier().value();
      getNextToken();  // eat identifier

      if (curTok.kind == TokenKind::COLON) {
        getNextToken();  // eat ':'
        sun::ast::TypeAnnotation typeAnnot = parseTypeAnnotation();

        // Now check if next token is 'in' (contextual keyword)
        if (curTok.kind == TokenKind::IDENTIFIER &&
            curTok.getIdentifier().value() == "in") {
          // It's a for-in loop!
          getNextToken();  // eat 'in'

          auto iterable = parseExpression();
          if (!iterable) {
            return nullptr;
          }

          expectCurrentTokenKind(TokenKind::PAREN_CLOSE,
                                 "Expected ')' after for-in iterable");
          getNextToken();  // eat ')'

          // Require curly braces for for-in body
          expectCurrentTokenKind(TokenKind::BRACE_OPEN,
                                 "Expected '{' for for-in body");

          auto bodyBlock = parseBlock(BlockKind::Loop);
          if (!bodyBlock) {
            return nullptr;
          }

          // Body kept as a block; LoweringPass normalizes it
          unique_ptr<ExprAST> body = std::move(bodyBlock);

          return finishNode(std::make_unique<sun::ast::ForInExprAST>(
                                std::move(varName), std::move(typeAnnot),
                                std::move(iterable), std::move(body), isConst),
                            forStart);
        }
      }
    }

    // Not a for-in loop, backtrack and continue with traditional for loop
    curTok = savedCurTok;
    prevTok_ = savedPrevTok;
    lexer.setPosition(savedLexerPos);
    tokenStack = savedTokenStack;
  }

  // Traditional for loop: for (init; condition; increment) { body }
  // Parse initialization (can be empty, var declaration, or assignment)
  unique_ptr<ExprAST> init;
  if (curTok.kind != TokenKind::SEMI_COLON) {
    // Check if it's a variable declaration
    if (curTok.kind == TokenKind::VAR || curTok.kind == TokenKind::CONST) {
      init = parseVarDeclaration();  // Without semicolon consumption
    } else {
      init = parseExpression();
    }
    if (!init) {
      return nullptr;
    }
  }

  expectCurrentTokenKind(TokenKind::SEMI_COLON,
                         "Expected ';' after for loop initialization");
  getNextToken();  // eat ';'

  // Parse condition (can be empty for infinite loop)
  unique_ptr<ExprAST> condition;
  if (curTok.kind != TokenKind::SEMI_COLON) {
    condition = parseExpression();
    if (!condition) {
      return nullptr;
    }
  }

  expectCurrentTokenKind(TokenKind::SEMI_COLON,
                         "Expected ';' after for loop condition");
  getNextToken();  // eat ';'

  // Parse increment (can be empty) - can be assignment or expression
  unique_ptr<ExprAST> increment;
  if (curTok.kind != TokenKind::PAREN_CLOSE) {
    // Check for assignment (identifier = expr)
    if (curTok.kind == TokenKind::IDENTIFIER) {
      auto savedPos = lexer.getPosition();
      auto savedTok = curTok;
      Token savedPrevTok = prevTok_;
      std::string idName = std::get<std::string>(curTok.value);
      getNextToken();

      if (isAssignmentOp(curTok.kind)) {
        // It's an assignment: i = i + 1 or i op= expr (no trailing ';')
        increment = finishVariableAssignment(idName, savedTok.start);
        if (!increment) {
          return nullptr;
        }
      } else {
        // Not an assignment, backtrack and parse as expression
        lexer.setPosition(savedPos);
        curTok = savedTok;
        prevTok_ = savedPrevTok;
        increment = parseExpression();
      }
    } else {
      increment = parseExpression();
    }
    if (!increment) {
      return nullptr;
    }
  }

  expectCurrentTokenKind(TokenKind::PAREN_CLOSE,
                         "Expected ')' after for loop increment");
  getNextToken();  // eat ')'

  // Require curly braces for for-loop body
  expectCurrentTokenKind(TokenKind::BRACE_OPEN,
                         "Expected '{' for for-loop body");

  auto bodyBlock = parseBlock(BlockKind::Loop);
  if (!bodyBlock) {
    return nullptr;
  }

  // Body kept as a block; LoweringPass normalizes it
  unique_ptr<ExprAST> body = std::move(bodyBlock);

  return finishNode(std::make_unique<sun::ast::ForExprAST>(
                        std::move(init), std::move(condition),
                        std::move(increment), std::move(body)),
                    forStart);
}

unique_ptr<sun::ast::WhileExprAST> Parser::parseWhileLoop() {
  SourceLocation start = captureStart();
  getNextToken();  // eat 'while'

  expectCurrentTokenKind(TokenKind::PAREN_OPEN, "Expected '(' after 'while'");
  getNextToken();  // eat '('

  auto condition = parseExpression();
  if (!condition) {
    return nullptr;
  }

  expectCurrentTokenKind(TokenKind::PAREN_CLOSE,
                         "Expected ')' after while condition");
  getNextToken();  // eat ')'

  // Require curly braces for while-loop body
  expectCurrentTokenKind(TokenKind::BRACE_OPEN,
                         "Expected '{' for while-loop body");

  auto bodyBlock = parseBlock(BlockKind::Loop);
  if (!bodyBlock) {
    return nullptr;
  }

  // Body kept as a block; LoweringPass normalizes it
  unique_ptr<ExprAST> body = std::move(bodyBlock);

  return finishNode(std::make_unique<sun::ast::WhileExprAST>(
                        std::move(condition), std::move(body)),
                    start);
}

unique_ptr<sun::ast::BreakAST> Parser::parseBreak() {
  SourceLocation start = captureStart();
  getNextToken();  // eat 'break'

  // Expect semicolon after break
  if (curTok.kind == TokenKind::SEMI_COLON) {
    getNextToken();  // eat ';'
  }

  return finishNode(std::make_unique<sun::ast::BreakAST>(), start);
}

unique_ptr<sun::ast::ContinueAST> Parser::parseContinue() {
  SourceLocation start = captureStart();
  getNextToken();  // eat 'continue'

  // Expect semicolon after continue
  if (curTok.kind == TokenKind::SEMI_COLON) {
    getNextToken();  // eat ';'
  }

  return finishNode(std::make_unique<sun::ast::ContinueAST>(), start);
}

std::unique_ptr<ExprAST> Parser::parseExtern() {
  SourceLocation start = captureStart();
  getNextToken();  // eat 'extern'

  // Only the C ABI exists today. The spelling is optional.
  bool explicitCAbi = false;
  if (curTok.kind == TokenKind::STRING) {
    explicitCAbi = true;
    std::string abi = curTok.getString().value();
    if (abi != "C") {
      parsingError("unsupported extern ABI '" + abi + "'; expected \"C\"");
    }
    getNextToken();
  }

  auto parseLinkName = [&]() -> std::optional<std::string> {
    if (curTok.kind != TokenKind::IDENTIFIER ||
        curTok.getIdentifier().value() != "as") {
      return std::nullopt;
    }
    getNextToken();
    if (curTok.kind != TokenKind::STRING) {
      parsingError("expected a string literal C symbol name after 'as'");
      return std::nullopt;
    }
    std::string symbol = curTok.getString().value();
    if (symbol.empty()) {
      parsingError("C symbol name after 'as' cannot be empty");
    }
    getNextToken();
    return symbol;
  };

  if (curTok.kind == TokenKind::FUNCTION) {
    getNextToken();
    auto proto = parsePrototype();
    if (proto) {
      if (auto symbol = parseLinkName()) {
        proto->setLinkName(std::move(*symbol));
      }
    }
    auto fn = std::make_unique<FunctionAST>(std::move(proto), nullptr);
    fn->setCExtern(true);
    return finishNode(std::move(fn), start);
  }

  if (curTok.kind == TokenKind::VAR) {
    getNextToken();
    expectCurrentTokenKind(TokenKind::IDENTIFIER,
                           "expected identifier after 'extern var'");
    std::string name = curTok.getIdentifier().value();
    getNextToken();
    expectCurrentTokenKind(TokenKind::COLON, "extern variable '" + name +
                                                 "' requires an explicit type");
    getNextToken();
    sun::ast::TypeAnnotation type = parseTypeAnnotation();
    auto var = std::make_unique<VariableCreationAST>(
        name, nullptr,
        std::optional<sun::ast::TypeAnnotation>(std::move(type)));
    var->setCExtern(true);
    var->setExplicitCAbi(explicitCAbi);
    if (auto symbol = parseLinkName()) {
      var->setLinkName(std::move(*symbol));
    }
    if (curTok.kind == TokenKind::EQUAL) {
      parsingError("extern variable '" + name + "' cannot have an initializer");
    }
    return finishNode(std::move(var), start);
  }

  parsingError("expected 'function' or 'var' after 'extern'");
  return nullptr;
}

/** Parses source dependencies and target-specific manifest settings. */
unique_ptr<sun::ast::ManifestAST> Parser::parseManifest() {
  SourceLocation start = captureStart();
  getNextToken();  // eat 'manifest'

  expectCurrentTokenKind(TokenKind::BRACE_OPEN,
                         "expected '{' for manifest block");
  getNextToken();  // eat '{'

  std::vector<ManifestSunDependency> suns;
  std::vector<ManifestMoonDependency> moons;
  std::vector<ManifestProtoDependency> protos;
  std::vector<ManifestArchiveDependency> archives;
  std::vector<ManifestTargetBlock> targets;
  std::vector<ManifestSunDependency> testSuns;

  while (curTok.kind == TokenKind::IDENTIFIER) {
    auto ident = curTok.getIdentifier().value();
    getNextToken();  // eat identifier

    expectCurrentTokenKind(TokenKind::COLON,
                           "expected ':' after '" + ident + "' in manifest");
    getNextToken();  // eat ':'

    if (ident == "id") {
      parsingError(
          "manifest id is no longer supported; use the configured "
          "entrypoint name or --id for direct compilation");
    } else if (ident == "source_files") {
      suns = parseManifestSuns();
    } else if (ident == "libraries") {
      moons = parseManifestMoons();
    } else if (ident == "protos") {
      protos = parseManifestProtos();
    } else if (ident == "archives") {
      archives = parseManifestArchives();
    } else if (ident == "target") {
      targets = parseManifestTargets();
    } else if (ident == "test_files") {
      testSuns = parseManifestSuns();
    } else {
      parsingError("unexpected identifier '" + ident +
                   "' in manifest; expected 'source_files', 'test_files', "
                   "'libraries', 'protos', 'archives' or 'target'");
    }

    // Sections are newline-separated; a trailing ',' or ';' is tolerated
    if (curTok.kind == TokenKind::SEMI_COLON ||
        curTok.kind == TokenKind::COMMA) {
      getNextToken();
    }
  }

  expectCurrentTokenKind(TokenKind::BRACE_CLOSE,
                         "expected '}' at end of manifest block");
  getNextToken();  // eat '}'

  return finishNode(
      std::make_unique<sun::ast::ManifestAST>(
          std::move(suns), std::move(moons), std::move(protos),
          std::move(archives), std::move(targets), std::move(testSuns)),
      start);
}

// Parse the target-conditional block:
//   target: {
//     macos: { source_files: [ "target_darwin.sun" ] }
//     linux: { source_files: [ "target_linux.sun" ] }
//   }
// Each inner block takes the same sections as the manifest itself and its
// entries only apply when compiling for that OS. The names are the
// _target_is vocabulary: "linux", "macos", "windows".
std::vector<ManifestTargetBlock> Parser::parseManifestTargets() {
  expectCurrentTokenKind(TokenKind::BRACE_OPEN, "expected '{' after 'target:'");
  getNextToken();  // eat '{'

  std::vector<ManifestTargetBlock> targets;

  while (curTok.kind == TokenKind::IDENTIFIER) {
    ManifestTargetBlock block;
    block.os = curTok.getIdentifier().value();
    if (!sun::support::isKnownTargetOs(block.os)) {
      parsingError("unknown target OS '" + block.os +
                   "' in manifest; expected 'linux', 'macos' or 'windows'");
    }
    getNextToken();  // eat OS name

    expectCurrentTokenKind(TokenKind::COLON,
                           "expected ':' after target OS name");
    getNextToken();  // eat ':'
    expectCurrentTokenKind(TokenKind::BRACE_OPEN,
                           "expected '{' after target OS name");
    getNextToken();  // eat '{'

    while (curTok.kind == TokenKind::IDENTIFIER) {
      auto section = curTok.getIdentifier().value();
      getNextToken();  // eat section name
      expectCurrentTokenKind(TokenKind::COLON,
                             "expected ':' after '" + section + "' in target");
      getNextToken();  // eat ':'

      if (section == "source_files") {
        block.suns = parseManifestSuns();
      } else if (section == "libraries") {
        block.moons = parseManifestMoons();
      } else if (section == "protos") {
        block.protos = parseManifestProtos();
      } else if (section == "archives") {
        block.archives = parseManifestArchives();
      } else if (section == "test_files") {
        block.testSuns = parseManifestSuns();
      } else {
        parsingError("unexpected identifier '" + section +
                     "' in target block; expected 'source_files', "
                     "'test_files', 'libraries', 'protos' or 'archives'");
      }

      if (curTok.kind == TokenKind::SEMI_COLON ||
          curTok.kind == TokenKind::COMMA) {
        getNextToken();
      }
    }

    expectCurrentTokenKind(TokenKind::BRACE_CLOSE,
                           "expected '}' at end of target block");
    getNextToken();  // eat '}'
    targets.push_back(std::move(block));

    if (curTok.kind == TokenKind::COMMA) {
      getNextToken();  // eat ','
    }
  }

  expectCurrentTokenKind(TokenKind::BRACE_CLOSE,
                         "expected '}' at end of 'target:' block");
  getNextToken();  // eat '}'
  return targets;
}

// Parse archives array: [ "vendor/libssl.a", ... ]
std::vector<ManifestArchiveDependency> Parser::parseManifestArchives() {
  expectCurrentTokenKind(TokenKind::BRACKET_OPEN,
                         "expected '[' after 'archives:'");
  getNextToken();  // eat '['

  std::vector<ManifestArchiveDependency> archives;

  while (curTok.kind != TokenKind::BRACKET_CLOSE) {
    ManifestArchiveDependency dep;
    if (curTok.kind == TokenKind::STRING) {
      dep.path = curTok.getString().value();
      getNextToken();
    } else if (curTok.kind == TokenKind::BRACE_OPEN) {
      getNextToken();
      std::set<std::string> fields;
      while (curTok.kind != TokenKind::BRACE_CLOSE) {
        expectCurrentTokenKind(TokenKind::IDENTIFIER, "expected archive field");
        const auto field = curTok.getIdentifier().value();
        if (!fields.insert(field).second) {
          parsingError("duplicate archive field '" + field + "'");
        }
        getNextToken();
        expectCurrentTokenKind(TokenKind::COLON,
                               "expected ':' after archive field");
        getNextToken();
        if (field == "path") {
          expectCurrentTokenKind(TokenKind::STRING,
                                 "expected archive field text");
          dep.path = curTok.getString().value();
          getNextToken();
        } else if (field == "cpu_features" || field == "runtime") {
          auto& values =
              field == "cpu_features" ? dep.cpuFeatures : dep.runtimeServices;
          expectCurrentTokenKind(TokenKind::BRACKET_OPEN,
                                 "expected requirement list");
          getNextToken();
          while (curTok.kind != TokenKind::BRACKET_CLOSE) {
            expectCurrentTokenKind(TokenKind::STRING,
                                   "expected requirement name");
            values.push_back(curTok.getString().value());
            getNextToken();
            if (curTok.kind == TokenKind::COMMA) {
              getNextToken();
            } else if (curTok.kind != TokenKind::BRACKET_CLOSE) {
              parsingError("expected ',' or ']' in requirements");
            }
          }
          getNextToken();
        } else {
          parsingError("unknown archive field '" + field + "'");
        }
        if (curTok.kind == TokenKind::COMMA) {
          getNextToken();
        } else if (curTok.kind != TokenKind::BRACE_CLOSE) {
          parsingError("expected ',' or '}' in archive declaration");
        }
      }
      getNextToken();
    } else {
      parsingError("expected archive path or declaration");
    }
    if (dep.path.empty()) {
      parsingError("archive declaration requires a path");
    }
    archives.push_back(std::move(dep));

    if (curTok.kind == TokenKind::COMMA) {
      getNextToken();  // eat ','
    } else if (curTok.kind != TokenKind::BRACKET_CLOSE) {
      parsingError("expected ',' or ']' in archives array");
    }
  }

  getNextToken();  // eat ']'
  return archives;
}

// Parse protos array: [ "schemas/telemetry.proto", ... ]
std::vector<ManifestProtoDependency> Parser::parseManifestProtos() {
  expectCurrentTokenKind(TokenKind::BRACKET_OPEN,
                         "expected '[' after 'protos:'");
  getNextToken();  // eat '['

  std::vector<ManifestProtoDependency> protos;

  while (curTok.kind != TokenKind::BRACKET_CLOSE) {
    expectCurrentTokenKind(TokenKind::STRING,
                           "expected string path in protos array");
    ManifestProtoDependency dep;
    dep.path = curTok.getString().value();
    getNextToken();  // eat string
    protos.push_back(std::move(dep));

    if (curTok.kind == TokenKind::COMMA) {
      getNextToken();  // eat ','
    } else if (curTok.kind != TokenKind::BRACKET_CLOSE) {
      parsingError("expected ',' or ']' in protos array");
    }
  }

  getNextToken();  // eat ']'
  return protos;
}

// Parse source_files array: [ "file.sun", { path: "other.sun", hash: "abc" } ]
std::vector<ManifestSunDependency> Parser::parseManifestSuns() {
  expectCurrentTokenKind(TokenKind::BRACKET_OPEN,
                         "expected '[' after 'source_files:'");
  getNextToken();  // eat '['

  std::vector<ManifestSunDependency> suns;

  while (curTok.kind != TokenKind::BRACKET_CLOSE) {
    ManifestSunDependency dep;

    if (curTok.kind == TokenKind::STRING) {
      // Simple string form: "path/to/file.sun"
      dep.path = curTok.getString().value();
      getNextToken();  // eat string
    } else if (curTok.kind == TokenKind::BRACE_OPEN) {
      // Struct form: { path: "...", hash: "..." }
      getNextToken();  // eat '{'

      while (curTok.kind == TokenKind::IDENTIFIER) {
        auto fieldName = curTok.getIdentifier().value();
        getNextToken();  // eat field name

        expectCurrentTokenKind(
            TokenKind::COLON,
            "expected ':' after field name in sun dependency");
        getNextToken();  // eat ':'

        expectCurrentTokenKind(
            TokenKind::STRING,
            "expected string value for field '" + fieldName + "'");
        auto value = curTok.getString().value();
        getNextToken();  // eat string

        if (fieldName == "path") {
          dep.path = value;
        } else if (fieldName == "hash") {
          dep.hash = value;
        } else {
          parsingError("unknown field '" + fieldName + "' in sun dependency");
        }

        if (curTok.kind == TokenKind::COMMA) {
          getNextToken();  // eat ','
        }
      }

      expectCurrentTokenKind(TokenKind::BRACE_CLOSE,
                             "expected '}' at end of sun dependency");
      getNextToken();  // eat '}'

      if (dep.path.empty()) {
        parsingError("sun dependency missing required 'path' field");
      }
    } else {
      parsingError("expected string or '{' in suns array");
    }

    suns.push_back(std::move(dep));

    if (curTok.kind == TokenKind::COMMA) {
      getNextToken();  // eat ','
    } else if (curTok.kind != TokenKind::BRACKET_CLOSE) {
      parsingError("expected ',' or ']' in suns array");
    }
  }

  getNextToken();  // eat ']'
  return suns;
}

// Parse libraries array: [ "lib.moon", { path: "x.moon", hash: "def", rename:
// "y" } ]. A struct entry requires a local path.
std::vector<ManifestMoonDependency> Parser::parseManifestMoons() {
  expectCurrentTokenKind(TokenKind::BRACKET_OPEN,
                         "expected '[' after 'libraries:'");
  getNextToken();  // eat '['

  std::vector<ManifestMoonDependency> moons;

  while (curTok.kind != TokenKind::BRACKET_CLOSE) {
    ManifestMoonDependency dep;

    if (curTok.kind == TokenKind::STRING) {
      // Simple string form: "path/to/lib.moon"
      dep.path = curTok.getString().value();
      getNextToken();  // eat string
    } else if (curTok.kind == TokenKind::BRACE_OPEN) {
      // Struct form: { path: "...", hash: "...", rename: "..." }
      getNextToken();  // eat '{'

      while (curTok.kind == TokenKind::IDENTIFIER) {
        auto fieldName = curTok.getIdentifier().value();
        getNextToken();  // eat field name

        expectCurrentTokenKind(
            TokenKind::COLON,
            "expected ':' after field name in moon dependency");
        getNextToken();  // eat ':'

        expectCurrentTokenKind(
            TokenKind::STRING,
            "expected string value for field '" + fieldName + "'");
        auto value = curTok.getString().value();
        getNextToken();  // eat string

        if (fieldName == "path") {
          dep.path = value;
        } else if (fieldName == "url") {
          parsingError(
              "manifest library URLs are no longer supported; move the URL and "
              "hash to sun-config.json dependencies and use a local .moon "
              "path");
        } else if (fieldName == "hash") {
          dep.hash = value;
        } else if (fieldName == "rename") {
          dep.rename = value;
        } else {
          parsingError("unknown field '" + fieldName + "' in moon dependency");
        }

        if (curTok.kind == TokenKind::COMMA) {
          getNextToken();  // eat ','
        }
      }

      expectCurrentTokenKind(TokenKind::BRACE_CLOSE,
                             "expected '}' at end of moon dependency");
      getNextToken();  // eat '}'

      if (!dep.path.empty() && dep.url.has_value()) {
        parsingError("moon dependency cannot have both 'path' and 'url'");
      }
      if (dep.path.empty() && !dep.url.has_value()) {
        parsingError("moon dependency requires a local 'path' field");
      }
    } else {
      parsingError("expected string or '{' in moons array");
    }

    moons.push_back(std::move(dep));

    if (curTok.kind == TokenKind::COMMA) {
      getNextToken();  // eat ','
    } else if (curTok.kind != TokenKind::BRACKET_CLOSE) {
      parsingError("expected ',' or ']' in moons array");
    }
  }

  getNextToken();  // eat ']'
  return moons;
}

// Parse declare statement:
// - Forward function declaration: declare function name(args) RetType;
// - Type declaration: declare [Alias =] Type<Args>;
unique_ptr<ExprAST> Parser::parseDeclareStatement() {
  SourceLocation declStart = captureStart();
  getNextToken();  // eat 'declare'

  // Check for forward function declaration: declare function name(args)
  // RetType;
  if (curTok.kind == TokenKind::FUNCTION) {
    if (!atItemLevel_) {
      parsingError(
          "function declarations are only allowed at module scope; move "
          "the declaration to module scope or use a lambda");
    }
    getNextToken();  // eat 'function'
    auto proto = parsePrototype();
    if (curTok.kind != TokenKind::SEMI_COLON) {
      parsingError("expected ';' after forward function declaration");
      return nullptr;
    }
    getNextToken();  // eat ';'
    // Return FunctionAST with no body (forward declaration)
    return finishNode(std::make_unique<FunctionAST>(std::move(proto), nullptr),
                      declStart);
  }

  std::optional<std::string> alias;

  // Check for alias: IDENTIFIER followed by '='
  if (curTok.kind == TokenKind::IDENTIFIER) {
    // Peek ahead to see if this is "Alias = Type" or just "Type"
    std::string name = curTok.getIdentifier().value();
    getNextToken();  // eat identifier

    if (curTok.kind == TokenKind::EQUAL) {
      // This is an alias declaration: declare Alias = Type;
      alias = name;
      getNextToken();  // eat '='
    } else {
      // Not an alias, this identifier is part of the type
      // We need to put back the identifier by handling it as a type
      // Create type annotation from the identifier we already consumed
      sun::ast::TypeAnnotation typeAnnot(name);

      // Check for generic type arguments: Type<Args>
      if (curTok.kind == TokenKind::LESS) {
        getNextToken();  // eat '<'
        while (true) {
          auto argType = parseTypeAnnotation();
          typeAnnot.typeArguments.push_back(
              std::make_unique<sun::ast::TypeAnnotation>(std::move(argType)));
          if (curTok.kind == TokenKind::COMMA) {
            getNextToken();  // eat ','
          } else {
            break;
          }
        }
        consumeGreater("expected '>' after type arguments");
      }

      expectCurrentTokenKind(TokenKind::SEMI_COLON,
                             "expected ';' after declare statement");
      getNextToken();  // eat ';'

      return finishNode(std::make_unique<sun::ast::DeclareTypeAST>(
                            std::move(typeAnnot), alias),
                        declStart);
    }
  } else {
    parsingError("expected 'function' or type name after 'declare'");
    return nullptr;
  }

  // Parse the type annotation
  auto typeAnnot = parseTypeAnnotation();

  expectCurrentTokenKind(TokenKind::SEMI_COLON,
                         "expected ';' after declare statement");
  getNextToken();  // eat ';'

  return finishNode(
      std::make_unique<sun::ast::DeclareTypeAST>(std::move(typeAnnot), alias),
      declStart);
}

// Parse module declaration: module Name { declarations... }
// Supports dotted names as shorthand for nested modules:
//   module std.io { } expands to module std { module io { } }
// Supports both 'module' (preferred) and 'namespace' (legacy) keywords
unique_ptr<ModuleAST> Parser::parseModuleDecl() {
  SourceLocation start = captureStart();
  getNextToken();  // eat 'module' or 'namespace'

  expectCurrentTokenKind(TokenKind::IDENTIFIER, "expected module name");

  /** A module-path component and its source position. */
  struct Segment {
    std::string name;
    SourceLocation location;
  };

  std::vector<Segment> segments;
  while (true) {
    SourceLocation location = captureStart();
    location.setEnd(curTok.end.line, curTok.end.column, curTok.end.offset);
    segments.push_back({curTok.getIdentifier().value(), std::move(location)});
    getNextToken();  // eat identifier
    if (curTok.kind != TokenKind::DOT) {
      break;
    }
    getNextToken();  // eat '.'
    expectCurrentTokenKind(TokenKind::IDENTIFIER,
                           "expected identifier after '.' in module name");
  }

  expectCurrentTokenKind(TokenKind::BRACE_OPEN,
                         "expected '{' after module name");

  auto body = parseBlock(BlockKind::Module, /*itemLevel=*/true);
  if (!body) {
    return nullptr;
  }

  // Wrap the body from the last path segment to the first.
  std::unique_ptr<ModuleAST> result;
  for (auto it = segments.rbegin(); it != segments.rend(); ++it) {
    if (result) {
      std::vector<std::unique_ptr<ExprAST>> statements;
      statements.push_back(std::move(result));
      body = std::make_unique<BlockExprAST>(std::move(statements),
                                            BlockKind::Module);
    }
    result = finishNode(
        std::make_unique<ModuleAST>(std::move(it->name), std::move(body)),
        start);
    result->setNameLocation(std::move(it->location));
  }

  return result;
}

// Parse using statement with dot-based syntax:
//   using std;           -> import all from std
//   using std.Vec;       -> import specific symbol Vec from std
unique_ptr<UsingAST> Parser::parseUsingStatement() {
  SourceLocation start = captureStart();
  getNextToken();  // eat 'using'

  std::vector<std::string> namespacePath;
  std::string target;

  expectCurrentTokenKind(TokenKind::IDENTIFIER,
                         "expected identifier after 'using'");

  // Parse first identifier (module name)
  std::string firstName = curTok.getIdentifier().value();
  getNextToken();  // eat identifier

  // Check what follows: ';' or '.'
  if (curTok.kind == TokenKind::SEMI_COLON) {
    // Simple form: "using std;" means import all from std
    namespacePath.push_back(std::move(firstName));
    target = "*";
    getNextToken();  // eat ';'
    return finishNode(
        std::make_unique<UsingAST>(std::move(namespacePath), std::move(target)),
        start);
  }

  // Dot-based path: using std.Vec; or using std.nested.Vec;
  if (curTok.kind == TokenKind::DOT) {
    namespacePath.push_back(std::move(firstName));

    while (curTok.kind == TokenKind::DOT) {
      getNextToken();  // eat '.'

      if (curTok.kind == TokenKind::IDENTIFIER) {
        std::string part = curTok.getIdentifier().value();
        getNextToken();  // eat identifier

        if (curTok.kind == TokenKind::DOT) {
          // More path components: std.nested.deeper
          namespacePath.push_back(std::move(part));
        } else {
          // Final target: "using std.Vec;"
          target = std::move(part);
          break;
        }
      } else {
        parsingError("expected identifier after '.' in using statement");
        return nullptr;
      }
    }
  } else {
    parsingError("expected '.' or ';' after module name in using statement");
    return nullptr;
  }

  if (curTok.kind != TokenKind::SEMI_COLON) {
    parsingError("expected ';' after using statement");
    return nullptr;
  }
  getNextToken();  // eat ';'

  return finishNode(
      std::make_unique<UsingAST>(std::move(namespacePath), std::move(target)),
      start);
}

// Parse a qualified name (Module.name) or simple identifier
unique_ptr<ExprAST> Parser::parseQualifiedOrSimpleName() {
  if (curTok.kind != TokenKind::IDENTIFIER) {
    return nullptr;
  }

  SourceLocation start = captureStart();
  std::string firstName = curTok.getIdentifier().value();
  getNextToken();  // eat first identifier

  // Check if it's a qualified name (dot-based)
  if (curTok.kind == TokenKind::DOT) {
    std::vector<std::string> parts;
    parts.push_back(std::move(firstName));

    while (curTok.kind == TokenKind::DOT) {
      getNextToken();  // eat '.'

      expectCurrentTokenKind(TokenKind::IDENTIFIER,
                             "expected identifier after '.'");

      parts.push_back(curTok.getIdentifier().value());
      getNextToken();  // eat identifier
    }

    return finishNode(
        std::make_unique<sun::ast::QualifiedNameAST>(std::move(parts)), start);
  }

  // Simple identifier - return as variable reference
  return finishNode(
      std::make_unique<VariableReferenceAST>(std::move(firstName)), start);
}

std::unique_ptr<sun::moon_bundling::MoonReader> Parser::openMoonImport(
    const sun::moon_bundling::MoonImport& moonImport) {
  const std::string& moonPath = moonImport.path;
  auto resolveOne = [&](const std::string& path) -> std::filesystem::path {
    if (std::filesystem::path(path).is_absolute()) {
      return std::filesystem::exists(path) ? std::filesystem::path(path)
                                           : std::filesystem::path();
    }
    // Check SUN_PATH directories
    std::filesystem::path resolved = sun::support::SunPath::resolve(path);
    // Check system-wide installation paths (exe-relative, Debian, Homebrew)
    if (resolved.empty()) {
      resolved = sun::support::SunPath::resolveInstalledBundle(
          path, sun::moon_bundling::LibraryCache::instance().getTargetTriple());
    }
    // Fall back to resolving relative to current file's directory
    if (resolved.empty()) {
      auto local = std::filesystem::path(baseDir) / path;
      if (std::filesystem::exists(local)) {
        resolved = local;
      }
    }
    return resolved;
  };

  // Explicit paths retain their meaning; installed bare names prefer the
  // target.
  std::filesystem::path resolved = resolveOne(moonPath);

  if (resolved.empty() || !std::filesystem::exists(resolved)) {
    logAndThrowError("Could not find moon file: " + moonPath);
    return nullptr;
  }
  resolved = std::filesystem::canonical(resolved);
  std::string resolvedStr = resolved.string();

  // Open the moon bundle
  PARSER_TIMER_START(open_moon);
  auto reader = sun::moon_bundling::MoonReader::open(resolved);
  if (!reader) {
    logAndThrowError("Failed to open moon: " + resolvedStr);
    return nullptr;
  }
  PARSER_TIMER_END(open_moon);
  return reader;
}

std::unique_ptr<MoonScopeAST> Parser::collectMoonImport(
    const sun::moon_bundling::MoonImport& moonImport,
    sun::moon_bundling::MoonReader& snapshot,
    const std::string& declarationBundle) {
  auto* reader = &snapshot;
  const auto resolved = reader->getPath();
  const auto resolvedStr = resolved.string();
  std::string contentHash;

  // Process each module in the bundle, grouping by module name
  // to consolidate stubs and detect name collisions
  PARSER_TIMER_START(process_modules);

  // Map module_name -> list of stubs (empty key = global scope).
  // Ordered, so a module is always emitted before the modules nested inside
  // it ("std" sorts before "std.io"). The declaration pre-pass registers a
  // module's types as it reaches it, so a nested module's class shape can
  // only name a generic from its parent if the parent came first.
  std::map<std::string, std::vector<std::unique_ptr<ExprAST>>> moduleStubs;
  // Track defined symbols per module for collision detection
  std::unordered_map<std::string, std::unordered_set<std::string>>
      moduleSymbols;
  // Visibility per (effective) dotted module name, from the bundle metadata
  std::unordered_map<std::string, Visibility> moduleVisibility;

  // Track the primary module name (first non-empty module found)
  std::string primaryModuleName;
  std::map<std::string, std::string> originalModules;
  std::map<std::string, std::string> moduleKeys;
  std::vector<sun::semantic_analysis::LibraryDeclarationRecord>
      declarationRecords;
  std::vector<sun::ast::MoonScopeAST::DeclarationRequirement> requirements;
  // A serialized tree repeats the same source identities on many nodes.
  // Resolve each file once per import instead of locking the global map per
  // node.
  std::unordered_map<sun::support::SourceFileId, sun::support::SourceFileId>
      importedSourceFiles;

  for (const auto& moduleKey : reader->listModules()) {
    // Record for linking
    bool alreadyRecorded = false;
    for (const auto& key : *precompiledImports) {
      if (key == moduleKey) {
        alreadyRecorded = true;
        break;
      }
    }
    if (!alreadyRecorded) {
      precompiledImports->push_back(moduleKey);
    }

    // Get metadata for this module
    const auto* metadata = reader->getMetadata(moduleKey);
    if (!metadata || metadata->content_hash() != declarationBundle) {
      continue;
    }

    for (const auto& record : metadata->declarations()) {
      declarationRecords.push_back({record.persistent_id(),
                                    static_cast<uint32_t>(record.kind()),
                                    record.name(), record.owner(),
                                    record.module(), metadata->content_hash()});
    }
    {
      std::istringstream path(metadata->module_name());
      std::string part, prefix;
      size_t index = 0;
      while (std::getline(path, part, '.')) {
        if (!prefix.empty()) {
          prefix += ".";
        }
        prefix += part;
        if (index < static_cast<size_t>(metadata->module_declarations_size())) {
          moduleKeys[prefix] = metadata->module_declarations(index++);
        }
      }
    }

    // Capture content hash from first module (all share the same hash)
    if (contentHash.empty()) {
      contentHash = sun::moon_bundling::getSymbolPrefix(*metadata);
    }

    // Track primary module name
    if (primaryModuleName.empty() && !metadata->module_name().empty()) {
      primaryModuleName = metadata->module_name();
    }

    // Create stubs into a temporary vector. The module's `using`
    // declarations come first so the stubs' field/parameter types resolve
    // the same names their source did (e.g. Vec<u8> from stdlib.moon).
    std::vector<std::unique_ptr<ExprAST>> stubs;
    sun::serialization::visitDeclarationKeys(
        *metadata, [&](const auto& key, auto expectedKind, const auto& name) {
          requirements.push_back({key, name, expectedKind});
        });
    auto scopedMetadata = *metadata;
    sun::serialization::remapSourceFiles(
        scopedMetadata, [&](sun::support::SourceFileId id) {
          auto [it, inserted] = importedSourceFiles.try_emplace(id, 0);
          if (inserted) {
            it->second =
                sun::serialization::loadedSourceFileId(contentHash, id);
          }
          return it->second;
        });
    sun::serialization::ASTDeserializer importDeserializer;
    for (const auto& u : scopedMetadata.using_declarations()) {
      auto usingStub = importDeserializer.deserialize(u);
      usingStub->setPrecompiled(true);
      stubs.push_back(std::move(usingStub));
    }
    if (scopedMetadata.source_path().empty()) {
      scopedMetadata.set_source_path(resolvedStr);
    }
    createModuleStubs(scopedMetadata, stubs);

    // Get the original module name and apply remapping if configured
    std::string modName = metadata->module_name();
    std::string effectiveName = moonImport.getAliasedModule(modName);
    originalModules[effectiveName] = modName;
    if (!effectiveName.empty()) {
      auto& vis = moduleVisibility[effectiveName];
      if (metadata->visibility() == sun::proto::ast::PUBLIC) {
        vis = Visibility::Public;
      }
      // Ensure the entry exists even for a module with no stubs
      (void)moduleStubs[effectiveName];
    }

    // Check for name collisions within this moon
    auto& symbols = moduleSymbols[effectiveName];
    for (auto& stub : stubs) {
      std::string symbolName;
      if (auto* cls = dynamic_cast<ClassDefinitionAST*>(stub.get())) {
        symbolName = cls->getName();
      } else if (auto* iface =
                     dynamic_cast<InterfaceDefinitionAST*>(stub.get())) {
        symbolName = iface->getName();
      } else if (auto* func = dynamic_cast<FunctionAST*>(stub.get())) {
        // Use function name + param type annotations to allow overloads
        symbolName = func->getProto().getName();
        if (!func->getProto().getArgs().empty()) {
          symbolName += "(";
          for (size_t i = 0; i < func->getProto().getArgs().size(); ++i) {
            if (i > 0) {
              symbolName += ",";
            }
            symbolName += func->getProto().getArgs()[i].second.toString();
          }
          symbolName += ")";
        }
      }
      if (!symbolName.empty()) {
        if (!symbols.insert(symbolName).second) {
          logAndThrowError("Name collision in moon module '" + effectiveName +
                           "': duplicate symbol '" + symbolName + "'");
        }
      }
      moduleStubs[effectiveName].push_back(std::move(stub));
    }
  }

  // Visibility of a dotted prefix: its own entry if the bundle recorded one,
  // else public when any module below it is public (the prefix was only an
  // unrecorded shell around a public module)
  auto visibilityOf = [&](const std::string& dotted) {
    auto it = moduleVisibility.find(dotted);
    if (it != moduleVisibility.end()) {
      return it->second;
    }
    for (const auto& [name, vis] : moduleVisibility) {
      if (vis == Visibility::Public && name.size() > dotted.size() &&
          name.compare(0, dotted.size(), dotted) == 0 &&
          name[dotted.size()] == '.') {
        return Visibility::Public;
      }
    }
    return Visibility::Private;
  };

  // Build consolidated ModuleAST nodes (one per unique module name)
  std::vector<std::unique_ptr<ExprAST>> allModuleASTs;
  for (auto& [modName, stubs] : moduleStubs) {
    if (stubs.empty()) {
      continue;
    }
    if (!modName.empty()) {
      // A dotted name ("a.b") becomes nested modules, innermost first
      std::vector<std::string> segs;
      {
        std::stringstream ss(modName);
        std::string seg;
        while (std::getline(ss, seg, '.')) {
          segs.push_back(seg);
        }
      }
      auto nsBody =
          std::make_unique<BlockExprAST>(std::move(stubs), BlockKind::Module);
      std::unique_ptr<ExprAST> current;
      for (size_t i = segs.size(); i-- > 0;) {
        std::unique_ptr<BlockExprAST> body;
        if (current) {
          std::vector<std::unique_ptr<ExprAST>> one;
          one.push_back(std::move(current));
          body =
              std::make_unique<BlockExprAST>(std::move(one), BlockKind::Module);
        } else {
          body = std::move(nsBody);
        }
        auto nsAST = std::make_unique<ModuleAST>(segs[i], std::move(body));
        nsAST->setPrecompiled(true);
        std::string prefix;
        for (size_t k = 0; k <= i; ++k) {
          prefix += (k ? "." : "") + segs[k];
        }
        if (auto originalModule = originalModules.find(prefix);
            originalModule != originalModules.end()) {
          std::vector<std::string> path{contentHash};
          std::istringstream original(originalModule->second);
          std::string part;
          while (std::getline(original, part, '.')) {
            path.push_back(part);
          }
          auto name = path.back();
          path.pop_back();
          nsAST->setImportedName(QualifiedName(path, name));
          if (auto key = moduleKeys.find(originalModule->second);
              key != moduleKeys.end()) {
            nsAST->sourceDeclaration().imported =
                sun::semantic_analysis::LibraryDeclarationIdentity{key->second};
          }
        }
        nsAST->setVisibility(visibilityOf(prefix));
        current = std::move(nsAST);
      }
      allModuleASTs.push_back(std::move(current));
    } else {
      for (auto& ast : stubs) {
        allModuleASTs.push_back(std::move(ast));
      }
    }
  }
  PARSER_TIMER_END(process_modules);

  // Determine the alias if provided (from moduleRemap)
  std::optional<std::string> alias;
  if (moonImport.hasRemap() && !primaryModuleName.empty()) {
    std::string remapped = moonImport.getAliasedModule(primaryModuleName);
    if (remapped != primaryModuleName) {
      alias = remapped;
    }
  }

  // Wrap everything in a MoonScopeAST
  auto body = std::make_unique<BlockExprAST>(std::move(allModuleASTs),
                                             BlockKind::Module);
  auto result = std::make_unique<MoonScopeAST>(
      contentHash, primaryModuleName, alias, resolvedStr, std::move(body));
  result->requiredDeclarations = std::move(requirements);
  result->importedDeclarations = std::move(declarationRecords);
  return result;
}

// Create AST stubs from protobuf module metadata
// Uses ASTDeserializer to convert proto nodes to AST
void Parser::createModuleStubs(
    const sun::moon::ModuleMetadata& metadata,
    std::vector<std::unique_ptr<ExprAST>>& collectedAST) {
  // Use ASTDeserializer to convert proto nodes. Positions inside the bundle
  // carry no file of their own; they all belong to the module's source file
  sun::serialization::ASTDeserializer deserializer(
      {.import_declarations = true,
       .default_file_path = metadata.source_path()});

  // Build the scope path for qualified names:
  // Content hash ensures symbol isolation between library versions
  std::string contentHash = sun::moon_bundling::getSymbolPrefix(metadata);
  std::vector<std::string> scopePath;
  if (!contentHash.empty()) {
    scopePath.push_back(contentHash);
  }
  if (!metadata.module_name().empty()) {
    // Nested modules are exported under their dotted path
    std::stringstream ss(metadata.module_name());
    std::string seg;
    while (std::getline(ss, seg, '.')) {
      scopePath.push_back(seg);
    }
  }

  // Collect AST stubs for this module - may be wrapped in a namespace
  std::vector<std::unique_ptr<ExprAST>> moduleAST;

  // Create AST stubs from metadata
  // IMPORTANT: Process interfaces FIRST (before classes that implement them)
  for (int i = 0; i < metadata.interfaces_size(); ++i) {
    sun::proto::ast::ASTNode node;
    *node.mutable_interface_def() = metadata.interfaces(i);
    node.set_source_file_id(node.interface_def().source_file_id());
    if (node.interface_def().has_location()) {
      *node.mutable_location() = node.interface_def().location();
    }

    auto ast = deserializer.deserialize(node);
    if (ast) {
      if (auto* ifaceDef = dynamic_cast<InterfaceDefinitionAST*>(ast.get())) {
        ifaceDef->setPrecompiled(true);
        ifaceDef->setImportedName(
            QualifiedName(scopePath, ifaceDef->getName()));
      }
      moduleAST.push_back(std::move(ast));
    }
  }

  // Classes (after interfaces so interface lookups work)
  for (int i = 0; i < metadata.classes_size(); ++i) {
    sun::proto::ast::ASTNode node;
    *node.mutable_class_def() = metadata.classes(i);
    node.set_source_file_id(node.class_def().source_file_id());
    if (node.class_def().has_location()) {
      *node.mutable_location() = node.class_def().location();
    }

    auto ast = deserializer.deserialize(node);
    if (ast) {
      if (auto* classDef = dynamic_cast<ClassDefinitionAST*>(ast.get())) {
        classDef->setPrecompiled(true);
        classDef->setImportedName(
            QualifiedName(scopePath, classDef->getName()));
      }
      moduleAST.push_back(std::move(ast));
    }
  }

  // Module-level variables. The stub carries the type but no initializer —
  // the storage lives in the bundle's bitcode and is linked in.
  for (int i = 0; i < metadata.globals_size(); ++i) {
    // The bundle builder refuses a global outside any module, C extern
    // globals included, so a bundle that carries one was not produced by a
    // valid build.
    if (metadata.module_name().empty()) {
      logAndThrowError("moon bundle '" + metadata.source_path() +
                       "' declares global '" + metadata.globals(i).name() +
                       "' outside any module; a bundle's globals must be "
                       "declared inside a module. Rebuild the bundle.");
    }
    sun::proto::ast::ASTNode node;
    *node.mutable_variable_creation() = metadata.globals(i);
    node.set_source_file_id(node.variable_creation().source_file_id());

    auto ast = deserializer.deserialize(node);
    if (ast) {
      if (auto* varDef = dynamic_cast<VariableCreationAST*>(ast.get())) {
        varDef->setPrecompiled(true);
        varDef->setImportedName(QualifiedName(scopePath, varDef->getName()));
      }
      moduleAST.push_back(std::move(ast));
    }
  }

  // Enums (before functions, whose signatures may use enum types; after
  // classes, which enum payload types may reference)
  for (int i = 0; i < metadata.enums_size(); ++i) {
    sun::proto::ast::ASTNode node;
    *node.mutable_enum_def() = metadata.enums(i);
    node.set_source_file_id(node.enum_def().source_file_id());
    if (node.enum_def().has_location()) {
      *node.mutable_location() = node.enum_def().location();
    }

    auto ast = deserializer.deserialize(node);
    if (ast) {
      static_cast<EnumDefinitionAST&>(*ast).setImportedName(
          QualifiedName(scopePath, metadata.enums(i).name()));
      moduleAST.push_back(std::move(ast));
    }
  }

  // Functions
  for (int i = 0; i < metadata.functions_size(); ++i) {
    sun::proto::ast::ASTNode node;
    *node.mutable_function_def() = metadata.functions(i);
    node.set_source_file_id(node.function_def().source_file_id());
    if (node.function_def().has_location()) {
      *node.mutable_location() = node.function_def().location();
    }

    auto ast = deserializer.deserialize(node);
    if (ast) {
      if (auto* funcAST = dynamic_cast<FunctionAST*>(ast.get())) {
        funcAST->setPrecompiled(true);
        funcAST->getProtoMut().setImportedName(
            QualifiedName(scopePath, funcAST->getProto().getName()));
      }
      moduleAST.push_back(std::move(ast));
    }
  }

  for (const auto& assertion : metadata.c_binding_assertions()) {
    auto ast = deserializer.deserialize(assertion);
    if (ast) {
      moduleAST.push_back(std::move(ast));
    }
  }

  // Add all stubs directly (consolidation and wrapping is done by the caller)
  for (auto& ast : moduleAST) {
    collectedAST.push_back(std::move(ast));
  }
}

// In parser.cpp (implementation)
std::unique_ptr<BlockExprAST> Parser::parseString(const std::string& source) {
  sourceFileId_ = sun::support::nextSourceFileId();
  std::istringstream ss(source);
  lexer.resetInput(ss);  // point the lexer at a new stream; keeps the buffer
                         // and position reset without touching the shared DFA
  lexer.setEmitComments(collectComments_);
  comments_.clear();  // don't carry state across inputs
  tokenStack.clear();
  prevTok_ = Token::eof({0, 0, 0});
  getNextToken();  // Prime the first token
  return parseProgram();
}

// Parse class definition: class ClassName implements Interface1, Interface2 {
// fields and methods }
unique_ptr<ClassDefinitionAST> Parser::parseClassDefinition() {
  SourceLocation start = captureStart();
  const bool exception = curTok.kind == TokenKind::EXCEPTION;
  const bool packed = curTok.kind == TokenKind::PACKED_CLASS;
  getNextToken();  // eat 'class' or 'packed_class'

  if (curTok.kind != TokenKind::IDENTIFIER) {
    throwIdentifierError(packed ? "expected class name after 'packed_class'"
                                : "expected class name after 'class'");
    return nullptr;
  }

  std::string className = curTok.getIdentifier().value();
  getNextToken();  // eat class name

  // Parse optional type parameters: class Name<'a, T, ...>
  std::vector<sun::ast::LifetimeParameter> lifetimeParameters;
  std::vector<sun::ast::TypeParameter> typeParameters =
      parseTypeParameterList(&lifetimeParameters);

  std::optional<sun::ast::TypeAnnotation> exceptionParent;
  if (exception && curTok.kind == TokenKind::EXTENDS) {
    getNextToken();
    exceptionParent = parseTypeAnnotation();
  }
  if (exception && (!typeParameters.empty() || !lifetimeParameters.empty())) {
    parsingError("exception declarations cannot have generics or lifetimes");
  }
  // Parse optional implements clause
  std::vector<sun::ast::ImplementedInterfaceAST> implementedInterfaces;
  if (curTok.kind == TokenKind::IMPLEMENTS) {
    getNextToken();  // eat 'implements'

    // Parse comma-separated list of interface names with optional type args
    while (curTok.kind == TokenKind::IDENTIFIER) {
      sun::ast::ImplementedInterfaceAST iface;
      iface.location = captureStart();
      iface.name = curTok.getIdentifier().value();
      getNextToken();  // eat interface name
      parseQualifiedNameTail(iface.name);

      // Parse optional type arguments: IIterator<T>
      if (curTok.kind == TokenKind::LESS) {
        getNextToken();  // eat '<'

        // Parse first type argument
        iface.typeArguments.push_back(parseTypeAnnotation());

        // Parse remaining type arguments
        while (curTok.kind == TokenKind::COMMA) {
          getNextToken();  // eat ','
          iface.typeArguments.push_back(parseTypeAnnotation());
        }

        consumeGreater("expected '>' after interface type arguments");
      }

      iface.location->setEnd(prevTok_.end.line, prevTok_.end.column,
                             prevTok_.end.offset);
      implementedInterfaces.push_back(std::move(iface));

      if (curTok.kind == TokenKind::COMMA) {
        getNextToken();  // eat ','
      } else {
        break;
      }
    }

    if (implementedInterfaces.empty()) {
      throwIdentifierError("expected interface name after 'implements'");
      return nullptr;
    }
  }

  expectCurrentTokenKind(TokenKind::BRACE_OPEN,
                         "expected '{' after class name");
  getNextToken();  // eat '{'

  std::vector<sun::ast::ClassFieldDecl> fields;
  std::vector<ClassMethodDecl> methods;

  uint64_t alignment = 0;
  // Parse class body (fields and methods)
  while (curTok.kind != TokenKind::BRACE_CLOSE &&
         curTok.kind != TokenKind::TOK_EOF) {
    if (curTok.kind == TokenKind::IDENTIFIER &&
        curTok.getIdentifier() == "alignment") {
      if (packed) {
        parsingError("packed_class cannot declare alignment");
      }
      if (alignment) {
        parsingError("class alignment may only be declared once");
      }
      getNextToken();
      expectCurrentTokenKind(TokenKind::COLON, "expected ':' after alignment");
      getNextToken();
      expectCurrentTokenKind(
          TokenKind::INTEGER,
          "alignment requires a positive power-of-two integer literal");
      alignment = curTok.getInteger().value();
      if (!alignment || (alignment & (alignment - 1)) || alignment > 65536) {
        parsingError(
            "alignment must be a power of two between 1 and 65536 bytes");
      }
      getNextToken();
      continue;
    }
    SourceLocation memberStart = captureStart();
    Visibility memberVis =
        parsePublic() ? Visibility::Public : Visibility::Private;
    bool isConstMethod = parseConstModifier();
    bool isUnsafeMethod = curTok.kind == TokenKind::UNSAFE;
    if (isUnsafeMethod) {
      getNextToken();
      if (!atMethodKeyword() && !(curTok.kind == TokenKind::IDENTIFIER &&
                                  curTok.getIdentifier() == "init")) {
        parsingError("'unsafe' must precede 'method' or 'init'");
      }
    }
    if (curTok.kind == TokenKind::VAR) {
      if (isConstMethod) {
        parsingError(
            "'const' is not allowed on fields; only methods can be declared "
            "'const function'");
      }
      // Parse field declaration: var name: type;
      getNextToken();  // eat 'var'

      expectCurrentTokenKind(TokenKind::IDENTIFIER,
                             "expected field name in class definition");

      SourceLocation fieldLoc = captureStart();  // Location before eating token
      fieldLoc.setEnd(curTok.end.line, curTok.end.column, curTok.end.offset);
      std::string fieldName = curTok.getIdentifier().value();
      getNextToken();  // eat field name

      if (curTok.kind != TokenKind::COLON) {
        parsingError(
            "expected ':' after field name (type annotation required)");
        return nullptr;
      }
      getNextToken();  // eat ':'

      sun::ast::TypeAnnotation fieldType = parseTypeAnnotation();
      std::unique_ptr<ExprAST> initializer;
      if (curTok.kind == TokenKind::EQUAL) {
        getNextToken();
        initializer = curTok.kind == TokenKind::BRACE_OPEN
                          /** Consumes tokens for a field initializer list and
                             builds its syntax-tree representation. */
                          ? parseStructLiteral()
                          : parseExpression();
        if (!initializer) {
          parsingError("field initialization expression expected");
        }
      }

      if (curTok.kind != TokenKind::SEMI_COLON) {
        parsingError("expected ';' after field declaration");
        return nullptr;
      }
      getNextToken();  // eat ';'

      fields.push_back({std::move(fieldName),
                        std::move(fieldType),
                        fieldLoc,
                        memberVis,
                        {},
                        std::move(initializer)});
    } else if (curTok.kind == TokenKind::IDENTIFIER &&
               (curTok.getIdentifier() == "init" ||
                curTok.getIdentifier() == "deinit")) {
      // Constructor or destructor: init(args) { } / deinit() { }
      std::string name = curTok.getIdentifier().value();
      if (memberVis == Visibility::Public) {
        parsingError("'" + name +
                     "' is always public; remove the 'public' keyword");
      }
      if (isConstMethod) {
        parsingError("'" + name + "' cannot be a const method");
      }

      auto func = parseLifecycleMethod();
      if (!func) {
        return nullptr;
      }
      func->getProtoMut().setUnsafeMethod(isUnsafeMethod);

      ClassMethodDecl method;
      method.isConstructor = (name == "init");
      method.function = std::move(func);
      method.isConst = false;
      methods.push_back(std::move(method));

      // Skip optional semicolons after methods
      while (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();
      }
    } else if (atMethodKeyword()) {
      // Parse method declaration
      auto func = parseFunction(/*isClassMethod=*/true);
      if (!func) {
        return nullptr;
      }
      func->setVisibility(memberVis);
      if (memberVis == Visibility::Public || isConstMethod || isUnsafeMethod) {
        extendSpanStart(*func, memberStart);
      }

      func->getProtoMut().setConstMethod(isConstMethod);
      func->getProtoMut().setUnsafeMethod(isUnsafeMethod);

      ClassMethodDecl method;
      method.function = std::move(func);
      method.isConstructor = false;
      method.isConst = isConstMethod;
      methods.push_back(std::move(method));

      // Skip optional semicolons after methods
      while (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();
      }
    } else if (curTok.kind == TokenKind::FUNCTION) {
      parsingError("a class method is declared with 'method', not 'function'");
      return nullptr;
    } else if (curTok.kind == TokenKind::TEST_FUNCTION) {
      parsingError(
          "tests are not allowed inside classes; declare the test at module "
          "scope (module privacy already lets it reach this class)");
      return nullptr;
    } else {
      parsingError(
          "expected 'var' (field), 'method', 'init' or 'deinit' in class body");
      return nullptr;
    }
  }

  expectCurrentTokenKind(TokenKind::BRACE_CLOSE,
                         "expected '}' at end of class definition");
  getNextToken();  // eat '}'

  auto classDef = std::make_unique<ClassDefinitionAST>(
      std::move(className), std::move(typeParameters),
      std::move(implementedInterfaces), std::move(fields), std::move(methods));
  classDef->setException(exception);
  classDef->setExceptionParent(std::move(exceptionParent));
  if (exception) {
    if (alignment) {
      parsingError("exception declarations cannot override payload alignment");
    }
    for (const auto& method : classDef->getMethods()) {
      if (method.function->getProto().getName() == "deinit") {
        parsingError("exception payloads cannot declare a destructor");
      }
    }
    for (auto& field : classDef->getMutableFields()) {
      field.visibility = Visibility::Public;
    }
  }
  classDef->setAlignment(alignment);
  classDef->setLifetimeParameters(std::move(lifetimeParameters));
  return finishNode(std::move(classDef), start);
}

// Parse interface definition: interface InterfaceName<T, U> { fields and
// methods } Methods can have optional default implementations
unique_ptr<InterfaceDefinitionAST> Parser::parseInterfaceDefinition() {
  SourceLocation start = captureStart();
  getNextToken();  // eat 'interface'

  expectCurrentTokenKind(TokenKind::IDENTIFIER,
                         "expected interface name after 'interface'");

  std::string interfaceName = curTok.getIdentifier().value();
  getNextToken();  // eat interface name

  // Parse optional type parameters: interface Name<'a, T, ...>
  std::vector<sun::ast::LifetimeParameter> lifetimeParameters;
  std::vector<sun::ast::TypeParameter> typeParameters =
      parseTypeParameterList(&lifetimeParameters);

  std::optional<sun::ast::TypeAnnotation> parent;
  if (curTok.kind == TokenKind::EXTENDS) {
    getNextToken();
    parent = parseTypeAnnotation();
    if (curTok.kind == TokenKind::COMMA) {
      parsingError("An interface can extend only one parent");
    }
  }
  if (curTok.kind != TokenKind::BRACE_OPEN) {
    parsingError("expected '{' after interface name or parent");
    return nullptr;
  }
  getNextToken();  // eat '{'

  std::vector<sun::ast::InterfaceFieldDecl> fields;
  std::vector<sun::ast::InterfaceMethodDecl> methods;

  // Parse interface body (fields and methods)
  while (curTok.kind != TokenKind::BRACE_CLOSE &&
         curTok.kind != TokenKind::TOK_EOF) {
    SourceLocation memberStart = captureStart();
    Visibility memberVis =
        parsePublic() ? Visibility::Public : Visibility::Private;
    bool isConstMethod = parseConstModifier();
    bool isUnsafeMethod = curTok.kind == TokenKind::UNSAFE;
    if (isUnsafeMethod) {
      getNextToken();
      if (!atMethodKeyword()) {
        parsingError("'unsafe' must precede 'method'");
      }
    }
    if (curTok.kind == TokenKind::VAR) {
      if (isConstMethod) {
        parsingError(
            "'const' is not allowed on fields; only methods can be declared "
            "'const function'");
      }
      // Parse field declaration: var name: type;
      getNextToken();  // eat 'var'

      if (curTok.kind != TokenKind::IDENTIFIER) {
        throwIdentifierError("expected field name in interface definition");
        return nullptr;
      }

      SourceLocation fieldLoc = captureStart();  // Location before eating token
      fieldLoc.setEnd(curTok.end.line, curTok.end.column, curTok.end.offset);
      std::string fieldName = curTok.getIdentifier().value();
      getNextToken();  // eat field name

      if (curTok.kind != TokenKind::COLON) {
        parsingError(
            "expected ':' after field name (type annotation required)");
        return nullptr;
      }
      getNextToken();  // eat ':'

      sun::ast::TypeAnnotation fieldType = parseTypeAnnotation();

      if (curTok.kind != TokenKind::SEMI_COLON) {
        parsingError("expected ';' after field declaration");
        return nullptr;
      }
      getNextToken();  // eat ';'

      fields.push_back(
          {std::move(fieldName), std::move(fieldType), fieldLoc, memberVis});
    } else if (atMethodKeyword()) {
      // Parse method declaration (may have default implementation)
      // Interface methods can be:
      // 1. Just a signature: method name(args) returnType;
      // 2. Full method with default impl: method name(args) returnType { body }

      SourceLocation methodStart = captureStart();
      getNextToken();  // eat 'method'

      // Allow both regular identifiers and intrinsic identifiers
      if (curTok.kind != TokenKind::IDENTIFIER &&
          curTok.kind != TokenKind::INTRINSIC_IDENTIFIER) {
        throwIdentifierError("Expected method name in interface");
        return nullptr;
      }

      std::string funcName = curTok.getIdentifier().value();

      // Constructors and destructors belong to classes; an interface method
      // may not take their names.
      if (funcName == "init" || funcName == "deinit") {
        parsingError("'" + funcName +
                     "' cannot be an interface method; it is reserved for a "
                     "class's " +
                     (funcName == "init" ? std::string("constructor")
                                         : std::string("destructor")));
      }
      getNextToken();  // eat method name

      // Parse optional type parameters: method name<'a, T>(...)
      std::vector<sun::ast::LifetimeParameter> lifetimeParameters;
      std::vector<sun::ast::TypeParameter> typeParameters =
          parseTypeParameterList(&lifetimeParameters);

      expectCurrentTokenKind(TokenKind::PAREN_OPEN,
                             "Expected '(' in method declaration");

      std::vector<std::pair<std::string, sun::ast::TypeAnnotation>> args;
      std::optional<VariadicParam> variadicParam;
      getNextToken();  // eat '('

      if (curTok.kind != TokenKind::PAREN_CLOSE) {
        while (curTok.kind == TokenKind::IDENTIFIER) {
          std::string argName = curTok.getIdentifier().value();
          getNextToken();  // eat identifier

          // A value pack ends the list: args... or args...: _params_of<T>
          if (curTok.kind == TokenKind::ELLIPSIS) {
            variadicParam = parseVariadicParam(std::move(argName));
            break;
          }

          // Type annotation is required: arg: type
          if (curTok.kind != TokenKind::COLON) {
            parsingError("Expected ':' and type annotation for argument '" +
                         argName + "'");
          }
          getNextToken();  // eat ':'
          auto argType = parseTypeAnnotation();

          args.emplace_back(std::move(argName), std::move(argType));

          if (curTok.kind == TokenKind::COMMA) {
            getNextToken();
          } else {
            break;
          }
        }
      }

      expectCurrentTokenKind(TokenKind::PAREN_CLOSE,
                             "Expected ')' in method declaration");
      getNextToken();  // eat ')'

      // Check for return type
      std::optional<sun::ast::TypeAnnotation> retType;
      if (curTok.kind != TokenKind::BRACE_OPEN &&
          curTok.kind != TokenKind::SEMI_COLON) {
        retType = parseTypeAnnotation();
      }

      if (curTok.kind == TokenKind::THROWS) {
        getNextToken();
        if (curTok.kind != TokenKind::BRACE_OPEN &&
            curTok.kind != TokenKind::SEMI_COLON) {
          parsingError("'throws' does not take an error type; use bare throws");
        }
        if (!retType) {
          retType = sun::ast::TypeAnnotation("void");
        }
        retType->canError = true;
      }

      // Signature span ends at the last token before the body/semicolon
      SourceLocation protoLoc = methodStart;
      protoLoc.setEnd(prevTok_.end.line, prevTok_.end.column,
                      prevTok_.end.offset);

      bool hasDefaultImpl = false;
      std::unique_ptr<BlockExprAST> body;

      if (curTok.kind == TokenKind::BRACE_OPEN) {
        // Has default implementation
        body = parseBlock(BlockKind::Function);
        if (!body) {
          return nullptr;
        }
        hasDefaultImpl = true;
      } else if (curTok.kind == TokenKind::SEMI_COLON) {
        // Just a signature, no implementation
        getNextToken();  // eat ';'
        // Create an empty body
        body = std::make_unique<BlockExprAST>(
            std::vector<std::unique_ptr<ExprAST>>(), BlockKind::Function);
        hasDefaultImpl = false;
      } else {
        parsingError("Expected '{' or ';' after method signature in interface");
        return nullptr;
      }

      auto proto = std::make_unique<PrototypeAST>(
          funcName, std::move(args), std::move(retType),
          std::move(typeParameters), std::move(variadicParam));
      proto->setLifetimeParameters(std::move(lifetimeParameters));
      proto->setLocation(std::move(protoLoc));
      proto->setConstMethod(isConstMethod);
      proto->setUnsafeMethod(isUnsafeMethod);
      auto func = finishNode(
          std::make_unique<FunctionAST>(std::move(proto), std::move(body)),
          (memberVis == Visibility::Public || isConstMethod || isUnsafeMethod)
              ? memberStart
              : methodStart);
      func->setVisibility(memberVis);

      sun::ast::InterfaceMethodDecl method;
      method.function = std::move(func);
      method.hasDefaultImpl = hasDefaultImpl;
      method.isConst = isConstMethod;
      methods.push_back(std::move(method));

      // Skip optional semicolons after methods
      while (curTok.kind == TokenKind::SEMI_COLON) {
        getNextToken();
      }
    } else if (curTok.kind == TokenKind::FUNCTION) {
      parsingError(
          "an interface method is declared with 'method', not 'function'");
      return nullptr;
    } else if (curTok.kind == TokenKind::TEST_FUNCTION) {
      parsingError(
          "tests are not allowed inside interfaces; declare the test at "
          "module scope");
      return nullptr;
    } else {
      parsingError("expected 'var' (field) or 'method' in interface body");
      return nullptr;
    }
  }

  expectCurrentTokenKind(TokenKind::BRACE_CLOSE,
                         "expected '}' at end of interface definition");
  getNextToken();  // eat '}'

  auto interfaceDef = std::make_unique<InterfaceDefinitionAST>(
      std::move(interfaceName), std::move(typeParameters), std::move(fields),
      std::move(methods));
  interfaceDef->setParent(std::move(parent));
  interfaceDef->setLifetimeParameters(std::move(lifetimeParameters));
  return finishNode(std::move(interfaceDef), start);
}

// Parse enum definition: enum Name { Variant1, Variant2, ... }
// Syntax: enum ColorName { Red, Green, Blue }
unique_ptr<EnumDefinitionAST> Parser::parseEnumDefinition() {
  SourceLocation start = captureStart();
  getNextToken();  // eat 'enum'

  expectCurrentTokenKind(TokenKind::IDENTIFIER,
                         "expected enum name after 'enum'");

  std::string enumName = curTok.getIdentifier().value();
  getNextToken();  // eat enum name

  // Optional type parameters: enum Option<T> { ... }
  std::vector<sun::ast::TypeParameter> typeParameters =
      parseTypeParameterList();

  std::string underlyingType;
  if (curTok.kind != TokenKind::BRACE_OPEN) {
    auto annotation = parseTypeAnnotation();
    auto type = sun::types::Types::fromString(annotation.baseName);
    if (!type || !type->isIntegral() || annotation.isGeneric()) {
      logAndThrowError("Enum underlying type must be an integer type", start);
    }
    underlyingType = annotation.baseName;
  }
  const std::string representation =
      underlyingType.empty() ? "i32" : underlyingType;
  const bool isUnsigned = representation[0] == 'u';
  const unsigned width = std::stoul(representation.substr(1));
  const uint64_t maximum =
      isUnsigned && width == 64
          ? UINT64_MAX
          : (uint64_t{1} << (width - (isUnsigned ? 0 : 1))) - 1;

  expectCurrentTokenKind(TokenKind::BRACE_OPEN, "expected '{' after enum name");
  getNextToken();  // eat '{'

  std::vector<sun::ast::EnumVariantDecl> variants;
  uint64_t nextValue = 0;
  bool nextValueOverflow = false;

  // Parse enum variants: Variant1, Variant2, ...
  while (curTok.kind != TokenKind::BRACE_CLOSE &&
         curTok.kind != TokenKind::TOK_EOF) {
    expectCurrentTokenKind(TokenKind::IDENTIFIER,
                           "expected variant name in enum definition");

    SourceLocation variantLoc = captureStart();
    variantLoc.setEnd(curTok.end.line, curTok.end.column, curTok.end.offset);
    std::string variantName = curTok.getIdentifier().value();
    getNextToken();  // eat variant name

    // Optional payload types: Circle(f64), Rect(f64, f64)
    std::vector<sun::ast::TypeAnnotation> payloadTypes;
    if (curTok.kind == TokenKind::PAREN_OPEN) {
      getNextToken();  // eat '('
      if (curTok.kind == TokenKind::PAREN_CLOSE) {
        parsingError("variant payload requires at least one type");
        return nullptr;
      }
      while (true) {
        payloadTypes.push_back(parseTypeAnnotation());
        if (curTok.kind != TokenKind::COMMA) {
          break;
        }
        getNextToken();  // eat ','
      }
      expectCurrentTokenKind(TokenKind::PAREN_CLOSE,
                             "expected ')' after variant payload types");
      getNextToken();  // eat ')'
    }

    bool hasExplicitValue = curTok.kind == TokenKind::EQUAL;
    uint64_t valueBits = nextValue;
    if (hasExplicitValue) {
      getNextToken();
      bool negative = curTok.kind == TokenKind::MINUS;
      if (negative) {
        getNextToken();
      }
      expectCurrentTokenKind(TokenKind::INTEGER,
                             "expected integer literal for enum value");
      uint64_t magnitude = curTok.getInteger().value();
      const uint64_t limit =
          negative && !isUnsigned ? uint64_t{1} << (width - 1) : maximum;
      if ((negative && isUnsigned) || magnitude > limit) {
        logAndThrowError(
            "Enum value is outside the " + representation + " range",
            variantLoc);
      }
      valueBits = negative ? uint64_t{0} - magnitude : magnitude;
      getNextToken();
    } else if (nextValueOverflow) {
      logAndThrowError(
          "Implicit enum value is outside the " + representation + " range",
          variantLoc);
    }
    nextValueOverflow = valueBits == maximum;
    nextValue = valueBits + 1;
    int64_t variantValue = llvm::APInt(64, valueBits).getSExtValue();

    variants.push_back({std::move(variantName),
                        variantValue,
                        variantLoc,
                        std::move(payloadTypes),
                        {},
                        hasExplicitValue});

    // Handle optional comma between variants
    if (curTok.kind == TokenKind::COMMA) {
      getNextToken();  // eat ','
    } else if (curTok.kind != TokenKind::BRACE_CLOSE) {
      // Allow trailing comma or no comma before '}'
      parsingError("expected ',' or '}' after enum variant");
      return nullptr;
    }
  }

  expectCurrentTokenKind(TokenKind::BRACE_CLOSE,
                         "expected '}' at end of enum definition");
  getNextToken();  // eat '}'

  if (variants.empty()) {
    parsingError("enum must have at least one variant");
    return nullptr;
  }

  return finishNode(std::make_unique<EnumDefinitionAST>(
                        std::move(enumName), std::move(variants),
                        /*precompiled=*/false, std::move(typeParameters),
                        std::move(underlyingType)),
                    start);
}

// Parse an unsafe block or a single unary expression.
unique_ptr<ExprAST> Parser::parseUnsafeBlock() {
  SourceLocation loc = captureStart();
  getNextToken();  // eat 'unsafe'

  if (curTok.kind != TokenKind::BRACE_OPEN) {
    std::unique_ptr<ExprAST> operand;
    if (isLambdaLiteralStart()) {
      operand = parseLambda();
    } else {
      operand = parseUnary();
    }
    if (!operand) {
      return nullptr;
    }
    auto body = std::make_unique<BlockExprAST>();
    body->setKind(BlockKind::Unsafe);
    body->setLocation(operand->getLocation());
    body->addExpression(std::move(operand));
    return finishNode(
        std::make_unique<sun::ast::UnsafeBlockAST>(std::move(body), true), loc);
  }

  auto body = parseBlock(BlockKind::Unsafe);
  if (!body) {
    parsingError("expected block after 'unsafe'");
    return nullptr;
  }

  return finishNode(std::make_unique<sun::ast::UnsafeBlockAST>(std::move(body)),
                    loc);
}

}  // namespace sun::parsing
