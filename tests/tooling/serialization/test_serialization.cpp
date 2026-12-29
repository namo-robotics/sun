// tests/tooling/serialization/test_serialization.cpp — Unit tests for AST
// serialization

#include <gtest/gtest.h>
#include <gtest/internal/gtest-port.h>

#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ast.pb.h"
#include "ast/array_literal_ast.h"
#include "ast/ast_common.h"
#include "ast/binary_expr_ast.h"
#include "ast/block_expr_ast.h"
#include "ast/bool_literal_ast.h"
#include "ast/break_ast.h"
#include "ast/char_literal_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/compound_assignment_ast.h"
#include "ast/continue_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/expr_ast.h"
#include "ast/function_ast.h"
#include "ast/if_expr_ast.h"
#include "ast/interpolated_string_ast.h"
#include "ast/match_expr_ast.h"
#include "ast/member_access_ast.h"
#include "ast/module_ast.h"
#include "ast/null_literal_ast.h"
#include "ast/number_expr_ast.h"
#include "ast/paren_expr_ast.h"
#include "ast/prototype_ast.h"
#include "ast/return_expr_ast.h"
#include "ast/string_literal_ast.h"
#include "ast/ternary_expr_ast.h"
#include "ast/type_annotation.h"
#include "ast/type_constraint.h"
#include "ast/unsafe_block_ast.h"
#include "ast/variable_assignment_ast.h"
#include "ast/variable_creation_ast.h"
#include "ast/variable_reference_ast.h"
#include "ast/while_expr_ast.h"
#include "parsing/doc_comments.h"
#include "parsing/lexer.h"
#include "parsing/parser.h"
#include "semantic_analysis/class_analysis/field_initialization.h"
#include "semantic_analysis/visibility.h"
#include "serialization/ast_deserializer.h"
#include "serialization/ast_serializer.h"
#include "serialization/token_kind_proto_map.h"
#include "support/source_location.h"

using sun::serialization::ASTDeserializer;
using sun::serialization::ASTSerializer;

using sun::ast::ASTNodeType;
using sun::ast::BinaryExprAST;
using sun::ast::BlockExprAST;
using sun::ast::BoolLiteralAST;
using sun::ast::CharLiteralAST;
using sun::ast::ClassDefinitionAST;
using sun::ast::EnumDefinitionAST;
using sun::ast::EnumVariantDecl;
using sun::ast::ExprAST;
using sun::ast::FunctionAST;
using sun::ast::ModuleAST;
using sun::ast::NumberExprAST;
using sun::ast::PrototypeAST;
using sun::ast::StringLiteralAST;
using sun::ast::VariableCreationAST;
using sun::ast::VariableReferenceAST;
using sun::parsing::Token;
using sun::parsing::TokenKind;
using sun::support::SourceLocation;

using namespace sun::serialization;

/**
 * Helper to parse a string and return the AST
 */
std::unique_ptr<BlockExprAST> parseCode(const std::string& source) {
  std::istringstream ss(source);
  sun::parsing::Parser parser(ss);
  return parser.parseString(source);
}

// =============================================================================
// Basic Literal Roundtrip Tests
// =============================================================================

TEST(Tooling_Serialization, NumberIntegerRoundtrip) {
  auto ast = std::make_unique<NumberExprAST>(static_cast<int64_t>(42));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::NUMBER);
  auto* num = static_cast<NumberExprAST*>(restored.get());
  EXPECT_TRUE(num->isInteger());
  EXPECT_EQ(num->getIntegerText(), "42");
}

TEST(Tooling_Serialization, NumberFloatRoundtrip) {
  auto ast = std::make_unique<NumberExprAST>(3.14159);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::NUMBER);
  auto* num = static_cast<NumberExprAST*>(restored.get());
  EXPECT_FALSE(num->isInteger());
  EXPECT_DOUBLE_EQ(num->getFloatVal(), 3.14159);
}

TEST(Tooling_Serialization, NumberSuffixRoundtrip) {
  auto ast = std::make_unique<NumberExprAST>(
      uint64_t{21}, NumberExprAST::Sign::Positive, "u8");

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::NUMBER);
  auto* num = static_cast<NumberExprAST*>(restored.get());
  EXPECT_TRUE(num->isInteger());
  EXPECT_EQ(num->getIntegerText(), "21");
  EXPECT_EQ(num->getSuffix(), "u8");
}

// The magnitude and sign travel separately, so both a negative literal and
// one above i64's maximum survive a bundle round trip unchanged.
TEST(Tooling_Serialization, NumberSignAndFullRangeRoundtrip) {
  auto roundtrip = [](const NumberExprAST& original) {
    ASTSerializer serializer;
    ASTDeserializer deserializer;
    auto restored = deserializer.deserializeFromString(
        serializer.serializeToString(original));
    EXPECT_NE(restored, nullptr);
    EXPECT_EQ(restored->getType(), ASTNodeType::NUMBER);
    return std::unique_ptr<NumberExprAST>(
        static_cast<NumberExprAST*>(restored.release()));
  };

  auto negative = roundtrip(
      NumberExprAST(uint64_t{128}, NumberExprAST::Sign::Negative, "i8"));
  EXPECT_EQ(negative->getIntegerText(), "-128");
  EXPECT_EQ(negative->getSuffix(), "i8");

  auto huge = roundtrip(
      NumberExprAST(UINT64_MAX, NumberExprAST::Sign::Positive, "u64"));
  EXPECT_FALSE(huge->isNegative());
  EXPECT_EQ(huge->getMagnitude(), UINT64_MAX);
  EXPECT_EQ(huge->getIntegerText(), "18446744073709551615");
}

TEST(Tooling_Serialization, StringLiteralRoundtrip) {
  auto ast = std::make_unique<StringLiteralAST>("hello world");

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::STRING_LITERAL);
  auto* str = static_cast<StringLiteralAST*>(restored.get());
  EXPECT_EQ(str->getValue(), "hello world");
}

TEST(Tooling_Serialization, StringLiteralWithEscapes) {
  auto ast = std::make_unique<StringLiteralAST>("line1\nline2\ttab");

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  auto* str = static_cast<StringLiteralAST*>(restored.get());
  EXPECT_EQ(str->getValue(), "line1\nline2\ttab");
}

/** Round-trips all byte values, including NUL, without UTF-8 diagnostics. */
TEST(Tooling_Serialization, StringLiteralRawBytesRoundtrip) {
  std::string bytes;
  for (unsigned int value = 0; value < 256; ++value) {
    bytes.push_back(static_cast<char>(value));
  }
  StringLiteralAST ast(bytes);
  ASTSerializer serializer;
  ASTDeserializer deserializer;

  testing::internal::CaptureStderr();
  const auto data = serializer.serializeToString(ast);
  auto restored = deserializer.deserializeFromString(data);
  const auto diagnostics = testing::internal::GetCapturedStderr();

  EXPECT_TRUE(diagnostics.empty()) << diagnostics;
  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::STRING_LITERAL);
  EXPECT_EQ(static_cast<StringLiteralAST*>(restored.get())->getValue(), bytes);
}

TEST(Tooling_Serialization, BoolLiteralTrue) {
  auto ast = std::make_unique<BoolLiteralAST>(true);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::BOOL_LITERAL);
  auto* b = static_cast<BoolLiteralAST*>(restored.get());
  EXPECT_TRUE(b->getValue());
}

TEST(Tooling_Serialization, BoolLiteralFalse) {
  auto ast = std::make_unique<BoolLiteralAST>(false);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  auto* b = static_cast<BoolLiteralAST*>(restored.get());
  EXPECT_FALSE(b->getValue());
}

// Both literal forms share one node, so the round-trip must keep the value
// and which form it was.
TEST(Tooling_Serialization, CharLiteralRoundtrip) {
  auto ast = std::make_unique<CharLiteralAST>(0x1F600, /*isByte=*/false);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::CHAR_LITERAL);
  auto* c = static_cast<CharLiteralAST*>(restored.get());
  EXPECT_EQ(c->getValue(), 0x1F600u);
  EXPECT_FALSE(c->isByte());
}

TEST(Tooling_Serialization, ByteLiteralRoundtrip) {
  auto ast = std::make_unique<CharLiteralAST>(0xFF, /*isByte=*/true);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::CHAR_LITERAL);
  auto* c = static_cast<CharLiteralAST*>(restored.get());
  EXPECT_EQ(c->getValue(), 0xFFu);
  EXPECT_TRUE(c->isByte());
}

TEST(Tooling_Serialization, NullLiteralRoundtrip) {
  auto ast = std::make_unique<sun::ast::NullLiteralAST>();

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->getType(), ASTNodeType::NULL_LITERAL);
}

// =============================================================================
// Variable Tests
// =============================================================================

TEST(Tooling_Serialization, VariableReferenceRoundtrip) {
  auto ast = std::make_unique<VariableReferenceAST>("myVar");

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::VARIABLE_REFERENCE);
  auto* var = static_cast<VariableReferenceAST*>(restored.get());
  EXPECT_EQ(var->getName(), "myVar");
}

TEST(Tooling_Serialization, VariableCreationRoundtrip) {
  auto value = std::make_unique<NumberExprAST>(static_cast<int64_t>(100));
  sun::ast::TypeAnnotation type;
  type.baseName = "i32";
  auto ast = std::make_unique<VariableCreationAST>("x", std::move(value), type);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::VARIABLE_CREATION);
  auto* vc = static_cast<VariableCreationAST*>(restored.get());
  EXPECT_EQ(vc->getName(), "x");
  ASSERT_NE(vc->getValue(), nullptr);
  EXPECT_EQ(vc->getValue()->getType(), ASTNodeType::NUMBER);
  ASSERT_TRUE(vc->getTypeAnnotation().has_value());
  EXPECT_EQ(vc->getTypeAnnotation()->baseName, "i32");
}

TEST(Tooling_Serialization, VariableAssignmentRoundtrip) {
  auto value = std::make_unique<NumberExprAST>(static_cast<int64_t>(42));
  auto ast =
      std::make_unique<sun::ast::VariableAssignmentAST>("x", std::move(value));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::VARIABLE_ASSIGNMENT);
  auto* va = static_cast<sun::ast::VariableAssignmentAST*>(restored.get());
  EXPECT_EQ(va->getName(), "x");
}

// =============================================================================
// Expression Tests
// =============================================================================

TEST(Tooling_Serialization, BinaryExprRoundtrip) {
  auto lhs = std::make_unique<NumberExprAST>(static_cast<int64_t>(10));
  auto rhs = std::make_unique<NumberExprAST>(static_cast<int64_t>(20));
  Token op;
  op.kind = TokenKind::PLUS;
  op.text = "+";
  auto ast =
      std::make_unique<BinaryExprAST>(op, std::move(lhs), std::move(rhs));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::BINARY);
  auto* bin = static_cast<BinaryExprAST*>(restored.get());
  EXPECT_EQ(bin->getOp().kind, TokenKind::PLUS);
  EXPECT_EQ(bin->getLHS()->getType(), ASTNodeType::NUMBER);
  EXPECT_EQ(bin->getRHS()->getType(), ASTNodeType::NUMBER);
}

// Every kind in the shared TokenKind<->proto table must survive a roundtrip,
// so a newly mapped operator is covered automatically
TEST(Tooling_Serialization, MappedOpTokenKindsRoundtrip) {
  for (const auto& [kind, protoKind] : sun::serialization::kTokenKindProtoMap) {
    auto lhs = std::make_unique<NumberExprAST>(static_cast<int64_t>(10));
    auto rhs = std::make_unique<NumberExprAST>(static_cast<int64_t>(3));
    Token op = Token::make(kind, SourceLocation{}, SourceLocation{});
    auto ast =
        std::make_unique<BinaryExprAST>(op, std::move(lhs), std::move(rhs));

    ASTSerializer serializer;
    std::string data = serializer.serializeToString(*ast);

    ASTDeserializer deserializer;
    auto restored = deserializer.deserializeFromString(data);

    ASSERT_NE(restored, nullptr);
    ASSERT_EQ(restored->getType(), ASTNodeType::BINARY);
    auto* bin = static_cast<BinaryExprAST*>(restored.get());
    EXPECT_EQ(bin->getOp().kind, kind)
        << "operator " << sun::parsing::getTokenInfo().at(kind).text;
  }
}

TEST(Tooling_Serialization, CompoundAssignmentRoundtrip) {
  auto target = std::make_unique<VariableReferenceAST>("x");
  auto value = std::make_unique<NumberExprAST>(static_cast<int64_t>(5));
  Token op =
      Token::make(TokenKind::PLUS_ASSIGN, SourceLocation{}, SourceLocation{});
  auto ast = std::make_unique<sun::ast::CompoundAssignmentAST>(
      std::move(target), op, std::move(value));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::COMPOUND_ASSIGNMENT);
  auto* compound =
      static_cast<sun::ast::CompoundAssignmentAST*>(restored.get());
  EXPECT_EQ(compound->getOp().kind, TokenKind::PLUS_ASSIGN);
  EXPECT_EQ(compound->binaryOpKind(), TokenKind::PLUS);
  EXPECT_EQ(compound->getTarget()->getType(), ASTNodeType::VARIABLE_REFERENCE);
  EXPECT_EQ(compound->getValue()->getType(), ASTNodeType::NUMBER);
}

TEST(Tooling_Serialization, TernaryExprRoundtrip) {
  auto cond = std::make_unique<VariableReferenceAST>("c");
  auto thenExpr = std::make_unique<NumberExprAST>(static_cast<int64_t>(1));
  auto elseExpr = std::make_unique<NumberExprAST>(static_cast<int64_t>(2));
  auto ast = std::make_unique<sun::ast::TernaryExprAST>(
      std::move(cond), std::move(thenExpr), std::move(elseExpr),
      SourceLocation{});

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::TERNARY);
  auto* ternary = static_cast<sun::ast::TernaryExprAST*>(restored.get());
  EXPECT_EQ(ternary->getCond()->getType(), ASTNodeType::VARIABLE_REFERENCE);
  EXPECT_EQ(ternary->getThen()->getType(), ASTNodeType::NUMBER);
  EXPECT_EQ(ternary->getElse()->getType(), ASTNodeType::NUMBER);
}

TEST(Tooling_Serialization, UnaryExprRoundtrip) {
  // Test via parser - use negation on numbers which is valid
  auto block = parseCode(R"(
    var x: i32 = -42;
  )");

  ASSERT_NE(block, nullptr);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*block);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->getType(), ASTNodeType::SOURCE_FILE);
}

// =============================================================================
// Control Flow Tests
// =============================================================================

TEST(Tooling_Serialization, BlockExprRoundtrip) {
  std::vector<std::unique_ptr<ExprAST>> body;
  body.push_back(std::make_unique<NumberExprAST>(static_cast<int64_t>(1)));
  body.push_back(std::make_unique<NumberExprAST>(static_cast<int64_t>(2)));
  auto ast = std::make_unique<BlockExprAST>(std::move(body));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::BLOCK);
  auto* block = static_cast<BlockExprAST*>(restored.get());
  EXPECT_EQ(block->getBody().size(), 2);
}

TEST(Tooling_Serialization, IfExprRoundtrip) {
  auto cond = std::make_unique<BoolLiteralAST>(true);
  std::vector<std::unique_ptr<ExprAST>> thenBody;
  thenBody.push_back(std::make_unique<NumberExprAST>(static_cast<int64_t>(1)));
  auto thenBlock = std::make_unique<BlockExprAST>(std::move(thenBody));
  std::vector<std::unique_ptr<ExprAST>> elseBody;
  elseBody.push_back(std::make_unique<NumberExprAST>(static_cast<int64_t>(2)));
  auto elseBlock = std::make_unique<BlockExprAST>(std::move(elseBody));

  auto ast = std::make_unique<sun::ast::IfExprAST>(
      std::move(cond), std::move(thenBlock), std::move(elseBlock));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::IF);
  auto* ifExpr = static_cast<sun::ast::IfExprAST*>(restored.get());
  EXPECT_NE(ifExpr->getCond(), nullptr);
  EXPECT_NE(ifExpr->getThen(), nullptr);
  EXPECT_NE(ifExpr->getElse(), nullptr);
}

TEST(Tooling_Serialization, WhileExprRoundtrip) {
  auto cond = std::make_unique<BoolLiteralAST>(true);
  std::vector<std::unique_ptr<ExprAST>> body;
  body.push_back(std::make_unique<sun::ast::BreakAST>());
  auto block = std::make_unique<BlockExprAST>(std::move(body));

  auto ast = std::make_unique<sun::ast::WhileExprAST>(std::move(cond),
                                                      std::move(block));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::WHILE_LOOP);
}

TEST(Tooling_Serialization, BreakContinueRoundtrip) {
  auto breakAst = std::make_unique<sun::ast::BreakAST>();
  auto continueAst = std::make_unique<sun::ast::ContinueAST>();

  ASTSerializer serializer;
  ASTDeserializer deserializer;

  auto breakRestored = deserializer.deserializeFromString(
      serializer.serializeToString(*breakAst));
  auto continueRestored = deserializer.deserializeFromString(
      serializer.serializeToString(*continueAst));

  ASSERT_NE(breakRestored, nullptr);
  EXPECT_EQ(breakRestored->getType(), ASTNodeType::BREAK_STMT);

  ASSERT_NE(continueRestored, nullptr);
  EXPECT_EQ(continueRestored->getType(), ASTNodeType::CONTINUE_STMT);
}

TEST(Tooling_Serialization, ReturnExprRoundtrip) {
  auto value = std::make_unique<NumberExprAST>(static_cast<int64_t>(42));
  auto ast = std::make_unique<sun::ast::ReturnExprAST>(std::move(value));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::RETURN);
  auto* ret = static_cast<sun::ast::ReturnExprAST*>(restored.get());
  ASSERT_NE(ret->getValue(), nullptr);
  EXPECT_EQ(ret->getValue()->getType(), ASTNodeType::NUMBER);
}

// =============================================================================
// Function Tests
// =============================================================================

TEST(Tooling_Serialization, PrototypeRoundtrip) {
  std::vector<std::pair<std::string, sun::ast::TypeAnnotation>> args;
  sun::ast::TypeAnnotation argType;
  argType.baseName = "i32";
  args.push_back({"x", argType});
  args.push_back({"y", argType});

  sun::ast::TypeAnnotation retType;
  retType.baseName = "i32";

  auto proto = std::make_unique<PrototypeAST>("add", std::move(args), retType);

  ASTSerializer serializer;
  sun::proto::ast::Prototype protoMsg = serializer.serializePrototype(*proto);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializePrototype(protoMsg);

  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->getName(), "add");
  EXPECT_EQ(restored->getArgs().size(), 2);
  EXPECT_EQ(restored->getArgs()[0].first, "x");
  EXPECT_EQ(restored->getArgs()[1].first, "y");
  ASSERT_TRUE(restored->getReturnType().has_value());
  EXPECT_EQ(restored->getReturnType()->baseName, "i32");
}

TEST(Tooling_Serialization, FunctionDefinitionRoundtrip) {
  auto block = parseCode(R"(
    function add(a: i32, b: i32) i32 {
      return a + b;
    }
  )");

  ASSERT_NE(block, nullptr);
  ASSERT_FALSE(block->getBody().empty());

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*block);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->getType(), ASTNodeType::SOURCE_FILE);
}

// The test flag must survive the roundtrip: clone() is a serialization
// roundtrip, so losing it would leak a test into production builds.
TEST(Tooling_Serialization, TestFunctionFlagRoundtrip) {
  auto block = parseCode(R"(
    test_function checksAddition() {
      return;
    }
  )");
  ASSERT_NE(block, nullptr);
  ASSERT_EQ(block->getBody().size(), 1u);
  auto* original = dynamic_cast<FunctionAST*>(block->getBody()[0].get());
  ASSERT_NE(original, nullptr);
  ASSERT_TRUE(original->isTest());

  ASTSerializer serializer;
  ASTDeserializer deserializer;
  auto restored =
      deserializer.deserializeFromString(serializer.serializeToString(*block));

  ASSERT_NE(restored, nullptr);
  auto* restoredBlock = static_cast<BlockExprAST*>(restored.get());
  ASSERT_EQ(restoredBlock->getBody().size(), 1u);
  auto* func = dynamic_cast<FunctionAST*>(restoredBlock->getBody()[0].get());
  ASSERT_NE(func, nullptr);
  EXPECT_TRUE(func->isTest());
  EXPECT_EQ(func->getProto().getName(), "checksAddition");
}

// =============================================================================
// Class/Interface Tests
// =============================================================================

TEST(Tooling_Serialization, ClassDefinitionRoundtrip) {
  auto block = parseCode(R"(
    class Point {
      var x: i32;
      var y: i32;

      init(x: i32, y: i32) {
        this.x = x;
        this.y = y;
      }

      method getX() i32 {
        return this.x;
      }
    }
  )");

  ASSERT_NE(block, nullptr);
  ASSERT_FALSE(block->getBody().empty());

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*block);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  auto* restoredBlock = static_cast<BlockExprAST*>(restored.get());
  ASSERT_FALSE(restoredBlock->getBody().empty());
  EXPECT_EQ(restoredBlock->getBody()[0]->getType(),
            ASTNodeType::CLASS_DEFINITION);
}

// Packing changes layout, so losing it across a .moon boundary would give
// caller and callee different offsets for the same class - silent corruption.
TEST(Tooling_Serialization, PackedClassModifierRoundtrip) {
  auto block = parseCode(R"(
    packed_class Header {
      var magic: u8;
      var length: i32;

      init() {}
    }
  )");

  ASSERT_NE(block, nullptr);
  ASSERT_FALSE(block->getBody().empty());
  ASSERT_TRUE(
      static_cast<ClassDefinitionAST*>(block->getBody()[0].get())->isPacked());

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*block);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  auto* restoredBlock = static_cast<BlockExprAST*>(restored.get());
  ASSERT_FALSE(restoredBlock->getBody().empty());
  ASSERT_EQ(restoredBlock->getBody()[0]->getType(),
            ASTNodeType::CLASS_DEFINITION);
  EXPECT_TRUE(
      static_cast<ClassDefinitionAST*>(restoredBlock->getBody()[0].get())
          ->isPacked());
}

// Regression: isPartial_ used to be dropped because the deserializer passed
// is_partial into the ctor's `precompiled` parameter instead
TEST(Tooling_Serialization, PartialClassModifierRoundtrip) {
  auto block = parseCode(R"(
    partial class Extra {
      method helper() i32 { return 1; }
    }
  )");

  ASSERT_NE(block, nullptr);
  ASSERT_FALSE(block->getBody().empty());

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*block);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  auto* restoredBlock = static_cast<BlockExprAST*>(restored.get());
  ASSERT_FALSE(restoredBlock->getBody().empty());
  EXPECT_TRUE(
      static_cast<ClassDefinitionAST*>(restoredBlock->getBody()[0].get())
          ->isPartial());
}

TEST(Tooling_Serialization, InterfaceDefinitionRoundtrip) {
  auto block = parseCode(R"(
    interface Printable {
      method print() i32;
    }
  )");

  ASSERT_NE(block, nullptr);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*block);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
}

TEST(Tooling_Serialization, EnumDefinitionRoundtrip) {
  auto block = parseCode(R"(
    enum Color {
      Red,
      Green,
      Blue
    }
  )");

  ASSERT_NE(block, nullptr);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*block);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  auto* restoredBlock = static_cast<BlockExprAST*>(restored.get());
  ASSERT_FALSE(restoredBlock->getBody().empty());
  EXPECT_EQ(restoredBlock->getBody()[0]->getType(),
            ASTNodeType::ENUM_DEFINITION);
}

// =============================================================================
// Array/Index Tests
// =============================================================================

TEST(Tooling_Serialization, ArrayLiteralRoundtrip) {
  std::vector<std::unique_ptr<ExprAST>> elements;
  elements.push_back(std::make_unique<NumberExprAST>(static_cast<int64_t>(1)));
  elements.push_back(std::make_unique<NumberExprAST>(static_cast<int64_t>(2)));
  elements.push_back(std::make_unique<NumberExprAST>(static_cast<int64_t>(3)));
  auto ast = std::make_unique<sun::ast::ArrayLiteralAST>(std::move(elements));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::ARRAY_LITERAL);
  auto* arr = static_cast<sun::ast::ArrayLiteralAST*>(restored.get());
  EXPECT_EQ(arr->getElements().size(), 3);
}

// =============================================================================
// Module Tests
// =============================================================================

TEST(Tooling_Serialization, ModuleDefinitionRoundtrip) {
  std::vector<std::unique_ptr<ExprAST>> body;
  body.push_back(std::make_unique<NumberExprAST>(static_cast<int64_t>(42)));
  auto block = std::make_unique<BlockExprAST>(std::move(body));
  auto ast = std::make_unique<ModuleAST>("MyModule", std::move(block));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::MODULE);
  auto* mod = static_cast<ModuleAST*>(restored.get());
  EXPECT_EQ(mod->getName(), "MyModule");
}

// =============================================================================
// Error Handling Tests
// =============================================================================

TEST(Tooling_Serialization, TryCatchRoundtrip) {
  auto block = parseCode(R"(

    function test() i32 throws {
      return  work();
    }
  )");

  ASSERT_NE(block, nullptr);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*block);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
}

TEST(Tooling_Serialization, ThrowExprRoundtrip) {
  auto errorVal = std::make_unique<NumberExprAST>(static_cast<int64_t>(1));
  auto ast = std::make_unique<sun::ast::ReturnExprAST>(std::move(errorVal));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::RETURN);
}

// =============================================================================
// Lossless parse-tree node roundtrips (ParenExpr, InterpolatedString)
// =============================================================================

TEST(Tooling_Serialization, ParenExprRoundtrip) {
  auto block = parseCode("var x: i32 = (1 + 2);");
  ASSERT_NE(block, nullptr);
  auto* var = static_cast<VariableCreationAST*>(block->getBody()[0].get());
  ASSERT_EQ(var->getValue()->getType(), ASTNodeType::PAREN_EXPR);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*var->getValue());

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::PAREN_EXPR);
  auto* paren = static_cast<sun::ast::ParenExprAST*>(restored.get());
  ASSERT_NE(paren->getInner(), nullptr);
  EXPECT_EQ(paren->getInner()->getType(), ASTNodeType::BINARY);

  // clone() goes through the same proto roundtrip - must not be nullptr
  auto cloned = var->getValue()->clone();
  ASSERT_NE(cloned, nullptr);
  EXPECT_EQ(cloned->getType(), ASTNodeType::PAREN_EXPR);
}

TEST(Tooling_Serialization, InterpolatedStringRoundtrip) {
  auto block = parseCode("var s = `Hello ${name}!`;");
  ASSERT_NE(block, nullptr);
  auto* var = static_cast<VariableCreationAST*>(block->getBody()[0].get());
  ASSERT_EQ(var->getValue()->getType(), ASTNodeType::INTERPOLATED_STRING);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*var->getValue());

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::INTERPOLATED_STRING);
  auto* interp = static_cast<sun::ast::InterpolatedStringAST*>(restored.get());
  EXPECT_EQ(interp->getRawContent(), "Hello ${name}!");
  const auto& segments = interp->getSegments();
  ASSERT_EQ(segments.size(), 3u);
  EXPECT_TRUE(segments[0].isLiteral);
  EXPECT_EQ(segments[0].rawText, "Hello ");
  EXPECT_FALSE(segments[1].isLiteral);
  ASSERT_NE(segments[1].expression, nullptr);
  EXPECT_EQ(segments[1].expression->getType(), ASTNodeType::VARIABLE_REFERENCE);
  EXPECT_TRUE(segments[2].isLiteral);

  // clone() must not silently return nullptr
  auto cloned = var->getValue()->clone();
  ASSERT_NE(cloned, nullptr);
  EXPECT_EQ(cloned->getType(), ASTNodeType::INTERPOLATED_STRING);
}

// =============================================================================
// Location Preservation Tests
// =============================================================================

TEST(Tooling_Serialization, LocationPreservation) {
  auto ast = std::make_unique<NumberExprAST>(static_cast<int64_t>(42));
  SourceLocation pos{10, 5, 0, "test.sun"};
  pos.setEnd(10, 7, 2);
  ast->setLocation(pos);

  sun::serialization::SerializerConfig config;
  config.include_location = true;
  ASTSerializer serializer(config);
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  const auto& restoredPos = restored->getLocation();
  EXPECT_EQ(restoredPos.line, 10);
  EXPECT_EQ(restoredPos.column, 5);
  ASSERT_TRUE(restoredPos.filePath.has_value());
  EXPECT_EQ(*restoredPos.filePath, "test.sun");
  ASSERT_TRUE(restoredPos.endLine.has_value());
  EXPECT_EQ(*restoredPos.endLine, 10);
  ASSERT_TRUE(restoredPos.endColumn.has_value());
  EXPECT_EQ(*restoredPos.endColumn, 7);
  ASSERT_TRUE(restoredPos.endOffset.has_value());
  EXPECT_EQ(*restoredPos.endOffset, 2);
}

// =============================================================================
// Clone Tests (uses serialization internally)
// =============================================================================

TEST(Tooling_Serialization, CloneNumber) {
  auto original = std::make_unique<NumberExprAST>(static_cast<int64_t>(42));
  auto cloned = original->clone();

  ASSERT_NE(cloned, nullptr);
  ASSERT_EQ(cloned->getType(), ASTNodeType::NUMBER);
  auto* num = static_cast<NumberExprAST*>(cloned.get());
  EXPECT_EQ(num->getIntegerText(), "42");

  // Verify they're different objects
  EXPECT_NE(original.get(), cloned.get());
}

TEST(Tooling_Serialization, CloneComplexExpression) {
  auto block = parseCode(R"(
    function fibonacci(n: i32) i32 {
      if (n <= 1) {
        return n;
      }
      return fibonacci(n - 1) + fibonacci(n - 2);
    }
  )");

  ASSERT_NE(block, nullptr);

  auto cloned = block->clone();

  ASSERT_NE(cloned, nullptr);
  EXPECT_EQ(cloned->getType(), ASTNodeType::SOURCE_FILE);
  EXPECT_EQ(cloned->getSourceFileId(), block->getSourceFileId());
  auto* clonedBlock = static_cast<BlockExprAST*>(cloned.get());
  EXPECT_EQ(clonedBlock->getBody().size(), block->getBody().size());

  // Verify deep copy - modifying original shouldn't affect clone
  EXPECT_NE(block.get(), clonedBlock);
}

TEST(Tooling_Serialization, ClonePreservesLocation) {
  auto original = std::make_unique<NumberExprAST>(static_cast<int64_t>(42));
  SourceLocation pos{20, 15, 0, "clone_test.sun"};
  pos.setEnd(20, 17, 2);
  original->setLocation(pos);

  auto cloned = original->clone();

  ASSERT_NE(cloned, nullptr);
  const auto& clonedPos = cloned->getLocation();
  EXPECT_EQ(clonedPos.line, 20);
  EXPECT_EQ(clonedPos.column, 15);
  ASSERT_TRUE(clonedPos.filePath.has_value());
  EXPECT_EQ(*clonedPos.filePath, "clone_test.sun");
  ASSERT_TRUE(clonedPos.endOffset.has_value());
  EXPECT_EQ(*clonedPos.endOffset, 2);
}

// =============================================================================
// Program Serialization Tests
// =============================================================================

TEST(Tooling_Serialization, ProgramRoundtrip) {
  auto block = parseCode("var x: i32 = 10; var y: i32 = 20;");
  ASSERT_NE(block, nullptr);

  block->setSourceFileId(42);
  SourceLocation location{1, 1, 0, "program.sun"};
  location.setEnd(12, 1, 200);
  block->setLocation(location);

  ASTSerializer serializer;
  const auto encoded = serializer.serializeProgram(*block);
  ASSERT_TRUE(encoded.has_body());
  ASSERT_EQ(encoded.body().body_size(), 1);
  ASSERT_TRUE(encoded.body().body(0).has_source_file());
  std::string data = encoded.SerializeAsString();

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeProgramFromString(data);

  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->getType(), ASTNodeType::BLOCK);
  EXPECT_EQ(restored->getKind(), sun::ast::BlockKind::Module);
  ASSERT_EQ(restored->getBody().size(), 1u);
  const auto& file = *restored->getBody().front();
  ASSERT_EQ(file.getType(), ASTNodeType::SOURCE_FILE);
  EXPECT_EQ(file.getSourceFileId(), block->getSourceFileId());
  EXPECT_EQ(static_cast<const BlockExprAST&>(file).getBody().size(),
            block->getBody().size());
  EXPECT_EQ(file.getLocation().filePath, location.filePath);
  EXPECT_EQ(file.getLocation().endOffset, location.endOffset);
}

TEST(Tooling_Serialization, ProgramWithSourceFilesRoundtrip) {
  auto first = parseCode("var x: i32 = 10;");
  auto second = parseCode("var y: i32 = 20;");
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  first->setSourceFileId(42);
  second->setSourceFileId(43);
  std::vector<std::unique_ptr<ExprAST>> files;
  files.push_back(std::move(first));
  files.push_back(std::move(second));
  BlockExprAST program(std::move(files), sun::ast::BlockKind::Module);

  ASTSerializer serializer;
  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeProgramFromString(
      serializer.serializeProgramToString(program));
  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->getType(), ASTNodeType::BLOCK);
  EXPECT_EQ(restored->getKind(), sun::ast::BlockKind::Module);
  ASSERT_EQ(restored->getBody().size(), 2u);
  EXPECT_EQ(restored->getBody()[0]->getType(), ASTNodeType::SOURCE_FILE);
  EXPECT_EQ(restored->getBody()[0]->getSourceFileId(), 42u);
  EXPECT_EQ(restored->getBody()[1]->getType(), ASTNodeType::SOURCE_FILE);
  EXPECT_EQ(restored->getBody()[1]->getSourceFileId(), 43u);
}

// =============================================================================
// Type Annotation Tests
// =============================================================================

TEST(Tooling_Serialization, GenericTypeAnnotation) {
  sun::ast::TypeAnnotation type;
  type.baseName = "Vec";
  sun::ast::TypeAnnotation param;
  param.baseName = "i32";
  type.typeArguments.push_back(
      std::make_unique<sun::ast::TypeAnnotation>(param));

  auto value = std::make_unique<sun::ast::NullLiteralAST>();
  auto ast = std::make_unique<VariableCreationAST>("v", std::move(value), type);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  auto* vc = static_cast<VariableCreationAST*>(restored.get());
  ASSERT_TRUE(vc->getTypeAnnotation().has_value());
  EXPECT_EQ(vc->getTypeAnnotation()->baseName, "Vec");
  ASSERT_EQ(vc->getTypeAnnotation()->typeArguments.size(), 1);
  EXPECT_EQ(vc->getTypeAnnotation()->typeArguments[0]->baseName, "i32");
}

// Test reference type annotation via parser (since TypeAnnotation fields are
// read-only)
TEST(Tooling_Serialization, ReferenceTypeAnnotation) {
  auto block = parseCode(R"(
    function takeRef(p: ref i32) i32 {
      return 0;
    }
  )");

  ASSERT_NE(block, nullptr);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*block);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->getType(), ASTNodeType::SOURCE_FILE);
}

TEST(Tooling_Serialization, FunctionPointerTypeAnnotationRoundtrip) {
  auto block = parseCode(R"(
    function use(callback: function (i32, bool) i64 throws) void {}
  )");
  ASSERT_NE(block, nullptr);

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*block);
  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  auto* restoredBlock = static_cast<BlockExprAST*>(restored.get());
  auto* function = static_cast<FunctionAST*>(restoredBlock->getBody()[0].get());
  const auto& type = function->getProto().getArgs()[0].second;
  EXPECT_TRUE(type.isFunction());
  EXPECT_TRUE(type.canError);
  EXPECT_EQ(type.toString(), "function (i32, bool) i64 throws");
}

// =============================================================================
// Edge Cases
// =============================================================================

TEST(Tooling_Serialization, EmptyBlock) {
  std::vector<std::unique_ptr<ExprAST>> body;
  auto ast = std::make_unique<BlockExprAST>(std::move(body));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  auto* block = static_cast<BlockExprAST*>(restored.get());
  EXPECT_TRUE(block->getBody().empty());
}

TEST(Tooling_Serialization, DeeplyNestedExpression) {
  // Create deeply nested binary expression: ((((1 + 2) + 3) + 4) + 5)
  std::unique_ptr<ExprAST> expr =
      std::make_unique<NumberExprAST>(static_cast<int64_t>(1));
  Token op;
  op.kind = TokenKind::PLUS;
  op.text = "+";

  for (int64_t i = 2; i <= 10; ++i) {
    auto rhs = std::make_unique<NumberExprAST>(i);
    expr = std::make_unique<BinaryExprAST>(op, std::move(expr), std::move(rhs));
  }

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*expr);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->getType(), ASTNodeType::BINARY);
}

TEST(Tooling_Serialization, LargeProgram) {
  std::stringstream code;
  code << "function main() i32 {\n";
  for (int i = 0; i < 100; ++i) {
    code << "  var x" << i << ": i32 = " << i << ";\n";
  }
  code << "  return x99;\n";
  code << "}\n";

  auto block = parseCode(code.str());
  ASSERT_NE(block, nullptr);

  ASTSerializer serializer;
  std::string data = serializer.serializeProgramToString(*block);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeProgramFromString(data);

  ASSERT_NE(restored, nullptr);
}

TEST(Tooling_Serialization, UnicodeStringLiteral) {
  auto ast = std::make_unique<StringLiteralAST>("Hello 世界 🌍");

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  auto* str = static_cast<StringLiteralAST*>(restored.get());
  EXPECT_EQ(str->getValue(), "Hello 世界 🌍");
}

// ============================================================================
// Payload enums + match destructuring
// ============================================================================

TEST(Tooling_Serialization, EnumPayloadRoundtrip) {
  std::vector<EnumVariantDecl> variants;
  variants.push_back({"Circle", 0, SourceLocation{}, {}});
  variants.back().payloadTypes.push_back(sun::ast::TypeAnnotation("f64"));
  variants.push_back({"Rect", 1, SourceLocation{}, {}});
  variants.back().payloadTypes.push_back(sun::ast::TypeAnnotation("f64"));
  variants.back().payloadTypes.push_back(sun::ast::TypeAnnotation("f64"));
  variants.push_back({"Empty", 2, SourceLocation{}, {}});
  auto ast = std::make_unique<EnumDefinitionAST>("Shape", std::move(variants));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::ENUM_DEFINITION);
  auto* enumDef = static_cast<EnumDefinitionAST*>(restored.get());
  ASSERT_EQ(enumDef->getNumVariants(), 3u);
  EXPECT_TRUE(enumDef->hasAnyPayload());
  const auto* circle = enumDef->getVariant("Circle");
  ASSERT_NE(circle, nullptr);
  ASSERT_EQ(circle->payloadTypes.size(), 1u);
  EXPECT_EQ(circle->payloadTypes[0].baseName, "f64");
  const auto* rect = enumDef->getVariant("Rect");
  ASSERT_NE(rect, nullptr);
  EXPECT_EQ(rect->payloadTypes.size(), 2u);
  const auto* empty = enumDef->getVariant("Empty");
  ASSERT_NE(empty, nullptr);
  EXPECT_FALSE(empty->hasPayload());
}

TEST(Tooling_Serialization, MatchBindingsRoundtrip) {
  // match x { Shape.Circle(r, _) => r, _ => y }
  auto disc = std::make_unique<VariableReferenceAST>("x");
  std::vector<sun::ast::MatchArm> arms;
  auto pattern = std::make_unique<sun::ast::MemberAccessAST>(
      std::make_unique<VariableReferenceAST>("Shape"), "Circle");
  arms.emplace_back(std::move(pattern), false,
                    std::make_unique<VariableReferenceAST>("r"));
  arms.back().hasPayloadParens = true;
  sun::ast::PatternBinding b1;
  b1.name = "r";
  arms.back().bindings.push_back(std::move(b1));
  sun::ast::PatternBinding b2;
  b2.isWildcard = true;
  arms.back().bindings.push_back(std::move(b2));
  arms.emplace_back(nullptr, true, std::make_unique<VariableReferenceAST>("y"));
  auto ast = std::make_unique<sun::ast::MatchExprAST>(std::move(disc),
                                                      std::move(arms));

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::MATCH);
  auto* match = static_cast<sun::ast::MatchExprAST*>(restored.get());
  ASSERT_EQ(match->getArms().size(), 2u);
  const auto& arm = match->getArms()[0];
  EXPECT_TRUE(arm.hasPayloadParens);
  ASSERT_EQ(arm.bindings.size(), 2u);
  EXPECT_EQ(arm.bindings[0].name, "r");
  EXPECT_FALSE(arm.bindings[0].isWildcard);
  EXPECT_TRUE(arm.bindings[1].isWildcard);
  EXPECT_FALSE(match->getArms()[1].hasPayloadParens);
}

TEST(Tooling_Serialization, GenericEnumTypeParamsRoundtrip) {
  std::vector<EnumVariantDecl> variants;
  variants.push_back({"Some", 0, SourceLocation{}, {}});
  variants.back().payloadTypes.push_back(sun::ast::TypeAnnotation("T"));
  variants.push_back({"None", 1, SourceLocation{}, {}});
  auto ast = std::make_unique<EnumDefinitionAST>(
      "Option", std::move(variants),
      /*precompiled=*/false,
      std::vector<sun::ast::TypeParameter>{sun::ast::TypeParameter("T")});

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->getType(), ASTNodeType::ENUM_DEFINITION);
  auto* enumDef = static_cast<EnumDefinitionAST*>(restored.get());
  EXPECT_TRUE(enumDef->isGeneric());
  ASSERT_EQ(enumDef->getTypeParameters().size(), 1u);
  EXPECT_EQ(enumDef->getTypeParameters()[0].name, "T");
  const auto* some = enumDef->getVariant("Some");
  ASSERT_NE(some, nullptr);
  ASSERT_EQ(some->payloadTypes.size(), 1u);
  EXPECT_EQ(some->payloadTypes[0].baseName, "T");
}

// Constraints must survive the wire: ExprAST::clone() is serialize followed by
// deserialize, and generic instantiation clones, so a constraint lost here
// would vanish from every specialization without any error.
TEST(Tooling_Serialization, TypeParameterConstraintRoundtrip) {
  std::vector<EnumVariantDecl> variants;
  variants.push_back({"Some", 0, SourceLocation{}, {}});
  variants.back().payloadTypes.push_back(sun::ast::TypeAnnotation("T"));
  variants.push_back({"None", 1, SourceLocation{}, {}});
  auto ast = std::make_unique<EnumDefinitionAST>(
      "Maybe", std::move(variants), /*precompiled=*/false,
      std::vector<sun::ast::TypeParameter>{
          sun::ast::TypeParameter("T", sun::ast::TypeConstraint("_Numeric"))});

  ASTSerializer serializer;
  std::string data = serializer.serializeToString(*ast);

  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(data);

  ASSERT_NE(restored, nullptr);
  auto* enumDef = static_cast<EnumDefinitionAST*>(restored.get());
  ASSERT_EQ(enumDef->getTypeParameters().size(), 1u);
  EXPECT_EQ(enumDef->getTypeParameters()[0].name, "T");
  ASSERT_TRUE(enumDef->getTypeParameters()[0].constraint.has_value());
  EXPECT_EQ(enumDef->getTypeParameters()[0].constraint->name, "_Numeric");
}

// An unconstrained parameter round-trips as unconstrained, not as one
// carrying an empty constraint.
TEST(Tooling_Serialization, UnconstrainedTypeParameterStaysUnconstrained) {
  std::vector<EnumVariantDecl> variants;
  variants.push_back({"None", 0, SourceLocation{}, {}});
  auto ast = std::make_unique<EnumDefinitionAST>(
      "Plain", std::move(variants), /*precompiled=*/false,
      std::vector<sun::ast::TypeParameter>{sun::ast::TypeParameter("T")});

  ASTSerializer serializer;
  ASTDeserializer deserializer;
  auto restored =
      deserializer.deserializeFromString(serializer.serializeToString(*ast));

  ASSERT_NE(restored, nullptr);
  auto* enumDef = static_cast<EnumDefinitionAST*>(restored.get());
  ASSERT_EQ(enumDef->getTypeParameters().size(), 1u);
  EXPECT_FALSE(enumDef->getTypeParameters()[0].constraint.has_value());
}

TEST(Tooling_Serialization, ExternGlobalMetadataRoundtrip) {
  auto ast = parseCode(
      "public extern \"C\" var local_name: raw_ptr<u8> as \"native_name\";");
  ASTSerializer serializer;
  ASTDeserializer deserializer;
  auto restored =
      deserializer.deserializeFromString(serializer.serializeToString(*ast));

  ASSERT_NE(restored, nullptr);
  auto* block = static_cast<BlockExprAST*>(restored.get());
  ASSERT_EQ(block->getBody().size(), 1u);
  auto* variable =
      dynamic_cast<VariableCreationAST*>(block->getBody()[0].get());
  ASSERT_NE(variable, nullptr);
  EXPECT_TRUE(variable->isCExtern());
  EXPECT_TRUE(variable->hasExplicitCAbi());
  EXPECT_FALSE(variable->hasValue());
  EXPECT_EQ(variable->getLinkName(), "native_name");
  EXPECT_EQ(variable->getVisibility(),
            sun::semantic_analysis::Visibility::Public);
}

// Source identity is semantic state even when diagnostics are omitted.
TEST(Tooling_Serialization, SourceFilesSurviveCloningWithoutLocations) {
  // Keep construction independent of the test runner's standard input.
  std::istringstream input;
  sun::parsing::Parser parser(input);
  auto first =
      parser.parseString("using lib; function f() i32 { return answer(); }");
  auto second = parser.parseString("function g() i32 { return 0; }");
  ASSERT_NE(first->getSourceFileId(), 0);
  EXPECT_NE(first->getSourceFileId(), second->getSourceFileId());
  ASTSerializer serializer({.include_location = false});
  ASTDeserializer deserializer;
  auto restored =
      deserializer.deserializeProgram(serializer.serializeProgram(*first));
  ASSERT_EQ(restored->getBody().size(), 1u);
  const auto& file = *restored->getBody().front();
  ASSERT_EQ(file.getType(), ASTNodeType::SOURCE_FILE);
  EXPECT_EQ(file.getSourceFileId(), first->getSourceFileId());
  const auto& statements = static_cast<const BlockExprAST&>(file).getBody();
  ASSERT_EQ(statements.size(), 2u);
  for (const auto& node : statements) {
    EXPECT_EQ(node->getSourceFileId(), first->getSourceFileId());
    EXPECT_FALSE(node->getLocation().filePath.has_value());
    EXPECT_EQ(node->clone()->getSourceFileId(), first->getSourceFileId());
  }
}

TEST(Tooling_Serialization, ClassFieldInitializersAndLoweredPrefixRoundtrip) {
  auto program = parseCode("class Foo { var x: i32 = 42; }");
  auto& cls = static_cast<ClassDefinitionAST&>(*program->getBody()[0]);
  sun::semantic_analysis::prepareFieldInitializers(cls);
  ASSERT_NE(cls.getConstructor(), nullptr);
  auto clone = cls.clone();
  auto& restored = static_cast<ClassDefinitionAST&>(*clone);
  ASSERT_NE(restored.getFields()[0].initializer, nullptr);
  ASSERT_NE(restored.getConstructor(), nullptr);
  const auto& constructor = *restored.getConstructor()->function;
  EXPECT_TRUE(constructor.isSynthesizedConstructor());
  EXPECT_EQ(constructor.getFieldInitializerCount(), 1u);
  EXPECT_EQ(constructor.getBody().getBody().size(), 1u);
  sun::semantic_analysis::prepareFieldInitializers(restored);
  EXPECT_EQ(constructor.getBody().getBody().size(), 1u);
  EXPECT_NE(restored.getFields()[0].initializer.get(),
            cls.getFields()[0].initializer.get());
}

TEST(Tooling_Serialization, ExplicitEnumValuesRoundtrip) {
  std::vector<EnumVariantDecl> variants = {{"Data", 21, {}, {}, {}, true},
                                           {"Next", 22, {}, {}, {}, false},
                                           {"Negative", -1, {}, {}, {}, true}};
  EnumDefinitionAST original("Kind", std::move(variants));
  ASTSerializer serializer;
  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(
      serializer.serializeToString(original));
  auto* enumDef = dynamic_cast<EnumDefinitionAST*>(restored.get());
  ASSERT_NE(enumDef, nullptr);
  ASSERT_EQ(enumDef->getVariants().size(), 3u);
  EXPECT_EQ(enumDef->getVariants()[0].value, 21);
  EXPECT_TRUE(enumDef->getVariants()[0].hasExplicitValue);
  EXPECT_EQ(enumDef->getVariants()[1].value, 22);
  EXPECT_FALSE(enumDef->getVariants()[1].hasExplicitValue);
  EXPECT_EQ(enumDef->getVariants()[2].value, -1);
  EXPECT_TRUE(enumDef->getVariants()[2].hasExplicitValue);
  EXPECT_EQ(enumDef->toString(), original.toString());
}

TEST(Tooling_Serialization, EnumUnderlyingTypeRoundtrip) {
  std::vector<EnumVariantDecl> variants = {{"Max", -1, {}, {}, {}, true}};
  EnumDefinitionAST original("Wide", std::move(variants), false, {}, "u64");
  ASTSerializer serializer;
  ASTDeserializer deserializer;
  auto restored = deserializer.deserializeFromString(
      serializer.serializeToString(original));
  auto* enumDef = dynamic_cast<EnumDefinitionAST*>(restored.get());
  ASSERT_NE(enumDef, nullptr);
  EXPECT_EQ(enumDef->getUnderlyingType(), "u64");
  ASSERT_EQ(enumDef->getVariants().size(), 1u);
  EXPECT_EQ(enumDef->getVariants()[0].value, -1);
  EXPECT_EQ(enumDef->toString(),
            "enum Wide u64 { Max = 18446744073709551615 }");
}

TEST(Tooling_Serialization, UnsafeMethodRoundtrip) {
  PrototypeAST original("unsafe_read", {}, sun::ast::TypeAnnotation("i32"));
  original.setUnsafeMethod(true);
  original.setConstMethod(true);
  ASTSerializer serializer;
  ASTDeserializer deserializer;
  auto restored = deserializer.deserializePrototype(
      serializer.serializePrototype(original));
  EXPECT_TRUE(restored->isUnsafeMethod());
  EXPECT_TRUE(restored->isConstMethod());
}

TEST(Tooling_Serialization, UnsafeCallableTypeRoundtrip) {
  /** Identify an original declaration in a content-addressed artifact. */
  sun::ast::TypeAnnotation original("lambda");
  original.returnType = std::make_unique<sun::ast::TypeAnnotation>("i32");
  original.requiresUnsafe = true;
  original.refEnv = true;
  ASTSerializer serializer;
  ASTDeserializer deserializer;
  PrototypeAST prototype("consume", {{"callback", original}},
                         sun::ast::TypeAnnotation("void"));
  auto restored = deserializer.deserializePrototype(
      serializer.serializePrototype(prototype));
  EXPECT_TRUE(restored->getArgs()[0].second.requiresUnsafe);
  EXPECT_TRUE(restored->getArgs()[0].second.refEnv);
}

TEST(Tooling_Serialization, UnsafeExpressionFormRoundtrip) {
  for (bool expressionForm : {false, true}) {
    auto body = std::make_unique<BlockExprAST>();
    body->setKind(sun::ast::BlockKind::Unsafe);
    body->addExpression(std::make_unique<NumberExprAST>(int64_t{42}));
    sun::ast::UnsafeBlockAST original(std::move(body), expressionForm);
    ASTSerializer serializer;
    ASTDeserializer deserializer;
    auto restored = deserializer.deserializeFromString(
        serializer.serializeToString(original));
    auto* unsafe = dynamic_cast<sun::ast::UnsafeBlockAST*>(restored.get());
    ASSERT_NE(unsafe, nullptr);
    EXPECT_EQ(unsafe->isExpressionForm(), expressionForm);
    EXPECT_TRUE(unsafe->getBody().producesValue());
    ASSERT_EQ(unsafe->getBody().getBody().size(), 1u);
    EXPECT_EQ(unsafe->getBody().getLastExpr()->toString(), "42");
  }
}

TEST(Tooling_Serialization, GenericInterfaceConstraintRoundtrip) {
  auto program = parseCode(R"(
    function call<H: IHandler<Box<i32>, H>>(item: ref H) i32 { return 0; }
    class Server<H: IHandler<H>> { var handler: H; }
    interface IServer<H: IHandler<H>> { method read() i32; }
    enum Held<H: IHandler<H>> { Some(H), None }
  )");
  ASTSerializer serializer;
  ASTDeserializer deserializer;
  const auto before = serializer.serializeToString(*program);
  auto restored = deserializer.deserializeFromString(before);
  const auto& original = program->getBody();
  const auto& body = static_cast<BlockExprAST*>(restored.get())->getBody();
  ASSERT_EQ(body.size(), original.size());
  EXPECT_EQ(
      static_cast<FunctionAST*>(body[0].get())->getProto().getTypeParameters(),
      static_cast<FunctionAST*>(original[0].get())
          ->getProto()
          .getTypeParameters());
  EXPECT_EQ(
      static_cast<ClassDefinitionAST*>(body[1].get())->getTypeParameters(),
      static_cast<ClassDefinitionAST*>(original[1].get())->getTypeParameters());
  EXPECT_EQ(static_cast<sun::ast::InterfaceDefinitionAST*>(body[2].get())
                ->getTypeParameters(),
            static_cast<sun::ast::InterfaceDefinitionAST*>(original[2].get())
                ->getTypeParameters());
  EXPECT_EQ(
      static_cast<EnumDefinitionAST*>(body[3].get())->getTypeParameters(),
      static_cast<EnumDefinitionAST*>(original[3].get())->getTypeParameters());
  const auto& constraint = static_cast<FunctionAST*>(body[0].get())
                               ->getProto()
                               .getTypeParameters()[0]
                               .constraint;
  ASSERT_TRUE(constraint);
  ASSERT_EQ(constraint->typeArguments.size(), 2u);
  EXPECT_EQ(constraint->toString(), "IHandler<Box<i32>, H>");
  sun::ast::TypeConstraint changed = *constraint;
  changed.typeArguments[1] = sun::ast::TypeAnnotation("i64");
  EXPECT_FALSE(changed == *constraint);
}

TEST(Tooling_Serialization, DottedModuleDocumentationAndNamesSurviveCloning) {
  const std::string source = "/** Inner. */\npublic module a.a {}";
  auto program = parseCode(source);
  ASSERT_TRUE(program);
  sun::parsing::attachDocComments(*program, source);
  auto clone = program->getBody()[0]->clone();
  const auto& outer = static_cast<const ModuleAST&>(*clone);
  const auto& inner =
      static_cast<const ModuleAST&>(*outer.getBody().getBody()[0]);
  EXPECT_EQ(outer.getDoc(), "");
  EXPECT_EQ(inner.getDoc(), "Inner.");
  ASSERT_TRUE(outer.getNameLocation());
  ASSERT_TRUE(inner.getNameLocation());
  EXPECT_EQ(outer.getNameLocation()->offset, source.find("a.a"));
  EXPECT_EQ(inner.getNameLocation()->offset, source.find("a {}"));
  EXPECT_EQ(inner.getNameLocation()->endOffset, source.find("a {}") + 1);
  EXPECT_EQ(inner.getNameLocation()->line, 2);
  EXPECT_TRUE(outer.isPublic());
  EXPECT_TRUE(inner.isPublic());
  EXPECT_EQ(outer.getLocation().offset, inner.getLocation().offset);
}

TEST(Tooling_Serialization, ModuleMetadataDefaultsAndLocationOmission) {
  sun::proto::ast::ASTNode legacy;
  legacy.mutable_module_def()->set_name("legacy");
  legacy.mutable_module_def()->mutable_body();
  ASTDeserializer deserializer;
  auto restored = deserializer.deserialize(legacy);
  const auto& module = static_cast<const ModuleAST&>(*restored);
  EXPECT_TRUE(module.getDoc().empty());
  EXPECT_FALSE(module.getNameLocation());

  auto program = parseCode("/** Module docs. */\nmodule example {}");
  sun::parsing::attachDocComments(*program,
                                  "/** Module docs. */\nmodule example {}");
  ASTSerializer serializer(
      sun::serialization::SerializerConfig{.include_location = false});
  auto serialized = serializer.serialize(*program->getBody()[0]);
  EXPECT_FALSE(serialized.module_def().has_name_location());
  EXPECT_EQ(serialized.module_def().doc(), "Module docs.");
}

/** Preserves a qualified generic parent and its lifetime arguments. */
TEST(Tooling_Serialization, InterfaceParentRoundtrip) {
  auto block = parseCode("interface Child<'b, T> extends lib.Parent<'b, T> {}");
  ASTSerializer serializer;
  ASTDeserializer deserializer;
  auto restored =
      deserializer.deserializeFromString(serializer.serializeToString(*block));
  const auto& definition = static_cast<const sun::ast::InterfaceDefinitionAST&>(
      *static_cast<const BlockExprAST&>(*restored).getBody().front());
  ASSERT_TRUE(definition.getParent());
  EXPECT_EQ(definition.getParent()->baseName, "lib.Parent");
  ASSERT_EQ(definition.getParent()->typeArguments.size(), 1u);
  EXPECT_EQ(definition.getParent()->typeArguments.front()->baseName, "T");
  EXPECT_EQ(definition.getParent()->lifetimeArguments,
            std::vector<std::string>{"b"});
}

/** Retains explicit alignment through AST cloning and protobuf round trips. */
TEST(Tooling_Serialization, ClassAlignmentRoundtrip) {
  auto block = parseCode("class Aligned<T> { alignment: 64 var value: T; }");
  auto copy = block->getBody()[0]->clone();
  const auto& cls = static_cast<const ClassDefinitionAST&>(*copy);
  EXPECT_EQ(cls.getAlignment(), 64u);
  ASTSerializer serializer;
  ASTDeserializer deserializer;
  auto restored = deserializer.deserialize(serializer.serialize(cls));
  EXPECT_EQ(static_cast<const ClassDefinitionAST&>(*restored).getAlignment(),
            64u);
}
