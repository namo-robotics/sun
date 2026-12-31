#include "../../support/analysis_construction.h"
/** @file Checks the first production path from syntax through checked LLVM. */
#include <gtest/gtest.h>
#include <gtest/internal/gtest-port.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ast/block_expr_ast.h"
#include "borrow_checker/borrow_checker.h"
#include "codegen/codegen.h"
#include "codegen/codegen_visitor.h"
#include "codegen/llvm_type_resolver.h"
#include "driver/driver.h"
#include "driver/sun_value.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"
#include "parsing/lowering_pass.h"
#include "parsing/parser.h"
#include "semantic_analysis/declarations/definition_kind.h"
#include "semantic_analysis/declarations/records/function_declaration_record.h"
#include "semantic_analysis/declarations/records/variable_declaration_record.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/conversion_kind.h"
#include "semantic_analysis/program/nodes/convert_node.h"
#include "semantic_analysis/program/nodes/semantic_node_kind.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/content_hash.h"
#include "support/error.h"

/** Keeps migration fixtures local to this translation unit. */
namespace {
/** Makes a source range with byte offsets for semantic storage fixtures. */
sun::support::SourceLocation sourceRange(const std::string& file, int begin,
                                         int end) {
  sun::support::SourceLocation position(1, 1, begin, file);
  position.endOffset = end;
  return position;
}

using namespace sun::semantic_analysis::program;
using sun::semantic_analysis::DefinitionKind;
using sun::semantic_analysis::FunctionDeclarationRecord;
using sun::semantic_analysis::VariableDeclarationRecord;

/** Validate a fixture while leaving ownership with its test caller. */
std::unique_ptr<const SemanticUnit> checkProgram(
    std::unique_ptr<const SemanticUnit> program) {
  sun::borrow_checker::BorrowChecker().check(*program);
  return program;
}

using sun::driver::Driver;

/** Exercise the existing analyzer with semantic output enabled. */
std::unique_ptr<const SemanticUnit> analyzeWithSemanticOutput(
    sun::ast::BlockExprAST& syntax, const std::string& hash) {
  auto results = std::make_shared<sun::semantic_analysis::ProgramInterface>();
  sun::semantic_analysis::SemanticAnalyzer analyzer(results);
  return sun::test::analyzeAndBuild(analyzer, syntax, hash);
}

using sun::support::SunError;

/** Parse and prepare syntax exactly once, without semantic analysis. */
std::unique_ptr<sun::ast::BlockExprAST> prepared(const std::string& source) {
  auto parser = sun::parsing::Parser::createStringParser(source);
  auto tree = parser.parseProgram();
  sun::parsing::LoweringPass().run(*tree);
  return tree;
}

/** Return all defined symbols, retaining helpers when optimization is disabled.
 */
std::set<std::string> symbols(llvm::Module& module) {
  std::set<std::string> result;
  for (const auto& function : module) {
    if (!function.isDeclaration()) {
      result.insert(function.getName().str());
    }
  }
  return result;
}

/** Executes forward calls, parameter reads and initialized locals on the new
 * route. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesCompleteProgram) {
  auto driver = Driver::createForJIT();
  auto result = driver->executeString(R"(
    function main() i32 { var result = identity(42); return result; }
    function identity(value: i32) i32 { const saved: i32 = value; return saved; }
  )");
  EXPECT_EQ(std::get<int32_t>(result), 42);
}

/** Existing overload resolution selects the semantic callee before codegen. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesResolvedOverloads) {
  const std::string source = R"(
    function main() i32 { return pick(40i32) + pick(0i64); }
    function pick(value: i32) i32 { return value + 1; }
    function pick(value: i64) i32 { return value + 1; }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("overloads", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** Overload coercion finishes before literal operations become immutable. */
TEST(Tooling_Frontend_ScalarPipeline, RecordsOverloadLiteralCoercion) {
  auto syntax = prepared(R"(
    function main() i32 { return pick(127) + pick(127, 127); }
    function pick(value: i8) i32 { return 40; }
    function pick(left: i8, right: i8) i32 { return 2; }
  )");
  auto checked = checkProgram(analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("overloaded-literals")));
  size_t literals = 0;
  std::vector<DeclarationId> callees;
  for (auto id : checked->tree().ids()) {
    const auto& node = checked->tree().node(id);
    if (node.kind() == SemanticNodeKind::Constant) {
      const auto& value =
          static_cast<const ConstantNode&>(node).constantEvalResult;
      if (value && value->bits == 127) {
        ++literals;
        EXPECT_EQ(checked->types().getTypeRecord(node.type).bitWidth, 8u);
      }
    } else if (node.kind() == SemanticNodeKind::Call) {
      callees.push_back(static_cast<const CallNode&>(node).callee);
    }
  }
  EXPECT_EQ(literals, 3u);
  ASSERT_EQ(callees.size(), 2u);
  EXPECT_NE(callees[0], callees[1]);
}

/** An overload failure remains an analysis error on the selected route. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsUnmatchedOverloadWithoutFallback) {
  const std::string source = R"(
    function pick(value: i8) i32 { return value; }
    function pick(value: i16) i32 { return value; }
    function main() i32 { return pick(1i64); }
  )";
  std::vector<std::string> errors;
  {
    auto driver = Driver::createForAOT();
    try {
      driver->compileString(source, "overloads.sun");
      ADD_FAILURE() << "Expected overload rejection";
    } catch (const SunError& error) {
      errors.push_back(error.getMessage());
    }
  }
  ASSERT_EQ(errors.size(), 1u);
  EXPECT_NE(errors.front().find("No matching overload"), std::string::npos);
}

/** Floating arithmetic and precision changes preserve the existing results. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesFloatingArithmetic) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"var x: f64 = 84.0; return x / 2.0;", 42},
      {"var x: f32 = 21.0f32; return x * 2.0;", 42},
      {"var x: f32 = 40.0f32; x += 2.0f32; return x;", 42},
      {"var x: f32 = 40.0f32; return x + 2.0f64;", 42},
      {"var x: f32 = 16777216.0f32; x -= 16777215.0f64; return x;", 1},
      {"var x = -42.0; return -x;", 42},
      {"return identity(42.0f32);", 42},
      {"return _convert<i32>(_convert<f64>(42u64));", 42},
      {"return _convert<i32>(_convert<f32>(42i32));", 42},
      {"return _convert<u32>(42.75);", 42},
      {"return _convert<f32>(42.75);", 42},
      {"var x: f64 = 0.0; while (x < 7.0) { x += 1.0; } return x * 6.0;", 42},
      {"var x = 1.0; if (x) { return 42; } return 0;", 42},
      {"var x: f32 = 42.0f32; return true ? x : 1.0f64;", 42},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("floating", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(
                      "function identity(value: f32) f64 { return value; } "
                      "function main() i32 { " +
                      body + " }")),
                  expected);
      }
    }
  }
}

/** NaN comparisons and signed zero use explicitly selected float operations. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesFloatingComparisons) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"return (1.0f32 < 2.0f64) ? 42 : 0;", 42},
      {"return (2.0 >= 1.0) ? 42 : 0;", 42},
      {"var zero = 0.0; var n = zero / zero; return (n != n) ? 1 : 42;", 42},
      {"var zero = 0.0; var n = zero / zero; return (n < zero) ? 42 : 1;", 42},
      {"var zero = 0.0; var n = zero / zero; if (n) { return 1; } return 42;",
       42},
      {"var zero = 0.0; return (1.0 / -zero < zero) ? 42 : 1;", 42},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver =
            Driver::createForJIT("floating-comparison", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(
                      "function main() i32 { " + body + " }")),
                  expected);
      }
    }
  }
}

/** Invalid floating operands fail during analysis without reaching codegen. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsInvalidFloatingOperands) {
  for (const auto& body :
       {"return 1.0 + 1;", "return 1 < 2.0;", "return 1.0 % 2.0;",
        "return 1.0 & 2.0;", "var x = 1.0; x %= 2.0; return x;"}) {
    SCOPED_TRACE(body);
    auto syntax = prepared("function main() i32 { " + std::string(body) + " }");
    EXPECT_THROW(
        analyzeWithSemanticOutput(*syntax, sun::support::blake3Hex(body)),
        SunError);
  }
}

/** Numeric bitcasts preserve exact bits instead of converting their value. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesNumericBitcasts) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"return _bitcast<i32>(42.0f32);", 1109917696},
      {"return _bitcast<f32>(1109917696i32);", 42},
      {"return _bitcast<f64>(4631107791820423168u64);", 42},
      {"return _bitcast<i32>(4294967295u32);", -1},
      {"var zero = 0.0f32; return _bitcast<i32>(-zero);", INT32_MIN},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("bitcasts", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(
                      "function main() i32 { " + body + " }")),
                  expected);
      }
    }
  }
}

/** Width mismatches are rejected by analysis before codegen is called. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsInvalidNumericBitcasts) {
  for (const auto& value :
       {"_bitcast<i32>(1.0)", "_bitcast<f32>(1i64)", "_bitcast<i32>(true)"}) {
    auto syntax =
        prepared("function main() i32 { return " + std::string(value) + "; }");
    EXPECT_THROW(
        analyzeWithSemanticOutput(*syntax, sun::support::blake3Hex(value)),
        SunError);
  }
}

/** Character and byte values retain their fixed types and conversion rules. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesCharactersAndBytes) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"return _convert<i32>('*');", 42},
      {"return b'*';", 42},
      {"return _convert<i32>('é');", 233},
      {"return _convert<i32>('😀');", 128512},
      {"var c: char = '*'; c = identity(c); return _convert<i32>(c);", 42},
      {"return identity('a') < 'b' ? 42 : 1;", 42},
      {"return _convert<i32>(_convert<char>(42));", 42},
      {"return b'A' - 23u8;", 42},
      {"return _bitcast<i32>('*');", 42},
      {"var c = '*'; c += _convert<char>(1); return _convert<i32>(c);", 43},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("characters", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(
                      "function identity(value: char) char { return value; } "
                      "function main() i32 { " +
                      body + " }")),
                  expected);
      }
    }
  }
}

/** Character arithmetic and forbidden conversions are rejected in analysis. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsInvalidCharacterOperations) {
  for (const auto& value : {"'a' + 'b'", "'a' == 97", "_convert<f32>('a')",
                            "_convert<char>(1.0)", "_convert<char>(true)"}) {
    auto syntax =
        prepared("function main() i32 { return " + std::string(value) + "; }");
    EXPECT_THROW(
        analyzeWithSemanticOutput(*syntax, sun::support::blake3Hex(value)),
        SunError);
  }
}

/** Nested and reopened modules preserve existing resolution and visibility. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesModuleFunctions) {
  const std::string source = R"(
    module math {
      function hidden(value: i32) i32 { return value + 1; }
      public function increment(value: i32) i32 { return hidden(value); }
      public module nested {
        public function twice(value: i32) i32 { return value * 2; }
      }
    }
    module math {
      public function increment(value: i64) i32 { return value + 2; }
      public function ready() bool { return true; }
    }
    function main() i32 {
      return math.ready() ? math.nested.twice(math.increment(19i32)) + math.increment(0i64) : 0;
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("modules", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** Module visibility errors remain semantic diagnostics on the selected route.
 */
TEST(Tooling_Frontend_ScalarPipeline, RejectsPrivateModuleCall) {
  auto syntax = prepared(R"(
    module internal { function value() i32 { return 42; } }
    function main() i32 { return internal.value(); }
  )");
  EXPECT_THROW(analyzeWithSemanticOutput(
                   *syntax, sun::support::blake3Hex("private-module")),
               SunError);
}

/** Global image values and startup operations retain source ordering. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesScalarGlobals) {
  const std::vector<std::string> sources = {
      "const base = 40; var result = base + 2; function main() i32 { return "
      "result; }",
      "var base = 40; var result = base + 2; function main() i32 { return "
      "result; }",
      "const earlier = later; const later = 42; function main() i32 { return "
      "earlier; }",
      "var count = 0; function next() i32 { count += 1; return count; } "
      "const first = next(); var second = next(); function main() i32 { return "
      "first * 10 + second + 30; }",
      "var result: f32 = 21.0f32; function main() i32 { result *= 2.0f32; "
      "return result; }",
      "module state { var result = 40; public function value() i32 { result += "
      "2; return result; } } "
      "function main() i32 { return state.value(); }",
      "module state { public var result = 40; } function main() i32 { "
      "state.result += 2; return state.result; }",
      "module state { public var result = 0; } function main() i32 { "
      "state.result = 42; return state.result; }",
  };
  for (const auto& source : sources) {
    SCOPED_TRACE(source);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("globals", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
      }
    }
  }
}

/** A direct read of a later startup initializer remains an analysis error. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsInvalidGlobalStartupOrder) {
  auto syntax = prepared(R"(
    var source = 42;
    var first = second;
    var second = source;
    function main() i32 { return first; }
  )");
  EXPECT_THROW(analyzeWithSemanticOutput(
                   *syntax, sun::support::blake3Hex("startup-order")),
               SunError);
}

/** Boolean storage, calls and conversions retain the established bit rules. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesBooleanValues) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"return true;", -1},
      {"return not true;", 0},
      {"return _convert<i32>(true);", 1},
      {"var x: bool = true; x = not x; return x;", 0},
      {"var x: bool = 1; return _convert<i32>(x);", 1},
      {"return _convert<i32>(flip(false));", 1},
      {"return _convert<i32>(bit(3));", 1},
      {"return _convert<i32>(bit(2));", 0},
      {"return _convert<i32>(true < false);", 1},
      {"return _convert<i32>(true < 1);", 1},
      {"return _convert<i32>(1 < true);", 0},
      {"return _convert<i32>(1u32 < true);", 1},
      {"return _convert<i32>(1 == true);", 0},
      {"return _convert<i32>(-1 == true);", 1},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("booleans", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(
                      "function flip(x: bool) bool { return not x; } "
                      "function bit(x: i32) bool { return x; } "
                      "function main() i32 { " +
                      body + " }")),
                  expected);
      }
    }
  }
}

/** Each integer width keeps the comparison selected from its left operand. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesIntegerComparisons) {
  for (const std::string type :
       {"i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64"}) {
    for (const auto& [op, expected] :
         std::vector<std::pair<std::string, int32_t>>{
             {"==", 0}, {"!=", 1}, {"<", 1}, {"<=", 1}, {">", 0}, {">=", 0}}) {
      SCOPED_TRACE(type + op);
      for (bool optimize : {false, true}) {
        auto driver = Driver::createForJIT("comparisons", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(
                      "function compare(x: " + type + ", y: " + type +
                      ") bool { return x " + op +
                      " y; } "
                      "function main() i32 { return _convert<i32>(compare(2, "
                      "3)); }")),
                  expected);
      }
    }
  }
}

/** Boolean type errors are diagnosed by existing handlers before publication.
 */
TEST(Tooling_Frontend_ScalarPipeline, PreservesBooleanDiagnostics) {
  for (const std::string body :
       {"return not 2;", "return -true;", "return ~true;",
        "var x: bool = 2; return 0;", "return 1 / _convert<i32>(1 > 2);"}) {
    SCOPED_TRACE(body);
    std::vector<std::string> messages;
    {
      auto driver = Driver::createForAOT();
      try {
        driver->compileString("function main() i32 { " + body + " }",
                              "boolean-errors.sun");
        ADD_FAILURE() << "Expected rejection";
      } catch (const SunError& error) {
        messages.push_back(error.getMessage());
      }
    }
    ASSERT_EQ(messages.size(), 1u);
    EXPECT_FALSE(messages.front().empty());
  }
}

/** Structured ifs preserve return paths, scoped declarations and assignments.
 */
TEST(Tooling_Frontend_ScalarPipeline, PreservesConditionalStatements) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"if (true) { return 42; } else { return 7; }", 42},
      {"if (false) { return 7; } return 42;", 42},
      {"if (2) { return 42; } else { return 7; }", 42},
      {"var x = 1; if (false) { x = 7; } else { x = 42; } return x;", 42},
      {"if (true) { var x = 42; return x; } else { var x = 7; return x; }", 42},
      {"var x = 42; if (true) { var x = 7; x += 1; } return x;", 42},
      {"if (false) { return 7; } else if (true) { return 42; } else { return "
       "8; }",
       42},
      {"if (true) { if (false) { return 7; } else { return 42; } } else { "
       "return 8; }",
       42},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("branches", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(
                      "function main() i32 { " + body + " }")),
                  expected);
      }
    }
  }
}

/** Ternary arms select a converted value and evaluate only the chosen arm. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesConditionalValues) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"return true ? 42 : 7;", 42},
      {"return 0 ? 7 : 42;", 42},
      {"return false ? fail(0) : 42;", 42},
      {"return true ? 42 : fail(0);", 42},
      {"var x: i8 = 42; return false ? 0 : x;", 42},
      {"return _convert<i32>(false ? true : not false);", 1},
      {"return true ? (false ? 7 : 42) : 8;", 42},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver =
            Driver::createForJIT("conditional-values", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(
                      "function fail(x: i32) i32 { return 1 / x; } function "
                      "main() i32 { " +
                      body + " }")),
                  expected);
      }
    }
  }
}

/** Conditional diagnostics still reject missing return paths and escaped
 * locals. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsInvalidConditionalPaths) {
  for (const std::string body :
       {"if (true) { return 42; }", "if (true) { var x = 1; } return x;"}) {
    auto driver = Driver::createForAOT();
    EXPECT_THROW(driver->compileString("function main() i32 { " + body + " }"),
                 SunError);
  }
}

/** Loop exits target the current loop and preserve for-loop increments. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesStructuredLoops) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"var x = 0; while (x < 42) { x += 1; } return x;", 42},
      {"var x = 42; while (false) { x = 1; } return x;", 42},
      {"var x = 0; for (var i = 0; i < 7; i += 1) { x += 6; } return x;", 42},
      {"var x = 0; for (var i = 0; i < 8; i += 1) { if (i == 0) { continue; } "
       "x += 6; } return x;",
       42},
      {"var x = 0; while (true) { x += 1; if (x == 42) { break; } } return x;",
       42},
      {"var x = 0; var i = 0; while (i < 8) { i += 1; if (i == 1) { continue; "
       "} x += 6; } return x;",
       42},
      {"var x = 0; for (var i = 0; i < 7; i += 1) { while (true) { x += 6; "
       "break; } } return x;",
       42},
      {"while (true) { return 42; } return 7;", 42},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("loops", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(
                      "function main() i32 { " + body + " }")),
                  expected);
      }
    }
  }
}

/** An exit without an enclosing loop fails before semantic publication. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsUnboundLoopExits) {
  for (const std::string exit : {"break", "continue"}) {
    auto driver = Driver::createForAOT();
    EXPECT_THROW(driver->compileString("function main() i32 { " + exit +
                                       "; return 0; }"),
                 SunError);
  }
}

/** A published exit cannot jump into an unrelated loop's control-flow scope. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsForeignLoopTarget) {
  SemanticUnitBuilder builder;
  auto unit = builder.internType(TypeRecord{});
  SourceOrigin origin{builder.addSyntax(sourceRange("loop.sun", 0, 1)), {}, {}};
  auto first = builder.reserveNode(), second = builder.reserveNode();
  auto exit = builder.reserveNode();
  builder.complete(exit, LoopExitNode(unit, ValueCategory::Statement, origin,
                                      second, false));
  auto firstBody = builder.reserveNode(), secondBody = builder.reserveNode();
  builder.complete(firstBody,
                   BlockNode(unit, ValueCategory::Statement, origin, {exit}));
  builder.complete(secondBody,
                   BlockNode(unit, ValueCategory::Statement, origin, {}));
  builder.complete(
      first, LoopNode(unit, ValueCategory::Statement, origin, {}, firstBody));
  builder.complete(
      second, LoopNode(unit, ValueCategory::Statement, origin, {}, secondBody));
  auto body = builder.reserveNode();
  builder.complete(
      body, BlockNode(unit, ValueCategory::Statement, origin, {first, second}));
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = unit;
  FunctionDeclarationRecord function;
  function.name = "main";
  function.type = builder.internType(signature);
  function.definition = DefinitionKind::Executable;
  function.origins = {origin};
  builder.finishFunctionConstruction(builder.reserveDeclaration(), function,
                                     body);
  EXPECT_THROW(checkProgram(builder.publish()), SunError);
}

/** Logical branches skip the unselected operand, including nested calls. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesBooleanShortCircuit) {
  const std::vector<std::pair<std::string, int32_t>> expressions = {
      {"false and danger(0)", 0},
      {"true or danger(0)", 1},
      {"true and false", 0},
      {"false or true", 1},
      {"(false or true) and (true or danger(0))", 1},
      {"not (true and false)", 1},
  };
  for (const auto& [expression, expected] : expressions) {
    SCOPED_TRACE(expression);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("logical", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(
                      "function danger(x: i32) bool { return (1 / x) == 1; } "
                      "function main() i32 { return _convert<i32>(" +
                      expression + "); }")),
                  expected);
      }
    }
  }
}

/** A published loop cannot claim a scalar value that codegen does not produce.
 */
TEST(Tooling_Frontend_ScalarPipeline, RejectsLoopValueBeforeCodegen) {
  SemanticUnitBuilder builder;
  TypeRecord integer;
  integer.kind = TypeKind::Integer;
  integer.bitWidth = 32;
  integer.isSigned = true;
  auto number = builder.internType(integer);
  auto unit = builder.internType(TypeRecord{});
  SourceOrigin origin{
      builder.addSyntax(sourceRange("loop-value.sun", 0, 1)), {}, {}};
  auto loopBody = builder.reserveNode();
  builder.complete(loopBody,
                   BlockNode(unit, ValueCategory::Statement, origin, {}));
  auto loop = builder.reserveNode();
  builder.complete(
      loop, LoopNode(number, ValueCategory::Value, origin, {}, loopBody));
  auto ret = builder.reserveNode();
  builder.complete(ret,
                   ReturnNode(unit, ValueCategory::Statement, origin, loop));
  auto body = builder.reserveNode();
  builder.complete(body,
                   BlockNode(unit, ValueCategory::Statement, origin, {ret}));
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = number;
  FunctionDeclarationRecord function;
  function.name = "main";
  function.type = builder.internType(signature);
  function.definition = DefinitionKind::Executable;
  function.origins = {origin};
  builder.finishFunctionConstruction(builder.reserveDeclaration(), function,
                                     body);
  EXPECT_THROW(checkProgram(builder.publish()), SunError);
}

/** Module calls preserve explicit void results and function fallthrough. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesModuleVoidFunctions) {
  {
    auto driver = Driver::createForJIT();
    auto result = driver->executeString(
        "module work { public function done() void { return; } } "
        "function main() void { work.done(); }");
    EXPECT_TRUE(std::holds_alternative<sun::driver::VoidValue>(result));
  }
}

/** Void calls and implicit fallthrough produce verified void functions. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesVoidFunctions) {
  auto driver = Driver::createForJIT();
  auto result = driver->executeString(
      "function main() void { done(); } function done() void { return; }");
  EXPECT_TRUE(std::holds_alternative<sun::driver::VoidValue>(result));
}

/** Owned output survives the syntax and analysis session and emits in distinct
 * contexts. */
TEST(Tooling_Frontend_ScalarPipeline, OwnsOutputAcrossContexts) {
  auto syntax = prepared(
      "function main() i32 { var small: u8 = 7; var x: i64 = "
      "_convert<i64>(small); x += 1; "
      "x /= 2; x %= 3; return ~(x << 3) + -2; "
      "}");

  auto program =
      analyzeWithSemanticOutput(*syntax, sun::support::blake3Hex("fixture"));
  syntax.reset();
  auto ids = program->tree().ids();
  const auto* original = program.get();
  auto checked = checkProgram(std::move(program));
  EXPECT_EQ(checked.get(), original);
  sun::codegen::CodegenContext firstContext("first", nullptr),
      secondContext("second", nullptr);
  auto& first = *firstContext.mainModule;
  auto& second = *secondContext.mainModule;
  sun::codegen::CodegenVisitor firstVisitor(firstContext),
      secondVisitor(secondContext);
  firstVisitor.codegen(*checked);
  secondVisitor.codegen(*checked);
  firstVisitor.finalizeDebugInfo();
  secondVisitor.finalizeDebugInfo();
  EXPECT_EQ(firstVisitor.state().activeProgram, nullptr);
  EXPECT_EQ(secondVisitor.state().activeProgram, nullptr);
  EXPECT_FALSE(llvm::verifyModule(first, &llvm::errs()));
  EXPECT_FALSE(llvm::verifyModule(second, &llvm::errs()));
  ASSERT_NE(first.getFunction("main")->getSubprogram(), nullptr);
  EXPECT_EQ(first.getFunction("main")->getSubprogram()->getLine(), 1u);
  EXPECT_NE(first.getFunction("main")->getFunctionType(),
            second.getFunction("main")->getFunctionType());
  EXPECT_EQ(ids, checked->tree().ids());
  for (auto id : ids) {
    EXPECT_FALSE(checked->transfersOwnership(id));
    EXPECT_FALSE(checked->suppressesCleanup(id));
  }
}

/** Original declaration identities retain the driver's external spelling.
 */
TEST(Tooling_Frontend_ScalarPipeline, PreservesSymbolsAndScalarABI) {
  const std::string source = R"(
    function first(value: i64) i64 { var local = value; return local; }
    function narrow(value: i8) i16 { return value; }
    function second() i64 { return first(narrow(4)); }
    function main() i32 { return second(); }
  )";
  std::string artifactHash;
  auto baseline = Driver::createForAOT("old", "", false, false, 0);
  /** Supply identical artifact identity inputs to the driver and direct
   * stage invocation. */
  auto analysis = baseline->compileString(source, "scalar-symbols.sun");
  ASSERT_NE(analysis.semanticUnit, nullptr);
  const auto& program = *analysis.semanticUnit;
  for (auto id : program.declarations().ids()) {
    const auto& declaration = program.declarations().getDefinedRecord(id);
    if (declaration.name == "first") {
      artifactHash = declaration.bundleHash;
    }
  }
  auto syntax = prepared(source);
  auto checked = checkProgram(analyzeWithSemanticOutput(*syntax, artifactHash));
  sun::codegen::CodegenContext context("new", nullptr);
  auto& migrated = *context.mainModule;
  sun::codegen::CodegenVisitor visitor(context);
  visitor.codegen(*checked);
  visitor.finalizeDebugInfo();
  EXPECT_EQ(symbols(migrated), symbols(baseline->getModule()));
  for (const auto& symbol : symbols(migrated)) {
    auto* a = migrated.getFunction(symbol);
    auto* b = baseline->getModule().getFunction(symbol);
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(a->arg_size(), b->arg_size());
    EXPECT_EQ(a->getCallingConv(), b->getCallingConv());
    EXPECT_EQ(a->getReturnType()->getIntegerBitWidth(),
              b->getReturnType()->getIntegerBitWidth());
    for (size_t i = 0; i < a->arg_size(); ++i) {
      EXPECT_EQ(a->getArg(i)->getType()->getIntegerBitWidth(),
                b->getArg(i)->getType()->getIntegerBitWidth());
    }
  }
}

/** Rank-erased array parameters use the checked semantic pipeline. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesArrayViewParameters) {
  auto driver = Driver::createForJIT();
  auto result = driver->executeString(
      "function first(x: const ref array<i32>) i32 { return x[0]; } "
      "function main() i32 { var x = [42]; return first(x); }");
  EXPECT_EQ(std::get<int32_t>(result), 42);
}

/** Inferred named function values retain their selected callable signature. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesInferredFunctionValues) {
  auto driver = Driver::createForJIT();
  auto result = driver->executeString(
      "function identity(x: i32) i32 { return x; } "
      "function main() i32 { var f = identity; return f(42); }");
  EXPECT_EQ(std::get<int32_t>(result), 42);
}

/** Debug builds describe scalar storage directly from semantic declarations. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesSemanticDebugMetadata) {
  auto driver = Driver::createForAOT("debug", "", true, false);
  driver->compileString(R"(
    function identity(input: u16) i32 {
      var local = input;
      if (true) { var nested: f32 = 2.0f32; local += _convert<u16>(nested); }
      return local;
    }
    function main() i32 { return identity(40); }
  )",
                        "semantic-debug.sun");
  EXPECT_NE(driver->getModule().getFunction("main")->getSubprogram(), nullptr);
  EXPECT_FALSE(llvm::verifyModule(driver->getModule(), &llvm::errs()));
  std::string metadata;
  llvm::raw_string_ostream output(metadata);
  driver->getModule().print(output, nullptr);
  EXPECT_NE(metadata.find("name: \"input\", arg: 1"), std::string::npos);
  EXPECT_NE(metadata.find("name: \"local\""), std::string::npos);
  EXPECT_NE(metadata.find("name: \"nested\""), std::string::npos);
  EXPECT_NE(metadata.find("DILexicalBlock"), std::string::npos);
  EXPECT_NE(metadata.find("name: \"u16\", size: 16, encoding: DW_ATE_unsigned"),
            std::string::npos);
}

/** A selected semantic failure must not retry the old analyzer. */
TEST(Tooling_Frontend_ScalarPipeline, DoesNotFallbackAfterAnalysisFailure) {
  auto driver = Driver::createForAOT();
  EXPECT_THROW(driver->compileString("function main() i32 { return absent; }"),
               SunError);
  EXPECT_EQ(driver->getModule().getFunction("main"), nullptr);
}

/** Recursive signatures are reserved before bodies and generate valid calls. */
TEST(Tooling_Frontend_ScalarPipeline, CompilesMutualRecursion) {
  auto driver = Driver::createForAOT();
  driver->compileString(
      "function first(x: i32) i32 { return second(x); } "
      "function second(x: i32) i32 { return first(x); }");
  EXPECT_FALSE(llvm::verifyModule(driver->getModule(), &llvm::errs()));
}

/** Checking rejects an initialized-storage violation even in published storage.
 */
TEST(Tooling_Frontend_ScalarPipeline, RejectsUninitializedRead) {
  SemanticUnitBuilder builder;
  TypeRecord integer;
  integer.kind = TypeKind::Integer;
  integer.bitWidth = 32;
  integer.isSigned = true;
  auto type = builder.internType(integer);
  auto unit = builder.internType(TypeRecord{});
  auto source = builder.addSyntax(sourceRange("fixture.sun", 0, 1));
  SourceOrigin origin{source, {}, {}};
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = type;
  auto function = builder.reserveDeclaration();
  VariableDeclarationRecord variable;
  variable.name = "x";
  variable.type = type;
  variable.owner = function;
  variable.origins = {origin};
  auto local = builder.reserveDeclaration();
  builder.defineDeclaration(local, variable);
  auto storage = builder.reserveNode();
  builder.complete(storage,
                   StorageNode(type, ValueCategory::Storage, origin, local));
  auto load = builder.reserveNode();
  builder.complete(load, LoadNode(type, ValueCategory::Value, origin, storage));
  auto ret = builder.reserveNode();
  builder.complete(ret,
                   ReturnNode(unit, ValueCategory::Statement, origin, load));
  auto block = builder.reserveNode();
  builder.complete(block,
                   BlockNode(unit, ValueCategory::Statement, origin, {ret}));
  FunctionDeclarationRecord record;
  record.name = "main";
  record.type = builder.internType(signature);
  record.definition = DefinitionKind::Executable;
  record.origins = {origin};
  builder.finishFunctionConstruction(function, record, block);
  auto program = builder.publish();
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** Build a published conversion fixture independently of semantic analysis.
 * For example, omit the bit operation to exercise the checked-stage boundary.
 * @param operation Selected bit operation, or absent for incomplete output.
 * @param exactConstant Whether the constant has resolved bits instead of text.
 * @param narrowing Whether the conversion narrows while claiming to widen.
 * @return Published storage to validate before granting access to codegen.
 */
std::unique_ptr<const SemanticUnit> conversionFixture(
    std::optional<IntegerConversion> operation, bool exactConstant = true,
    bool narrowing = false) {
  SemanticUnitBuilder builder;
  TypeRecord integer;
  integer.kind = TypeKind::Integer;
  integer.bitWidth = 32;
  integer.isSigned = true;
  auto narrow = builder.internType(integer);
  integer.bitWidth = 64;
  auto wide = builder.internType(integer);
  const auto from = narrowing ? wide : narrow;
  const auto to = narrowing ? narrow : wide;
  auto unit = builder.internType(TypeRecord{});
  auto source = builder.addSyntax(sourceRange("fixture.sun", 0, 1));
  SourceOrigin origin{source, {}, {}};
  auto literal = builder.reserveNode();
  ConstantNode constant(from, ValueCategory::Value, origin);
  if (exactConstant) {
    constant.constantEvalResult =
        ConstantEvalResult{from, ConstantEvalResultKind::Integer, 1, {}, {}};
  } else {
    constant.spelling = "1";
  }
  builder.complete(literal, constant);
  auto conversion = builder.reserveNode();
  ConvertNode converted(to, ValueCategory::Value, origin, literal,
                        ConversionKind::WidenNumeric);
  converted.integerConversion = operation;
  builder.complete(conversion, converted);
  auto ret = builder.reserveNode();
  builder.complete(
      ret, ReturnNode(unit, ValueCategory::Statement, origin, conversion));
  auto block = builder.reserveNode();
  builder.complete(block,
                   BlockNode(unit, ValueCategory::Statement, origin, {ret}));
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = to;
  FunctionDeclarationRecord record;
  record.name = "main";
  record.type = builder.internType(signature);
  record.definition = DefinitionKind::Executable;
  record.origins = {origin};
  auto function = builder.reserveDeclaration();
  builder.finishFunctionConstruction(function, record, block);
  return builder.publish();
}

/** A published narrowing cannot masquerade as a widening conversion. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsInvalidWidening) {
  EXPECT_THROW(
      checkProgram(conversionFixture(IntegerConversion::Truncate, true, true)),
      SunError);
}

/** Codegen cannot receive a conversion whose representation is unselected. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsUnselectedBitConversion) {
  EXPECT_THROW(checkProgram(conversionFixture(std::nullopt)), SunError);
}

/** Codegen cannot receive unresolved constant spelling to parse. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsUnresolvedConstant) {
  EXPECT_THROW(
      checkProgram(conversionFixture(IntegerConversion::SignExtend, false)),
      SunError);
}

/** The selected operation must agree with the source and result widths. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsInconsistentBitConversion) {
  EXPECT_THROW(checkProgram(conversionFixture(IntegerConversion::Truncate)),
               SunError);
}

/** Results and type lowering reject identifiers belonging to another program.
 */
TEST(Tooling_Frontend_ScalarPipeline, RejectsForeignIds) {
  auto syntax = prepared("function main() i32 { return 1; }");
  auto first = checkProgram(
      analyzeWithSemanticOutput(*syntax, sun::support::blake3Hex("first")));
  syntax = prepared("function main() i32 { return 1; }");
  auto second = checkProgram(
      analyzeWithSemanticOutput(*syntax, sun::support::blake3Hex("second")));
  EXPECT_THROW(first->transfersOwnership(second->tree().ids().front()),
               SunError);
  llvm::LLVMContext context;
  sun::codegen::LLVMTypeResolver resolver(context);
  auto foreignType = second->declarations()
                         .getDefinedRecord(second->declarations().ids().front())
                         .getType();
  EXPECT_THROW(resolver.resolveDirectFunctionSignature(*first, foreignType),
               SunError);
}

/** Migrated errors retain the old analyzer's diagnostic and source location. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesDiagnostics) {
  const std::vector<std::string> sources = {
      "function main() i32 { return absent; }",
      "function main() i32 { return 1 / absent; }",
      "function f() void {} function main() i32 { return 1 % f(); }",
      "function main() i32 { const x = 1; x /= absent; return x; }",
      "function main() i32 { var x: i8 = 1; x %= 1i16; return x; }",
      "function main() i32 { return _convert<u8>(absent); }",
      "function f() void {} function main() i32 { return _convert<i32>(f()); }",
      "function main() i32 { return 256u8; }",
      "function main() i32 { return -1u8; }",
      "function main() i32 { var x = 1u32; return -x; }",
      "function main() i32 { var x: u8 = 256; return x; }",
      "function main() i32 { var x: u8 = 1; x += 256; return x; }",
      "function main() i32 { const x = 1; x += 2; return x; }",
      "function main() i32 { const x = 1; x <<= absent; return x; }",
      "function main() i32 { var x: i8 = 1; x += 128; return x; }",
      "function main() i32 { var x: i8 = 1; x += 1i16; return x; }",
      "function main() i32 { var x = 1; x >>= 1i64; return x; }",
      "function main() i32 { missing += 1; return 0; }",
      "function main() i32 { var x = 1; x *= missing; return x; }",
      "function f() void {} function main() i32 { var x = 1; x += f(); return "
      "x; }",
      "function main() i32 { return 128i8; }",
      "function main() i32 { return -129i8; }",
      "function main() i32 { return 32768i16; }",
      "function main() i32 { var x: i8 = 128; return x; }",
      "function main() i32 { var x: i8 = 1; x = 128; return x; }",
      "function f(x: i8) i32 { return x; } function main() i32 { return "
      "f(128); }",
      "function f(x: i8) i32 { return x; } function main() i32 { return "
      "f(1i32); }",
      "function main() i32 { const x = 1; x = 2; return x; }",
      "function main() i32 { var x = 1; x = 2i64; return x; }",
      "function main() i32 { var x = 1; x = absent; return x; }",
      "function main() i32 { missing = 1; return 0; }",
      "function f() void {} function main() i32 { var x = 1; x = f(); return "
      "x; }",
      "function main() i32 { return -absent; }",
      "function main() i32 { return ~absent; }",
      "function main() i32 { return 1 << absent; }",
      "function f() void {} function main() i32 { return -f(); }",
      "function f() void {} function main() i32 { return ~f(); }",
      "function main() i32 { var x: i32 = -2147483649; return x; }",
      "function main() i32 { return 9223372036854775808i64; }",
      "function f() i64 { return; }",
      "function main() i32 { var x: i32 = 2147483648; return x; }",
      "function f(x: i32) i32 { return x; } function main() i32 { return "
      "f(42i64); }",
      "function f(x: i64) i64 { return x; } function main() i32 { return f(); "
      "}",
      "function f() void {} function main() i32 { var x: i64 = f(); return 1; "
      "}",
      "function main() i32 { return absent(); }",
      "function f(x: i32) i32 { return x; } function main() i32 { return f(); "
      "}",
      "function main() i32 { var x = 1; }",
      "function main() i32 { return; }",
      "function main() i32 { return 2147483648i32; }",
      "function f() void {} function main() i32 { var x = f(); return 1; }",
      "function f() void {} function main() i32 { return f(); }",
      "function f(x: i32) i32 { return x; } function g() void {} function "
      "main() i32 { return f(g()); }",

  };
  for (const auto& source : sources) {
    SCOPED_TRACE(source);
    std::vector<std::string> messages;
    std::vector<std::string> positions;
    for (bool optimize : {false, true}) {
      auto driver = Driver::createForAOT("diagnostics", "", false, optimize);
      try {
        driver->compileString(source, "scalar-diagnostics.sun");
        ADD_FAILURE() << "Expected rejection";
        messages.push_back("accepted");
        positions.push_back("");
      } catch (const SunError& error) {
        messages.push_back(error.getMessage());
        positions.push_back(
            error.getLocation() ? error.getLocation()->toString() : "");
      }
    }
    ASSERT_EQ(messages.size(), 2u);
    EXPECT_FALSE(messages.front().empty());
    EXPECT_EQ(messages.front(), messages.back());
    ASSERT_EQ(positions.size(), 2u);
    EXPECT_EQ(positions.front(), positions.back());
  }
}

/** Check integer operations against their expected JIT results. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesIntegerOperations) {
  const std::vector<std::pair<std::string, int32_t>> cases = {
      {"return 20 + 22;", 42},
      {"return 50 - 8;", 42},
      {"return 6 * 7;", 42},
      {"return 63 & 42;", 42},
      {"return 40 | 2;", 42},
      {"return 43 ^ 1;", 42},
      {"return 2147483647 + 1;", INT32_MIN},
      {"return (3 + 4) * (8 - 2);", 42},
      {"var x = 20; return x + x + 2;", 42},
      {"var x: i64 = 4294967296; return x + 42;", 42},
      {"var x: i64 = -9223372036854775808i64; return x - 1;", -1},
      {"var x: i64 = 9223372036854775807i64; return x * 2;", -2},
      {"var x: i64 = 4294967296; return (x | 43) ^ 1;", 42},
      {"var x: i64 = 4294967296; return (x + 42) & 255;", 42},
  };
  for (const auto& [body, expected] : cases) {
    SCOPED_TRACE(body);
    {
      auto driver = Driver::createForJIT();
      auto result =
          driver->executeString("function main() i32 { " + body + " }");
      EXPECT_EQ(std::get<int32_t>(result), expected);
    }
  }
}

/** Calls and locals retain wide values and sign-extend narrow arguments. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesWideCallsAndLocals) {
  const std::string source = R"(
    function wide(x: i64, y: i32) i64 {
      var local: i64 = y;
      return x + local;
    }
    function main() i32 {
      var narrow = -2i32;
      var inferred = 4294967296;
      return wide(inferred, narrow) + 44;
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Literal context and nested arithmetic preserve the existing width rules. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesIntegerLiteralContext) {
  const std::vector<std::string> bodies = {
      "var x: i64 = 2147483647 + 1; return x - 2147483606i64;",
      "var x: i64 = (2147483647 + 1) + 0; return x - 2147483606i64;",
      "return identity(2147483647 + 1) - 2147483606i64;",
      "var x: i64 = 4294967296; return 42 + x;",
      "return identity(4294967338);",
      "var x = -2i32; return identity(x) + 44;",
  };
  for (const auto& body : bodies) {
    SCOPED_TRACE(body);
    std::vector<int32_t> results;
    {
      auto driver = Driver::createForJIT();
      results.push_back(std::get<int32_t>(driver->executeString(
          "function identity(x: i64) i64 { return x; } function main() i32 { " +
          body + " }")));
    }
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results.front(), 42);
  }
}

/** Unary operations preserve signed widths, wrapping, and parameter reads. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesSignedUnaryOperations) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"return -42;", -42},
      {"var x = -42; return -x;", 42},
      {"var x = 41; return ~x;", -42},
      {"var x = -2147483648i32; return -x;", INT32_MIN},
      {"var x: i64 = -9223372036854775808i64; return -x >> 63;", -1},
      {"var x: i64 = 4294967296; return ~x;", -1},
      {"return -identity(-42);", 42},
      {"return ~~identity(42);", 42},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("unary", false, optimize);
        auto result = driver->executeString(
            "function identity(x: i32) i32 { return x; } function main() i32 "
            "{ " +
            body + " }");
        EXPECT_EQ(std::get<int32_t>(result), expected);
      }
    }
  }
}

/** Shift counts are masked after operands widen, including negative counts. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesMaskedSignedShifts) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"return 21 << 1;", 42},
      {"return 84 >> 1;", 42},
      {"var x = -84; return x >> 1;", -42},
      {"var count = 32; return 42 << count;", 42},
      {"var count = 33; return 21 << count;", 42},
      {"var count = -1; return 1 << count;", INT32_MIN},
      {"var count = -1; return -2 >> count;", -1},
      {"var count: i64 = 64; return 42i64 << count;", 42},
      {"var count: i64 = 65; return 21i64 << count;", 42},
      {"var count: i64 = -1; return -2i64 >> count;", -1},
      {"var x: i64 = 4294967296; return x >> 32;", 1},
      {"var count: i64 = 32; return (1 << count) >> 32;", 1},
      {"var x = 1; return (x << 32i64) >> 32;", 1},
      {"return (identity(21) << identity(1));", 42},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("shifts", false, optimize);
        auto result = driver->executeString(
            "function identity(x: i32) i32 { return x; } function main() i32 "
            "{ " +
            body + " }");
        EXPECT_EQ(std::get<int32_t>(result), expected);
      }
    }
  }
}

/** An untyped shift value keeps its inferred width when the count is typed. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesShiftLiteralInference) {
  const std::string source =
      "function shifted(count: i64) i64 { var result = 1 << count; return "
      "result; } "
      "function main() i32 { return shifted(32) >> 32; }";
  auto syntax = prepared(source);
  auto checked = checkProgram(analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("shift-inference")));
  bool foundLiteral = false;
  for (auto id : checked->tree().ids()) {
    const auto& node = checked->tree().node(id);
    if (node.kind() == SemanticNodeKind::Constant &&
        static_cast<const ConstantNode&>(node).constantEvalResult &&
        static_cast<const ConstantNode&>(node).constantEvalResult->bits == 1) {
      foundLiteral = true;
      EXPECT_EQ(checked->types().getTypeRecord(node.type).bitWidth, 32u);
    }
  }
  EXPECT_TRUE(foundLiteral);
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 1);
}

}  // namespace

/** Replacement preserves parameter storage, literal context and evaluation
 * order. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesScalarAssignments) {
  const std::string source = R"(
    function update(value: i32) i32 { value = value + 1; return value; }
    function main() i32 {
      var small = 1;
      small = update(small);
      var large: i64 = 0;
      large = 2147483648;
      large = large + small;
      large = large - 2147483608;
      return large;
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("assignment", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** A producer cannot bypass constant protection by publishing a replacement. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsPublishedConstantReplacement) {
  SemanticUnitBuilder builder;
  TypeRecord integer;
  integer.kind = TypeKind::Integer;
  integer.bitWidth = 32;
  integer.isSigned = true;
  auto type = builder.internType(integer);
  auto unit = builder.internType(TypeRecord{});
  SourceOrigin origin{
      builder.addSyntax(sourceRange("fixture.sun", 0, 1)), {}, {}};
  auto function = builder.reserveDeclaration();
  VariableDeclarationRecord variable;
  variable.name = "x";
  variable.type = type;
  variable.owner = function;
  variable.isConst = true;
  variable.origins = {origin};
  auto local = builder.reserveDeclaration();
  builder.defineDeclaration(local, variable);
  auto storage = builder.reserveNode();
  builder.complete(storage,
                   StorageNode(type, ValueCategory::Storage, origin, local));
  auto value = builder.reserveNode();
  builder.complete(value,
                   ConstantNode(type, ValueCategory::Value, origin, "1"));
  auto initialize = builder.reserveNode();
  builder.complete(initialize, AssignNode(unit, ValueCategory::Statement,
                                          origin, storage, value, true));
  auto replace = builder.reserveNode();
  builder.complete(replace, AssignNode(unit, ValueCategory::Statement, origin,
                                       storage, value, false));
  auto block = builder.reserveNode();
  builder.complete(block, BlockNode(unit, ValueCategory::Statement, origin,
                                    {initialize, replace}));
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = unit;
  FunctionDeclarationRecord record;
  record.name = "f";
  record.type = builder.internType(signature);
  record.definition = DefinitionKind::Executable;
  record.origins = {origin};
  builder.finishFunctionConstruction(function, record, block);
  EXPECT_THROW(checkProgram(builder.publish()), SunError);
}

/** Narrow operations retain signed wrapping, masked counts and literal context.
 */
TEST(Tooling_Frontend_ScalarPipeline, PreservesNarrowSignedOperations) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"return 127i8 + 1i8;", -128},
      {"return 32767i16 + 1i16;", -32768},
      {"var x = -128i8; return -x;", -128},
      {"var x = -32768i16; return -x;", -32768},
      {"return ~0i8;", -1},
      {"return 1i8 << 8i8;", 1},
      {"return -128i8 >> -1i8;", -1},
      {"return 1i16 << 16i16;", 1},
      {"return -32768i16 >> 15i16;", -1},
      {"return 127i8 + 1i16;", 128},
      {"return -1i8 + 43i64;", 42},
      {"var x: i8 = 1; x = 42; return x;", 42},
      {"var x: i16 = 32767; x = x - 32725; return x;", 42},
      {"return narrow(42);", 42},
      {"return narrow(-128);", -128},
      {"return widen(-1i8);", -1},
      {"return truncate(255);", -1},
      {"return 1 << 8i8;", 256},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("narrow", false, optimize);
        auto result = driver->executeString(
            "function narrow(x: i8) i8 { return x; } "
            "function widen(x: i16) i16 { return x; } "
            "function truncate(x: i32) i8 { return x; } "
            "function main() i32 { " +
            body + " }");
        EXPECT_EQ(std::get<int32_t>(result), expected);
      }
    }
  }
}

/** Each supported compound operator preserves signed widths and literal
 * context. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesCompoundAssignments) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"var x: TYPE = 40; x += 2; return x;", 42},
      {"var x: TYPE = 44; x -= 2; return x;", 42},
      {"var x: TYPE = 21; x *= 2; return x;", 42},
      {"var x: TYPE = 63; x &= 42; return x;", 42},
      {"var x: TYPE = 40; x |= 2; return x;", 42},
      {"var x: TYPE = 43; x ^= 1; return x;", 42},
      {"var x: TYPE = 21; x <<= 1; return x;", 42},
      {"var x: TYPE = -84; x >>= 1; return x;", -42},
      {"var x: TYPE = 21; x += x; return x;", 42},
      {"var x: TYPE = 40; x += next(1); return x;", 42},
  };
  for (const std::string type : {"i8", "i16", "i32", "i64"}) {
    for (auto [body, expected] : bodies) {
      body.replace(body.find("TYPE"), 4, type);
      SCOPED_TRACE(body);
      for (bool optimize : {false, true}) {
        {
          auto driver = Driver::createForJIT("compound", false, optimize);
          auto result = driver->executeString(
              "function next(x: i8) i8 { x += 1; return x; } "
              "function main() i32 { " +
              body + " }");
          EXPECT_EQ(std::get<int32_t>(result), expected);
        }
      }
    }
  }
}

/** Compound shifts mask counts at the target width, and arithmetic wraps. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesCompoundWrappingAndShifts) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"var x = 127i8; x += 1; return x;", -128},
      {"var x = -128i8; x -= 1; return x;", 127},
      {"var x = 32767i16; x += 1; return x;", -32768},
      {"var x = 64i8; x *= 2; return x;", -128},
      {"var x = 1i8; x <<= 8; return x;", 1},
      {"var x = -128i8; x >>= -1; return x;", -1},
      {"var x = 1i16; x <<= 17; return x;", 2},
      {"var x = -32768i16; x >>= -1; return x;", -1},
      {"var x = 1i32; x <<= 33; return x;", 2},
      {"var x = 1i64; x <<= 65i8; return x;", 2},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("compound", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(
                      "function main() i32 { " + body + " }")),
                  expected);
      }
    }
  }
}

/** Unsupported array slices retain their diagnostic through semantic analysis.
 */
TEST(Tooling_Frontend_ScalarPipeline, RejectsCompoundArraySlices) {
  const std::string source =
      "function main() i32 { var x = [1, 2]; x[0:1] += 1; return 0; }";
  auto syntax = prepared(source);
  auto driver = sun::driver::Driver::createForJIT();
  try {
    driver->executeString(source);
    FAIL() << "Array slice assignment must be rejected";
  } catch (const std::exception& error) {
    EXPECT_NE(std::string(error.what())
                  .find("Array slicing (a:b) not yet implemented"),
              std::string::npos);
  }
}

/** Unsigned values retain their full range, wrapping and source extension mode.
 */
TEST(Tooling_Frontend_ScalarPipeline, PreservesUnsignedIntegers) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"return 255u8 + 1u8;", 0},
      {"return 65535u16 + 1u16;", 0},
      {"return 4294967295u32 + 1u32;", 0},
      {"return 18446744073709551615u64 + 1u64;", 0},
      {"return 18446744073709551615;", -1},
      {"return ~0u8;", -1},
      {"return ~0u64;", -1},
      {"var x = 255u8; x >>= 1; return x;", 127},
      {"var x = 65535u16; x >>= 1; return x;", 32767},
      {"return 4294967295u32 >> 31;", 1},
      {"return 18446744073709551615u64 >> 63;", 1},
      {"return 255u8 >> -1i8;", 1},
      {"return 1u8 << 8;", 256},
      {"return 1u8 << 8u8;", 1},
      {"return -1i8 + 0u64;", -1},
      {"return 255u8 + 0i64;", 255},
      {"return -128i8 >> 1u16;", -64},
      {"return 128u8 >> 1i16;", 64},
      {"return widen(255u8);", 255},
      {"return signed(18446744073709551615u64);", -1},
      {"var x: u8 = 1; x += 41; return x;", 42},
      {"var x: u8 = 255; x *= 2; return x;", -2},
      {"var x: u64 = -1; return x >> 63;", 1},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("unsigned", false, optimize);
        auto result = driver->executeString(
            "function widen(x: i64) i64 { return x; } "
            "function signed(x: i64) i64 { return x; } "
            "function main() i32 { " +
            body + " }");
        EXPECT_EQ(std::get<int32_t>(result), expected);
      }
    }
  }
}

/** Explicit conversions preserve every integer width and source signedness. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesExplicitIntegerConversions) {
  for (const std::string sourceType :
       {"i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64"}) {
    for (const std::string targetType :
         {"i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64"}) {
      const auto source = "function convert(x: " + sourceType +
                          ") i32 { "
                          "var converted = _convert<" +
                          targetType +
                          ">(x); "
                          "return _convert<i32>(converted); } "
                          "function main() i32 { return convert(_convert<" +
                          sourceType + ">(-1)); }";
      SCOPED_TRACE(source);
      const std::vector<std::string> names = {"i8", "i16", "i32", "i64",
                                              "u8", "u16", "u32", "u64"};
      const int32_t expected[][8] = {
          {-1, -1, -1, -1, 255, 65535, -1, -1},
          {-1, -1, -1, -1, 255, 65535, -1, -1},
          {-1, -1, -1, -1, 255, 65535, -1, -1},
          {-1, -1, -1, -1, 255, 65535, -1, -1},
          {-1, 255, 255, 255, 255, 255, 255, 255},
          {-1, -1, 65535, 65535, 255, 65535, 65535, 65535},
          {-1, -1, -1, -1, 255, 65535, -1, -1},
          {-1, -1, -1, -1, 255, 65535, -1, -1}};
      const auto from =
          std::find(names.begin(), names.end(), sourceType) - names.begin();
      const auto to =
          std::find(names.begin(), names.end(), targetType) - names.begin();
      for (bool optimize : {false, true}) {
        auto driver = Driver::createForJIT("conversion", false, optimize);
        EXPECT_EQ(std::get<int32_t>(driver->executeString(source)),
                  expected[from][to]);
      }
    }
  }
}

/** Invalid explicit conversions are diagnosed by the semantic analyzer. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsInvalidExplicitConversions) {
  for (const auto& source :
       {"function main() i32 { return _convert<i32>(); }",
        "function main() i32 { return _convert<i32>(1, 2); }",
        "function main() i32 { return _convert<i32>([1]); }"}) {
    auto driver = Driver::createForJIT();
    EXPECT_THROW(driver->compileString(source), SunError) << source;
  }
}

/** Division and remainder retain the left operand's signedness after widening.
 */
TEST(Tooling_Frontend_ScalarPipeline, PreservesIntegerDivision) {
  const std::vector<std::pair<std::string, int32_t>> bodies = {
      {"return -7i8 / 2u16;", -3},
      {"return -7i8 % 2u16;", -1},
      {"return 255u8 / -1i16;", 0},
      {"return 255u8 % -1i16;", 255},
      {"return -7i32 / 2u32;", -3},
      {"return 4294967295u32 / 2i32;", 2147483647},
      {"return 18446744073709551615u64 % 2i64;", 1},
  };
  for (const auto& [body, expected] : bodies) {
    SCOPED_TRACE(body);
    for (bool optimize : {false, true}) {
      {
        auto driver = Driver::createForJIT("division", false, optimize);
        auto result =
            driver->executeString("function main() i32 { " + body + " }");
        EXPECT_EQ(std::get<int32_t>(result), expected);
      }
    }
  }
}

/** Runtime operands preserve division and compound updates at every width. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesDivisionWidths) {
  for (const std::string type :
       {"i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64"}) {
    for (const std::string op : {"/", "%", "/=", "%="}) {
      SCOPED_TRACE(type + op);
      const std::string body = op.size() == 2 ? "a " + op + " b; return a;"
                                              : "return a " + op + " b;";
      for (bool optimize : {false, true}) {
        {
          auto driver =
              Driver::createForJIT("division_widths", false, optimize);
          auto result = driver->executeString(
              "function apply(a: " + type + ", b: " + type + ") " + type +
              " { " + body + " } function main() i32 { return apply(85, 2); }");
          EXPECT_EQ(std::get<int32_t>(result), op.front() == '/' ? 42 : 1);
        }
      }
    }
  }
}

/** Semantic entry points require a checked program and reject foreign callable
 * IDs. */
TEST(Tooling_Frontend_ScalarPipeline, UsesExistingGeneratorContracts) {
  auto syntax = prepared("function main() i32 { return 42; }");
  auto checked = checkProgram(
      analyzeWithSemanticOutput(*syntax, sun::support::blake3Hex("generator")));
  syntax = prepared("function main() i32 { return 42; }");
  auto foreign =
      analyzeWithSemanticOutput(*syntax, sun::support::blake3Hex("foreign"));
  sun::codegen::CodegenContext context("contracts", nullptr);
  sun::codegen::CodegenVisitor visitor(context);
  EXPECT_THROW(visitor.codegen(checked->tree().ids().front()), SunError);
  visitor.codegen(*checked);
  visitor.finalizeDebugInfo();
  for (auto id : checked->declarations().ids()) {
    EXPECT_EQ(visitor.functionRegistry().lookupFunctionById(id),
              context.mainModule->getFunction("main"));
  }
  for (auto id : foreign->declarations().ids()) {
    EXPECT_THROW(visitor.functionRegistry().lookupFunctionById(id), SunError);
  }
  EXPECT_TRUE(visitor.functionRegistry().userDefined().contains("main"));
  EXPECT_EQ(visitor.state().activeProgram, nullptr);
}

/** Constant arithmetic diagnostics match the old analyzer, including source
 * positions. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsStaticallyInvalidDivision) {
  const std::vector<std::string> sources = {
      "function main() i32 { return 1 / 0; }",
      "function main() i32 { var x = 1 / 0; return missing; }",
      "function main() i32 { return 1 / 0; } function later() i32 { return "
      "missing; }",
      "function main() i32 { const x = 0; return 1 / x; }",
      "function main() i32 { const a = 1; const b = a - 1; return 1 % b; }",
      "function main() i32 { return 1 % 0; }",
      "function main() i32 { return -2147483648 / -1; }",
      "function main() i32 { return -2147483648 % -1; }",
      "function main() i32 { return 1 / (2 - 2); }",
      "function main() i32 { return 1 / _convert<i8>(256); }",
      "function main() i32 { return 1 / (255u8 + 1u8); }",
      "function main() i32 { return 1 / (1u8 << 7u8 << 1u8); }",
      "function main() i32 { return 1 / (128u8 >> -1i8 >> 1i8); }",
      "function main() i32 { return 1 / (3 & 4); }",
      "function main() i32 { return 1 / (3 ^ 3); }",
      "function main() i32 { return 1 / (1 % 1); }",
      "function main() i32 { return 1 / (1 / 2); }",
      "function main() i32 { var x = 7; x /= 0; return x; }",
      "function main() i32 { var x = 7; x %= 0; return x; }",
      "function main() i32 { var x = 7; x /= _convert<i8>(256); return x; }",
      "function zero(x: i32) i32 { var a = x; a -= x; return a; } "
      "function main() i32 { return 1 / zero(7); }",
      "function zero() i32 { return 0; } function main() i32 { return 1 / "
      "zero(); }",
  };
  for (const auto& source : sources) {
    SCOPED_TRACE(source);
    for (bool optimize : {false, true}) {
      std::vector<std::string> messages, locations;
      {
        auto driver =
            Driver::createForAOT("constant-diagnostics", "", false, optimize);
        try {
          driver->compileString(source, "constant-diagnostics.sun");
          ADD_FAILURE() << "Expected invalid division to fail during analysis";
          messages.push_back("accepted");
          locations.push_back("");
        } catch (const SunError& error) {
          messages.push_back(error.getMessage());
          locations.push_back(
              error.getLocation() ? error.getLocation()->toString() : "");
        }
      }
      ASSERT_EQ(messages.size(), 1u);
      EXPECT_FALSE(messages.front().empty());
      ASSERT_EQ(locations.size(), 1u);
      EXPECT_FALSE(locations.front().empty());
    }
  }
}

/** Unknown local values and recursive calls retain runtime arithmetic checks.
 */
TEST(Tooling_Frontend_ScalarPipeline, PreservesUnknownDivisionOperands) {
  const std::vector<std::string> sources = {
      "function main() i32 { var x = 0; return 1 / x; }",
      "function main() i32 { return 1 / zero(); } function zero() i32 { return "
      "0; }",
      "function main() i32 { return 1 / zero(7); } "
      "function zero(x: i32) i32 { var a = x; a -= x; return a; }",
      "function main() i32 { var x = -2147483648; x /= -1; return x; }",
      "function recurse(x: i32) i32 { return recurse(x); } "
      "function main() i32 { return 1 / recurse(0); }",
  };
  for (const auto& source : sources) {
    SCOPED_TRACE(source);
    {
      auto driver = Driver::createForAOT("unknown-division", "", false, false);
      EXPECT_NO_THROW(driver->compileString(source));
    }
  }
}

/** The shared resolver may outlive published inputs without retaining their
 * addresses. */
TEST(Tooling_Frontend_ScalarPipeline, ResolverRetainsOnlyProgramIds) {
  llvm::LLVMContext context;
  sun::codegen::LLVMTypeResolver resolver(context);
  TypeId previous;
  for (unsigned width : {32u, 64u, 8u, 16u}) {
    SemanticUnitBuilder builder;
    TypeRecord integer;
    integer.kind = TypeKind::Integer;
    integer.bitWidth = width;
    integer.isSigned = true;
    auto id = builder.internType(integer);
    auto program = builder.publish();
    auto* lowered = resolver.resolve(*program, id);
    EXPECT_TRUE(lowered->isIntegerTy(width));
    EXPECT_EQ(resolver.resolve(*program, id), lowered);
    if (previous) {
      EXPECT_EQ(previous.index(), id.index());
      EXPECT_THROW(resolver.resolve(*program, previous), SunError);
    }
    previous = id;
  }
}

/** Foreign bindings retain their selected link names through the C ABI emitter.
 */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesForeignCalls) {
  const std::string source = R"(
    extern "C" function first(value: i32) i32 as "abs";
    extern "C" function second(value: i32) i32 as "abs";
    module native {
      public extern "C" function magnitude(value: f64) f64 as "fabs";
    }
    function main() i32 {
      var result: i32 = 0;
      unsafe {
        result = first(-20) + second(-20);
        unsafe { result += _convert<i32>(native.magnitude(-2.0)); };
      };
      return result;
    }
  )";
  for (bool optimize : {false, true}) {
    auto driver = Driver::createForJIT("foreign", false, optimize);
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Unsafe scope and explicit returns survive publication and syntax
 * destruction. */
TEST(Tooling_Frontend_ScalarPipeline, RetainsUnsafeBoundaries) {
  auto syntax = prepared(R"(
    extern "C" function magnitude(value: i32) i32 as "abs";
    function main() i32 { unsafe { return magnitude(-42); }; }
  )");
  auto program =
      analyzeWithSemanticOutput(*syntax, sun::support::blake3Hex("unsafe"));
  syntax.reset();
  auto checked = checkProgram(std::move(program));
  size_t boundaries = 0;
  size_t foreign = 0;
  for (auto id : checked->tree().ids()) {
    boundaries += checked->tree().node(id).kind() == SemanticNodeKind::Unsafe;
  }
  for (auto id : checked->declarations().ids()) {
    const auto& declaration = checked->declarations().getDefinedRecord(id);
    if (declaration.definition == DefinitionKind::Foreign) {
      ++foreign;
      EXPECT_EQ(declaration.getExternalSymbol(), "abs");
      EXPECT_TRUE(
          checked->types().getTypeRecord(declaration.getType()).requiresUnsafe);
    }
  }
  EXPECT_EQ(boundaries, 1u);
  EXPECT_EQ(foreign, 1u);
}

/** Semantic analysis rejects unsafe calls before reaching emission, without
 * retry. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsForeignCallWithoutUnsafe) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    extern "C" function abs(value: i32) i32;
    function main() i32 { return abs(-42); }
  )"),
               SunError);
}

/** Unsafe expressions expose their checked final value without changing its
 * type. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesUnsafeValues) {
  for (const std::string expression :
       {"unsafe { abs(-42); }", "unsafe abs(-42)",
        "unsafe { var x = 40; x + 2; }",
        "true ? unsafe { 42; } : unsafe { 0; }"}) {
    SCOPED_TRACE(expression);
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(
                  "extern \"C\" function abs(x: i32) i32; "
                  "function main() i32 { return " +
                  expression + "; }")),
              42);
  }
}

/** Borrow checking rejects a foreign call missing its boundary.
 */
TEST(Tooling_Frontend_ScalarPipeline, RejectsUncheckedUnsafeCall) {
  SemanticUnitBuilder builder;
  const auto unit = builder.internType(TypeRecord{});
  const SourceOrigin origin{
      builder.addSyntax(sourceRange("unsafe.sun", 0, 1)), {}, {}};
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = unit;
  signature.requiresUnsafe = true;
  FunctionDeclarationRecord foreign;
  foreign.type = builder.internType(signature);
  foreign.definition = DefinitionKind::Foreign;
  foreign.externalSymbol = "foreign";
  foreign.origins = {origin};
  const auto callee = builder.reserveDeclaration();
  builder.defineDeclaration(callee, foreign);
  const auto call = builder.reserveNode();
  builder.complete(call,
                   CallNode(unit, ValueCategory::Statement, origin, callee));
  const auto body = builder.reserveNode();
  builder.complete(body,
                   BlockNode(unit, ValueCategory::Statement, origin, {call}));
  signature.requiresUnsafe = false;
  FunctionDeclarationRecord function;
  function.type = builder.internType(signature);
  function.definition = DefinitionKind::Executable;
  function.origins = {origin};
  builder.finishFunctionConstruction(builder.reserveDeclaration(), function,
                                     body);
  EXPECT_THROW(checkProgram(builder.publish()), SunError);
}

/** Scalar matches preserve lazy patterns, one discriminant evaluation and arm
 * scopes. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesScalarMatches) {
  const std::string source = R"(
    var visits: i32 = 0;
    function discriminant() i32 { visits += 1; return 2; }
    function pattern(value: i32) i32 { visits += 10; return value; }
    function main() i32 {
      var result = match discriminant() {
        pattern(1) => 0,
        pattern(2) => { var local = 20; local + 1; },
        pattern(3) => 0,
        _ => 0
      };
      return result + visits;
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("match", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** Selected comparisons preserve numeric widening and nested match results. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesMatchComparisons) {
  const std::vector<std::string> expressions = {
      "match -1i8 { 4294967295u32 => 42, _ => 0 }",
      "match 2.0f32 { 1.0f64 => 0, 2.0f32 => 42, _ => 0 }",
      "match 'a' { 'b' => 0, 'a' => 42, _ => 0 }",
      "match true { false => 0, true => 42 }",
      "match 1 { 1 => match 2 { 2 => 42, _ => 0 }, _ => 0 }",
      "match 2 { 1 => { return 0; }, _ => 42 }",
      "42 + match 2 { 1 => 1i64, _ => 2i32 }",
  };
  for (const auto& expression : expressions) {
    SCOPED_TRACE(expression);
    {
      auto driver = Driver::createForJIT();
      EXPECT_EQ(std::get<int32_t>(driver->executeString(
                    "function main() i32 { return " + expression + "; }")),
                42);
    }
  }
}

/** Existing specialization selects scalar signatures before semantic body
 * emission. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesScalarSpecializations) {
  const std::string source = R"(
    function identity<T>(value: T) T { return value; }
    function sum<T>(value: T) T {
      if (value == 0) { return 0; }
      return value + sum<T>(value - 1);
    }
    function relay<T>(value: T) T { return identity<T>(value); }
    function main() i32 {
      return sum<i32>(8) + identity(2) + relay<i32>(2) + _convert<i32>(identity<f64>(2.0));
    }
  )";
  for (bool optimize : {false, true}) {
    auto driver = Driver::createForJIT("generics", false, optimize);
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Published instances retain stable identities and survive destruction of
 * template syntax. */
TEST(Tooling_Frontend_ScalarPipeline, PublishesSpecializationsOnce) {
  auto syntax = prepared(R"(
    function identity<T>(value: T) T { return value; }
    function main() i32 { return identity<i32>(20) + identity<i32>(22); }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("generic-reuse"));
  syntax.reset();
  auto checked = checkProgram(std::move(program));
  size_t templates = 0, instances = 0;
  DeclarationId instance;
  for (auto id : checked->declarations().ids()) {
    const auto& declaration = checked->declarations().getDefinedRecord(id);
    templates += declaration.definition == DefinitionKind::Template;
    if (declaration.getSpecialization()) {
      ++instances;
      instance = id;
      EXPECT_EQ(declaration.origins.front().instance, id);
      EXPECT_EQ(declaration.getSpecialization()->arguments.size(), 1u);
      EXPECT_FALSE(checked->persistentId(id).empty());
    }
  }
  EXPECT_EQ(templates, 1u);
  EXPECT_EQ(instances, 1u);
  ASSERT_TRUE(instance);
  EXPECT_EQ(
      checked->tree().node(checked->getCallableBody(instance)).origin.instance,
      instance);
}

/** Module lookup keeps explicit and inferred generic bindings distinct. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesModuleSpecializations) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    module left { public function pick<T>(value: T) T { return value; } }
    module right { public function pick<T>(value: T) T { return value + value; } }
    function main() i32 { return left.pick<i8>(2) + right.pick(20); }
  )")),
            42);
}

/** Concrete instances share source lookup while retaining their separate
 * contexts. */
TEST(Tooling_Frontend_ScalarPipeline, SharesSpecializationSourceIdentity) {
  auto syntax = prepared(R"(
    function identity<T>(value: T) T { return value; }
    function main() i32 { return identity<i32>(20) + identity<i64>(22); }
  )");
  auto checked = checkProgram(analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("generic-origins")));
  std::vector<SourceOrigin> origins;
  for (auto id : checked->declarations().ids()) {
    const auto& declaration = checked->declarations().getDefinedRecord(id);
    if (declaration.getSpecialization()) {
      origins.push_back(
          checked->tree().node(checked->getCallableBody(id)).origin);
    }
  }
  ASSERT_EQ(origins.size(), 2u);
  EXPECT_EQ(origins[0].syntax, origins[1].syntax);
  EXPECT_NE(origins[0].instance, origins[1].instance);
}

/** Inline array values preserve element stores and explicit local transfers. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesLocalArrayTransfers) {
  const std::string source = R"(
    function main() i32 {
      var first = [1, 2, 3];
      var second = first;
      second[1] = 39;
      first = [3, 4, 5];
      return second[1] + first[0];
    }
  )";
  for (bool optimize : {false, true}) {
    auto driver = Driver::createForJIT("arrays", false, optimize);
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Reading a transferred array is rejected before LLVM emission. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsArrayReadAfterTransfer) {
  auto syntax = prepared(R"(
    function main() i32 {
      var first = [1, 2];
      var second = first;
      return first[0];
    }
  )");
  EXPECT_THROW(checkProgram(analyzeWithSemanticOutput(
                   *syntax, sun::support::blake3Hex("moved-array"))),
               SunError);
}

/** Ownership effects exist before checking and survive repeated validation. */
TEST(Tooling_Frontend_ScalarPipeline, RecordsArrayOwnershipTransfers) {
  auto syntax = prepared(R"(
    /** Move an array into a second local and read its element. */
    function main() i32 { var first = [1, 2]; var second = first; return second[0]; }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("array-ownership"));
  syntax.reset();
  std::set<size_t> transfers;
  for (auto id : program->tree().ids()) {
    if (program->transfersOwnership(id)) {
      transfers.insert(id.index());
    }
  }
  EXPECT_EQ(transfers.size(), 2u);
  sun::borrow_checker::BorrowChecker checker;
  checker.check(*program);
  checker.check(*program);
  for (auto id : program->tree().ids()) {
    EXPECT_EQ(program->transfersOwnership(id), transfers.contains(id.index()));
  }
}

/** Explicit destructor cleanup is semantic input, independent of validation. */
TEST(Tooling_Frontend_ScalarPipeline, RecordsCleanupBeforeBorrowChecking) {
  auto syntax = prepared(R"(
    /** Owns a value with explicit cleanup. */
    class Owner {
      var value: i32;
      /** Initialize the owned value. */
      init() { this.value = 42; }
      /** Clear the value when its owner is destroyed. */
      deinit() { this.value = 0; }
    }
    /** Explicitly finish cleanup before returning. */
    function main() i32 { var owner = Owner(); owner.deinit(); return 42; }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("explicit-cleanup"));
  syntax.reset();
  size_t suppressions = 0;
  for (auto id : program->tree().ids()) {
    suppressions += program->suppressesCleanup(id);
  }
  EXPECT_EQ(suppressions, 1u);
  sun::borrow_checker::BorrowChecker().check(*program);
  sun::codegen::CodegenContext context("cleanup", nullptr);
  sun::codegen::CodegenVisitor visitor(context);
  visitor.codegen(*program);
  visitor.finalizeDebugInfo();
  EXPECT_FALSE(llvm::verifyModule(*context.mainModule, &llvm::errs()));
}

/** Debug metadata retains array extent, element encoding, and local identity.
 */
TEST(Tooling_Frontend_ScalarPipeline, PreservesArrayDebugMetadata) {
  auto driver = Driver::createForAOT("array-debug", "", true, false);
  driver->compileString(
      "function main() i32 { var values: array<u16, 2> = [40u16, 2u16]; return "
      "values[0] + values[1]; }",
      "semantic-array-debug.sun");
  EXPECT_FALSE(llvm::verifyModule(driver->getModule(), &llvm::errs()));
  std::string metadata;
  llvm::raw_string_ostream output(metadata);
  driver->getModule().print(output, nullptr);
  EXPECT_NE(metadata.find("DW_TAG_array_type"), std::string::npos);
  EXPECT_NE(metadata.find("DISubrange(count: 2"), std::string::npos);
  EXPECT_NE(metadata.find("name: \"u16\", size: 16, encoding: DW_ATE_unsigned"),
            std::string::npos);
}

/** A move in either conditional arm invalidates the source after the join. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsConditionalArrayTransferRead) {
  auto syntax = prepared(R"(
    function main() i32 {
      var source = [42];
      if (true) { var destination = source; }
      return source[0];
    }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("conditional-array"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** Nested array storage preserves dimensions and transfers each owned row. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesNestedArrayTransfers) {
  const std::string source = R"(
    function main() i32 {
      var row = [1, 2];
      var matrix = [row, [3, 4]];
      var moved = matrix;
      moved[1, 0] = 40;
      return moved[1, 0] + moved[0, 1];
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Boolean array elements use the same arithmetic widths as scalar values. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesBooleanArrayArithmetic) {
  for (const std::string source :
       {"function main() i32 { var values = [true, true]; return values[0] + "
        "values[1]; }",
        "function main() i32 { var values = match 1 { _ => { var local = "
        "[true]; local; } }; return values[0] + 1; }"}) {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 0);
  }
}

/** Each iteration may transfer a local array and restore an outer array. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesArrayLoopTransfers) {
  const std::string source = R"(
    function main() i32 {
      var source = [7];
      var total = 0;
      for (var i = 0; i < 6; i += 1) {
        var taken = source;
        total += taken[0];
        source = [7];
      }
      return total;
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** A continue edge cannot bypass replacement of a transferred outer array. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsArrayMoveAcrossContinue) {
  auto syntax = prepared(R"(
    function main() i32 {
      var source = [7];
      for (var i = 0; i < 6; i += 1) {
        var taken = source;
        if (i == 2) { continue; }
        source = [7];
      }
      return 0;
    }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("array-continue"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** A break preserves its moved-storage state at the following statement. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsArrayMoveAcrossBreak) {
  auto syntax = prepared(R"(
    function main() i32 {
      var source = [7];
      while (true) { var taken = source; break; }
      return source[0];
    }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("array-break"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** Array calls use the existing inline-value ABI for arguments and results. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesArrayCallsAndReturns) {
  const std::string source = R"(
    function make(value: i32) array<i32, 2> { return [value, 2]; }
    function update(values: array<i32, 2>) array<i32, 2> { values[0] = values[0]; return values; }
    function sum(values: array<i32, 2>, extra: i32) i32 { return values[0] + values[1] + extra; }
    function main() i32 {
      var source = update(make(40));
      return sum(source, source[0] - 40);
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Passing one array to two owning parameters cannot introduce an implicit
 * copy. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsDuplicateArrayArguments) {
  auto syntax = prepared(R"(
    function consume(a: array<i32, 1>, b: array<i32, 1>) i32 { return a[0] + b[0]; }
    function main() i32 { var source = [21]; return consume(source, source); }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("duplicate-array-argument"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** The existing specializer produces concrete array signatures and owned
 * returns. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesArraySpecializations) {
  const std::string source = R"(
    function identity<T>(value: T) T { return value; }
    function pair<T>(first: T, second: T) array<T, 2> {
      var values: array<T, 2> = [first, second];
      return values;
    }
    function main() i32 {
      var source = identity<array<i32, 2>>(pair(40, 2));
      var result = identity(source);
      return result[0] + result[1];
    }
  )";
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
}

/** Global arrays inferred from ordinary and generic calls use startup storage.
 */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesInferredArrayGlobals) {
  for (const std::string source :
       {"function make() array<i32, 1> { return [42]; } var values = make(); "
        "function main() i32 { return values[0]; }",
        "function make<T>(value: T) array<T, 1> { return [value]; } var values "
        "= make<i32>(42); function main() i32 { return values[0]; }"}) {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Compound element updates evaluate each index once before the right operand.
 */
TEST(Tooling_Frontend_ScalarPipeline, EvaluatesCompoundArrayPlaceOnce) {
  const std::string source = R"(
    var calls = 0;
    function index() i32 { calls += 1; return 0; }
    function amount() i32 { calls = calls * 10; return 2; }
    function main() i32 {
      var values = [[30, 0]];
      values[index(), index()] += amount();
      return values[0, 0] + calls / 2;
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Computing an element's replacement cannot consume its containing array. */
TEST(Tooling_Frontend_ScalarPipeline,
     RejectsArrayConsumptionDuringElementStore) {
  auto syntax = prepared(R"(
    function consume(values: array<i32, 1>) i32 { return values[0]; }
    function main() i32 { var values = [42]; values[0] = consume(values); return 0; }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("array-store-move"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** Match arms transfer selected array storage and preserve nested arm
 * evaluation. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesOwnedArrayMatches) {
  const std::string source = R"(
    var visits = 0;
    function choose(value: i32) array<i32, 2> {
      var source = [40, 2];
      return match value {
        1 => source,
        2 => { visits += 1; match value { 2 => source, _ => [0, 0] }; },
        _ => { var local = [20, 22]; local; }
      };
    }
    function sum(values: array<i32, 2>) i32 { return values[0] + values[1]; }
    function main() i32 { return sum(choose(2)) + visits - 1; }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("array-match", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** A result selected from an existing array consumes that source on the
 * matching path. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsArrayReadAfterMatchTransfer) {
  auto syntax = prepared(R"(
    function main() i32 {
      var source = [42];
      var selected = match 1 { 1 => source, _ => [0] };
      return source[0];
    }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("array-match-move"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** An array update can use a scalar foreign call inside an unsafe statement
 * block. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesUnsafeArrayUpdates) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    extern "C" function abs(value: i32) i32;
    function main() i32 {
      var values = [40];
      unsafe { values[0] += abs(-2); };
      return values[0];
    }
  )")),
            42);
}

/** Assignment results preserve the original right-hand value and evaluate it
 * once. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesIndexedAssignmentValues) {
  for (const std::string expression :
       {"unsafe { values[index()] = amount(); }",
        "match 1 { 1 => { values[index()] = amount(); }, _ => 0i64 }"}) {
    const std::string source = R"(
      var calls = 0;
      function index() i32 { calls += 1; return 0; }
      function amount() i64 { calls *= 10; return 258; }
      function main() i32 {
        var values = [0i8];
        var result = )" + expression +
                               R"(;
        return _convert<i32>(result) + values[0] + calls;
      }
    )";
    {
      auto driver = Driver::createForJIT();
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 270);
    }
  }
}

/** Array temporaries are evaluated before their indices and accessed without
 * copies. */
TEST(Tooling_Frontend_ScalarPipeline, IndexesTemporaryArrays) {
  const std::string source = R"(
    var calls = 0;
    function make() array<i32, 1, 2> { calls += 1; return [[40, 2]]; }
    function index() i32 { calls *= 10; return 0; }
    function main() i32 {
      var selected = make()[index(), 0];
      return selected + [2][0] + calls - 10;
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** A temporary element store yields its right-hand value without needing a
 * named owner. */
TEST(Tooling_Frontend_ScalarPipeline, StoresIntoTemporaryArrays) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    function make() array<i32, 1> { return [1]; }
    function main() i32 { return unsafe { make()[0] = 42; }; }
  )")),
            42);
}

/** Conditional array results evaluate only the selected arm through the
 * existing function ABI, including nested results. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesConditionalArrayResults) {
  const std::string source = R"(
    var visits = 0;
    function make(value: i32) array<i32, 2> {
      visits += 1;
      return [value, 2];
    }
    function choose(value: i32) array<i32, 2> {
      return value == 1 ? make(40) : (value == 2 ? make(20) : make(0));
    }
    function main() i32 {
      var selected = choose(1);
      var other = choose(2);
      return selected[0] + other[0] - 20 + (visits == 2 ? 2 : 0);
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("array-conditional", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** A conditional transfer invalidates sources on either path reaching the join.
 */
TEST(Tooling_Frontend_ScalarPipeline,
     RejectsArrayReadAfterConditionalTransfer) {
  auto syntax = prepared(R"(
    function main() i32 {
      var source = [42];
      var selected = true ? source : [0];
      return source[0];
    }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("array-conditional-move"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** A conditional temporary supplies the storage for an indexed read. */
TEST(Tooling_Frontend_ScalarPipeline, IndexesConditionalArrayResults) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    function main() i32 {
      var choose = true;
      return (choose ? [42] : [0])[0];
    }
  )")),
            42);
}

/** Both arms may transfer the same source, and assignment restores that source.
 */
TEST(Tooling_Frontend_ScalarPipeline, RestoresConditionallyMovedArray) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    function choose(flag: bool) i32 {
      var source = [40];
      var selected = flag ? source : source;
      source = [2];
      return selected[0] + source[0];
    }
    function main() i32 { return choose(true) + choose(false) - 42; }
  )")),
            42);
}

/** Unsafe values forward array storage through nested scopes and calls. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesUnsafeArrayValues) {
  const std::string source = R"(
    var visits = 0;
    function make() array<i32, 2> {
      var source = [40, 2];
      return unsafe { visits += 1; unsafe { source; }; };
    }
    function sum(values: array<i32, 2>) i32 { return values[0] + values[1]; }
    function main() i32 {
      return sum(unsafe { make(); }) + visits - 1;
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("array-unsafe", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** An unsafe wrapper does not hide a transferred array's source storage. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsArrayReadAfterUnsafeTransfer) {
  auto syntax = prepared(R"(
    function main() i32 {
      var source = [42];
      var selected = unsafe { source; };
      return source[0];
    }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("array-unsafe-move"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** Indexing an unsafe value preserves its storage without consuming it. */
TEST(Tooling_Frontend_ScalarPipeline, IndexesUnsafeArrayValues) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    function main() i32 {
      var source = [20];
      return (unsafe { source; })[0] + source[0] + (unsafe { [2]; })[0];
    }
  )")),
            42);
}

/** Both boolean patterns provide an owned result without a wildcard arm. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesExhaustiveBooleanArrayMatches) {
  const std::string source = R"(
    function choose(flag: bool) array<i32, 1> {
      var source = [20];
      return match flag { true => source, false => [22] };
    }
    function main() i32 { return choose(true)[0] + choose(false)[0]; }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("array-bool-match", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** An unmatched scalar statement leaves array ownership unchanged. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesPartialMatchesWithArrayStorage) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    function main() i32 {
      var source = [42];
      match 0 { 1 => { source[0] = 0; } };
      return source[0];
    }
  )")),
            42);
}

/** Missing boolean cases cannot produce an owned array on every path. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsPartialBooleanArrayMatch) {
  auto syntax = prepared(R"(
    function choose(flag: bool) array<i32, 1> {
      return match flag { true => [42] };
    }
    function main() i32 { return choose(false)[0]; }
  )");
  EXPECT_THROW(analyzeWithSemanticOutput(
                   *syntax, sun::support::blake3Hex("array-partial-match")),
               SunError);
}

/** Compound updates at the end of a match arm retain their computed value. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesCompoundArrayMatchArms) {
  const std::string source = R"(
    var visits = 0;
    function index() i32 { visits += 1; return 0; }
    function main() i32 {
      var source = [40];
      match 1 { 1 => { source[index()] += 2; }, _ => 0 };
      return source[0] + visits - 1;
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver =
          Driver::createForJIT("array-compound-match", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** Nested array image constants retain element precision and module storage. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesGlobalArrayImages) {
  const std::string source = R"(
    module data {
      public const image: array<f64, 2, 2> = [[20.0, 1.0], [1.0, 20.0]];
      public var selected: array<i32, 2> = [40, 2];
    }
    function main() i32 {
      data.selected[0] += 1;
      var local = data.selected;
      data.selected = [0, 0];
      return local[0] + local[1] - _convert<i32>(data.image[0, 1]);
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("array-global-image", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** Runtime array initialization preserves source-ordered side effects. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesGlobalArrayStartupOrder) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var visits = 0;
    function make(value: i32) array<i32, 1> {
      visits += 1;
      return [value + visits];
    }
    var first = make(19);
    var second = make(20);
    function main() i32 { return first[0] + second[0]; }
  )")),
            42);
}

/** Transferring a global array invalidates later reads in the same function. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsMovedGlobalArrayRead) {
  auto syntax = prepared(R"(
    var source = [42];
    function main() i32 {
      var selected = source;
      return source[0];
    }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("global-array-move"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** Local scalar references share storage, including mutable alias bindings. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesLocalReferenceAliases) {
  const std::string source = R"(
    function main() i32 {
      var value = 40;
      ref selected = value;
      ref alias = selected;
      alias += 1;
      selected = selected + 1;
      const ref observed = alias;
      return observed;
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("references", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** Leaving a branch releases its array loan before the outer array moves. */
TEST(Tooling_Frontend_ScalarPipeline, ReleasesLocalArrayReferences) {
  const std::string source = R"(
    function main() i32 {
      var values = [20, 20];
      if (true) {
        ref selected = values;
        ref element = selected[1];
        element += 2;
      }
      var result = values;
      return result[0] + result[1];
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** A live reference prevents transferring the storage it borrows. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsMoveWithLiveArrayReference) {
  auto syntax = prepared(R"(
    function main() i32 {
      var values = [42];
      const ref selected = values;
      var moved = values;
      return selected[0];
    }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("borrowed-array-move"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** Independent mutable and shared loans to the same storage conflict. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsConflictingLocalReferences) {
  auto syntax = prepared(R"(
    function main() i32 {
      var value = 42;
      ref selected = value;
      const ref conflict = value;
      return selected;
    }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("conflicting-local-references"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** Typed and inferred reference variables retain the original binding. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesTypedReferenceBindings) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    function main() i32 {
      var value = 40;
      var selected: ref i32 = value;
      var alias = selected;
      alias += 2;
      return value;
    }
  )")),
            42);
}

/** Reference parameters mutate caller storage and can be forwarded. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesReferenceParameters) {
  const std::string source = R"(
    function bump(value: ref i32) void { value += 2; }
    function relay(value: ref i32) void { bump(value); }
    function read(values: const ref array<i32, 2>) i32 {
      return values[0] + values[1];
    }
    function main() i32 {
      var source = [20, 20];
      relay(source[1]);
      return read(source);
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver =
          Driver::createForJIT("reference-parameters", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** Temporary scalar and array arguments stay alive throughout a borrowed call.
 */
TEST(Tooling_Frontend_ScalarPipeline, BorrowsTemporaryCallArguments) {
  const std::string source = R"(
    function make() i32 { return 20; }
    function read(value: const ref i32) i32 { return value; }
    function sum(values: const ref array<i32, 2>) i32 {
      return values[0] + values[1];
    }
    function main() i32 { return read(make()) + sum([20, 2]); }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** An owning argument cannot consume storage borrowed by another argument. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsBorrowAndMoveInSameCall) {
  auto syntax = prepared(R"(
    function use(view: const ref array<i32, 1>, owned: array<i32, 1>) i32 {
      return view[0] + owned[0];
    }
    function main() i32 { var source = [21]; return use(source, source); }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("borrowed-call-move"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** Primitive literals retain the existing reference-argument diagnostic. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsLiteralReferenceArgument) {
  auto syntax = prepared(R"(
    function read(value: const ref i32) i32 { return value; }
    function main() i32 { return read(42); }
  )");
  EXPECT_THROW(analyzeWithSemanticOutput(
                   *syntax, sun::support::blake3Hex("literal-reference")),
               SunError);
}

/** A borrow's index expression is evaluated once even when it moves storage. */
TEST(Tooling_Frontend_ScalarPipeline, EvaluatesBorrowedIndexOnce) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    function index(value: array<i32, 1>) i32 { return value[0]; }
    function main() i32 {
      var source = [40];
      var position = [0];
      ref selected = source[index(position)];
      selected += 2;
      return source[0];
    }
  )")),
            42);
}

/** A conditional reference retains all possible origins and writes one slot. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesConditionalReferenceBindings) {
  const std::string source = R"(
    function choose(flag: bool) i32 {
      var left = [20];
      var right = [20];
      if (true) {
        ref first = left;
        ref second = right;
        ref selected = flag ? first : second;
        selected[0] += 2;
      }
      var savedLeft = left;
      var savedRight = right;
      return savedLeft[0] + savedRight[0];
    }
    function main() i32 { return choose(true) + choose(false) - 42; }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver =
          Driver::createForJIT("conditional-reference", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** Borrowing either array conservatively keeps both sources live. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsMoveFromConditionalBorrowOrigin) {
  for (const std::string moved : {"left", "right"}) {
    auto syntax = prepared(R"(
      function main() i32 {
        var left = [20];
        var right = [22];
        const ref selected = true ? left : right;
        var moved = )" + moved +
                           R"(;
        return selected[0];
      }
    )");
    auto program = analyzeWithSemanticOutput(
        *syntax, sun::support::blake3Hex("conditional-borrow-move"));
    EXPECT_THROW(checkProgram(std::move(program)), SunError);
  }
}

/** Selecting an indexed reference evaluates only its selected index once. */
TEST(Tooling_Frontend_ScalarPipeline, EvaluatesConditionalBorrowedPlaceOnce) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var calls = 0;
    function index() i32 { calls += 1; return 0; }
    function main() i32 {
      var left = [40];
      var right = [0];
      var selected: ref i32 = true ? left[index()] : right[index()];
      selected += 2;
      return left[0] + calls - 1;
    }
  )")),
            42);
}

/** Returned references retain the caller's selected address through forwarding.
 */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesReturnedReferenceBindings) {
  const std::string source = R"(
    /** Select one caller-owned element. */
    function pick(a: ref array<i32, 1>, b: ref array<i32, 1>, flag: bool) ref i32 {
      if (flag) { return a[0]; }
      return b[0];
    }
    /** Forward a selected reference without copying its referent. */
    function forward(a: ref array<i32, 1>, b: ref array<i32, 1>) ref i32 {
      return pick(a, b, true);
    }
    /** Verify writes through the returned alias and loan expiry. */
    function main() i32 {
      var left = [40];
      var right = [0];
      if (true) {
        var selected: ref i32 = forward(left, right);
        selected += 2;
      }
      var moved = left;
      return moved[0];
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("returned-reference", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** An inferred return lifetime protects every borrowed call input. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsMoveFromReturnedReferenceOrigin) {
  for (const std::string moved : {"left", "right"}) {
    auto syntax = prepared(R"(
      /** Return a reference whose inferred lifetime includes both inputs. */
      function pick(a: ref array<i32, 1>, b: ref array<i32, 1>) ref i32 {
        return a[0];
      }
      /** Keep the returned reference live while trying to move its source. */
      function main() i32 {
        var left = [20];
        var right = [22];
        var selected: ref i32 = pick(left, right);
        var moved = )" + moved +
                           R"(;
        return selected;
      }
    )");
    auto program = analyzeWithSemanticOutput(
        *syntax, sun::support::blake3Hex("returned-borrow-move"));
    EXPECT_THROW(checkProgram(std::move(program)), SunError);
  }
}

/** A call result can be read immediately but cannot retain a temporary input.
 */
TEST(Tooling_Frontend_ScalarPipeline, ChecksReturnedTemporaryLifetime) {
  const std::string functions = R"(
    /** Create storage that lasts for the enclosing call. */
    function make() array<i32, 1> { return [42]; }
    /** Return a reference tied to the input's inferred lifetime. */
    function first(value: ref array<i32, 1>) ref i32 { return value[0]; }
  )";
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(functions + R"(
    /** Read the result before temporary argument storage expires. */
    function main() i32 { return first(make()); }
  )")),
            42);
  auto syntax = prepared(functions + R"(
    /** Reject retaining a reference after its temporary argument expires. */
    function main() i32 { var saved: ref i32 = first(make()); return saved; }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("returned-temporary"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** Locals and owning value parameters cannot escape through a reference return.
 */
TEST(Tooling_Frontend_ScalarPipeline, RejectsReturnedLocalStorage) {
  for (const std::string function :
       {"function bad() ref i32 { var local = 42; return local; }",
        "function bad(value: array<i32, 1>) ref i32 { return value[0]; }"}) {
    auto syntax = prepared(function + "function main() i32 { return 0; }");
    auto program = analyzeWithSemanticOutput(
        *syntax, sun::support::blake3Hex("returned-local"));
    EXPECT_THROW(checkProgram(std::move(program)), SunError);
  }
}

/** Direct conditional reference returns retain the established rejection. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsConditionalReferenceReturn) {
  const std::string source = R"(
    /** A conditional value cannot escape as a reference return. */
    function pick(a: ref i32, b: ref i32) ref i32 { return true ? a : b; }
    /** Supply an entry point for both consumers. */
    function main() i32 { return 0; }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_THROW(driver->executeString(source), SunError);
  }
}

/** Unsafe lexical scopes preserve addresses borrowed from their outer scope. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesUnsafeReferenceBindings) {
  const std::string source = R"(
    /** Return a caller-owned slot through an unsafe lexical scope. */
    function slot(value: ref array<i32, 1>) ref i32 {
      return value[0];
    }
    /** Keep an unsafe result borrowed until its enclosing scope ends. */
    function main() i32 {
      var source = [40];
      if (true) {
        var selected: ref i32 = unsafe { slot(source); };
        selected += 2;
      }
      var moved = source;
      return moved[0];
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** A reference cannot retain storage declared inside its initializer block. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsReferenceToExpiredBlockStorage) {
  auto syntax = prepared(R"(
    /** Reject the borrow once the unsafe initializer's local storage expires. */
    function main() i32 {
      var selected: ref i32 = unsafe { var local = 42; ref alias = local; alias; };
      return selected;
    }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("expired-block-reference"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** Reference parameters remain usable in match arms and their scoped aliases.
 */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesReferenceMatchArms) {
  const std::string source = R"(
    /** Read or update the borrowed source in separate match scopes. */
    function update(value: ref array<i32, 1>, flag: bool) i32 {
      return match flag {
        true => { ref selected = value; selected[0] += 2; selected[0]; },
        false => value[0]
      };
    }
    /** Check the selected arm updates the original storage. */
    function main() i32 {
      var source = [40];
      update(source, true);
      return update(source, false);
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Lifetime names remain attached to type uses without changing type identity.
 */
TEST(Tooling_Frontend_ScalarPipeline, RetainsNamedReferenceLifetimes) {
  const std::string source = R"(
    /** Return an alias of the first borrowed input. */
    function pick<'a, 'b>(left: ref 'a i32, right: ref 'b i32) ref 'a i32 {
      var selected: ref 'a i32 = left;
      return selected;
    }
    /** Verify named references use the same caller storage. */
    function main() i32 {
      var left = 40;
      var right = 0;
      var selected: ref i32 = pick(left, right);
      selected += 2;
      return left;
    }
  )";
  auto syntax = prepared(source);
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("named-reference-contract"));
  bool found = false;
  for (auto id : program->declarations().ids()) {
    const auto& declaration = program->declarations().getDefinedRecord(id);
    if (declaration.name != "pick") {
      continue;
    }
    const auto& function =
        program->declarations().getDefinedRecord<FunctionDeclarationRecord>(id);
    ASSERT_EQ(function.lifetimeParameters.size(), 2u);
    const auto& signature = program->types().getTypeRecord(function.type);
    EXPECT_EQ(signature.parameters[0], signature.parameters[1]);
    EXPECT_EQ(function.lifetimes.parameters[0].lifetime.parameter,
              function.lifetimeParameters[0]);
    EXPECT_EQ(function.lifetimes.parameters[1].lifetime.parameter,
              function.lifetimeParameters[1]);
    EXPECT_EQ(function.lifetimes.results[0].lifetime.parameter,
              function.lifetimeParameters[0]);
    found = true;
  }
  EXPECT_TRUE(found);
  EXPECT_NO_THROW(checkProgram(std::move(program)));
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Array views preserve runtime shape, indexing and borrowed return addresses.
 */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesArrayViews) {
  const std::string source = R"(
    /** Forward a view without copying its array. */
    function same(values: ref array<i32>) ref array<i32> { return values; }
    /** Read the shape and one element through a shared view. */
    function total(values: const ref array<i32>) i32 {
      return values[1, 1] + _convert<i32>(values.ndims() + values.dim(0) + values.dim(1));
    }
    /** Verify view writes and shape queries share the original matrix. */
    function main() i32 {
      var source = [[1, 2], [3, 35]];
      if (true) {
        var view: ref array<i32> = same(source);
        view[1, 1] += 1;
      }
      return total(source);
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("array-view", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** Keeping a view live prevents ownership transfer of its original array. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsMoveWithLiveArrayView) {
  auto syntax = prepared(R"(
    /** Return a view whose lifetime includes the borrowed input. */
    function borrow(values: const ref array<i32>) const ref array<i32> { return values; }
    /** Retain a shared view while attempting to move its source. */
    function main() i32 {
      var source = [42];
      var view = borrow(source);
      var moved = source;
      return view[0];
    }
  )");
  auto program = analyzeWithSemanticOutput(
      *syntax, sun::support::blake3Hex("live-array-view"));
  EXPECT_THROW(checkProgram(std::move(program)), SunError);
}

/** View arguments can borrow temporary arrays for the duration of a call. */
TEST(Tooling_Frontend_ScalarPipeline, BorrowsTemporaryArrayViews) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Read the borrowed temporary and its dynamic extent. */
    function read(values: const ref array<i32>) i32 {
      return values[0] + _convert<i32>(values.dim(0));
    }
    /** Materialize one temporary array for a borrowed call. */
    function main() i32 { return read([41]); }
  )")),
            42);
}

/** Boolean arithmetic keeps the operand width and signed widening used by LLVM.
 */
TEST(Tooling_Frontend_ScalarPipeline, PreservesBooleanArithmetic) {
  for (const std::string body :
       {"return true + 2;", "return 2 + true;", "return true + true;",
        "return true - false;", "return true * 3;", "return (true + 2) == 1;",
        "var value = true; value += true; return value;"}) {
    const auto source = "function main() i32 { " + body + " }";
    auto baseline = Driver::createForJIT();
    /** Establish the preserved result using the existing scalar consumer. */
    const auto expected = std::get<int32_t>(baseline->executeString(source));
    for (bool optimize : {false, true}) {
      auto migrated =
          Driver::createForJIT("boolean-arithmetic", false, optimize);
      EXPECT_EQ(std::get<int32_t>(migrated->executeString(source)), expected)
          << body;
    }
  }
}

/** Boolean specializations use the existing resolver and checked arithmetic. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesBooleanSpecializations) {
  const std::string source = R"(
    /** Combine two scalar values in their selected representation. */
    function combine<T>(left: T, right: T) T { return left + right; }
    /** Exercise both explicit and inferred boolean type arguments. */
    function main() i32 {
      return combine<bool>(true, false) + combine(true, false) + 43;
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 43);
  }
}

/** The JIT reads scalar main results through the existing return dispatch. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesScalarEntrypoints) {
  for (const std::string source :
       {"function main() i8 { return -42i8; }",
        "function main() u16 { return 42000u16; }",
        "function main() i64 { return 4294967338i64; }",
        "function main() f32 { return 4.25f32; }",
        "function main() f64 { return 42.125f64; }",
        "function main() bool { return true; }",
        "function main() char { return 'x'; }"}) {
    auto baseline = Driver::createForJIT();
    /** Compare result representation with the established JIT dispatch. */
    const auto expected = baseline->executeString(source);
    auto driver = Driver::createForJIT();
    EXPECT_TRUE(std::operator==(driver->executeString(source), expected))
        << source;
  }
}

/** Native entrypoints retain their existing i32-or-void result requirement. */
TEST(Tooling_Frontend_ScalarPipeline,
     RejectsUnsupportedNativeScalarEntrypoint) {
  auto driver = Driver::createForAOT("main-result");
  EXPECT_THROW(driver->compileString("function main() i64 { return 42; }"),
               SunError);
}

/** Numeric logical operands preserve short circuiting and source widening. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesNumericLogicalOperands) {
  for (const std::string body :
       {"return 1 and 2;", "return 0 or 2;", "return 0 and 2;",
        "return (2u32 and 3u32) + 4u32;",
        "var value = 1 and 2; return value + 43;",
        "var value = 1u32 and 2u32; return value + 41;",
        "return (1 and 2) == -1;", "return 1.0 and 2.0;"}) {
    const auto source = "function main() i32 { " + body + " }";
    auto baseline = Driver::createForJIT();
    /** Compare numeric truth tests with the existing consumer. */
    const auto expected = std::get<int32_t>(baseline->executeString(source));
    for (bool optimize : {false, true}) {
      auto driver = Driver::createForJIT("numeric-logic", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), expected)
          << body;
    }
  }
}

/** A numeric logical branch evaluates its right operand only when selected. */
TEST(Tooling_Frontend_ScalarPipeline, ShortCircuitsNumericOperands) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var calls = 0;
    /** Count evaluation of an otherwise skipped operand. */
    function tick() i32 { calls += 1; return 7; }
    /** Skip both calls and preserve the signed integer logical result. */
    function main() i32 {
      var left = 0 and tick();
      var right = 1 or tick();
      return calls + left + right + 43;
    }
  )")),
            42);
}

/** Function values support parameter passing, returned pointers and
 * reassignment. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesTypedFunctionValues) {
  const std::string source = R"(
    /** Increment the input. */
    function increment(value: i32) i32 { return value + 1; }
    /** Double the input. */
    function twice(value: i32) i32 { return value * 2; }
    /** Invoke a selected function pointer. */
    function apply(callback: function (i32) i32, value: i32) i32 { return callback(value); }
    /** Return one of two named function pointers. */
    function choose(flag: bool) function (i32) i32 {
      if (flag) { return twice; }
      return increment;
    }
    /** Replace a pointer and pass it to another function. */
    function main() i32 {
      var callback: function (i32) i32 = increment;
      callback = choose(true);
      return apply(callback, 21);
    }
  )";
  for (bool optimize : {false, true}) {
    {
      auto driver = Driver::createForJIT("function-value", false, optimize);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
    }
  }
}

/** An indirect call evaluates its selected function before its arguments. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesIndirectCallEvaluationOrder) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var order = 0;
    /** Double the selected argument. */
    function twice(value: i32) i32 { return value * 2; }
    /** Record callable evaluation before returning its address. */
    function choose() function (i32) i32 { order = order * 10 + 1; return twice; }
    /** Record argument evaluation. */
    function argument() i32 { order = order * 10 + 2; return 21; }
    /** Verify evaluation order while invoking a returned pointer immediately. */
    function main() i32 { var result = choose()(argument()); return result + order - 12; }
  )")),
            42);
}

/** Global function pointers retain ordered startup and module-qualified
 * storage. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesGlobalFunctionValues) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    module selected {
      /** Return a doubled scalar. */
      public function twice(value: i32) i32 { return value * 2; }
      public var callback: function (i32) i32 = twice;
    }
    /** Call a pointer stored in a module global. */
    function main() i32 { return selected.callback(21); }
  )")),
            42);
}

/** Function values cannot be used as numeric operands or conversion inputs. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsFunctionArithmetic) {
  for (const std::string body :
       {"f += 1; return 0;", "var value = 1; value += f; return value;",
        "return _convert<i32>(f);"}) {
    auto driver = Driver::createForJIT();
    EXPECT_THROW(driver->executeString(
                     "function f() i32 { return 1; } function main() i32 { " +
                     body + " }"),
                 SunError);
  }
}

/** An indirect reference result retains its argument's storage origin. */
TEST(Tooling_Frontend_ScalarPipeline, BorrowsIndirectReferenceResults) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Forward the caller's mutable storage. */
    function identity(value: ref i32) ref i32 { return value; }
    /** Write through an indirectly returned alias. */
    function main() i32 {
      var source = 1;
      var callback = identity;
      var selected: ref i32 = callback(source);
      selected = 42;
      return source;
    }
  )")),
            42);
}

/** A scalar receiver still rejects field updates after callable routing
 * removal. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsScalarMemberUpdate) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(
      driver->executeString(
          "function main() i32 { var x = 1; x.member += 1; return 0; }"),
      SunError);
}

/** Enum tag widths and signedness survive parameters, globals and explicit
 * conversion. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesEnumRepresentations) {
  for (const std::string type :
       {"i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64"}) {
    const std::string source =
        "enum Value " + type + R"( { Small = 1, Answer = 42 }
      var selected = Value.Small;
      /** Return a nominal value without changing its representation. */
      function forward(value: Value) Value { return value; }
      /** Replace global enum storage and convert the returned tag. */
      function main() i32 { selected = Value.Answer; return _convert<i32>(forward(selected)); }
    )";
    {
      auto driver = Driver::createForJIT("enum-width", false, false);
      EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42) << type;
    }
  }
}

/** An exhaustive enum match retains all finite alternatives and borrowed
 * storage. */
TEST(Tooling_Frontend_ScalarPipeline, MatchesBorrowedEnumValues) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    enum Value u64 { Small = 1, Large = 18446744073709551615 }
    /** Match a borrowed value using the declared wide tag. */
    function select(value: const ref Value) i32 {
      return match value { Value.Small => 1, Value.Large => 42 };
    }
    /** Borrow an enum from an inline array. */
    function main() i32 { var values = [Value.Small, Value.Large]; return select(values[1]); }
  )")),
            42);
}

/** Target layout queries preserve fixed-array size and enum alignment. */
TEST(Tooling_Frontend_ScalarPipeline, QueriesSemanticStorageLayout) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    enum Byte u8 { Value }
    /** Query storage using the backend's selected target layout. */
    function main() i32 {
      return _convert<i32>(_sizeof<array<i32, 10>>() + _sizeof<Byte>() + _alignof<Byte>());
    }
  )")),
            42);
}

/** Existing generic constraints select concrete signatures before semantic
 * emission. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesConstrainedSpecializations) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Double a value accepted by the existing numeric constraint. */
    function twice<T: _Numeric>(value: T) T { return value + value; }
    /** Query the size of a constrained integer specialization. */
    function size<T: _Integer>() i64 { return _sizeof<T>(); }
    /** Infer one specialization and explicitly select another. */
    function main() i32 { return twice(19) + _convert<i32>(size<i32>()); }
  )")),
            42);
}

/** Static string values retain embedded zero bytes through globals and calls.
 */
TEST(Tooling_Frontend_ScalarPipeline, PreservesStaticStringValues) {
  const std::string source = R"(
    var text = "a\0b";
    /** Return a static string with its exact byte length. */
    function selected() static_ptr<u8> { return text; }
    /** Read a borrowed static string's element count. */
    function length(value: const ref static_ptr<u8>) i64 { return value.length(); }
    /** Use both direct and indirect static string returns. */
    function main() i32 {
      var callback = selected;
      var local = callback();
      return _convert<i32>(length(local) + selected().length() + 36);
    }
  )";
  {
    auto driver = Driver::createForJIT("static-string", false, false);
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Static pointer accessors evaluate their receiver once and retain its
 * address. */
TEST(Tooling_Frontend_ScalarPipeline, ExtractsStaticPointerAddress) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var calls = 0;
    /** Count accesses while returning static storage. */
    function selected() static_ptr<u8> { calls += 1; return "answer"; }
    /** Compare one extracted address without repeating its receiver. */
    function main() i32 { var pointer = selected().raw(); if (pointer == pointer) { return calls + 41; } return 0; }
  )")),
            42);
}

/** Foreign raw storage supports explicit unsafe scalar reads and writes. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesRawMemoryWithForeignStorage) {
  const std::string source = R"(
    extern function malloc(bytes: u64) raw_ptr<u8>;
    extern function free(pointer: raw_ptr<u8>) void;
    /** Allocate, initialize, read and release one scalar slot. */
    function main() i32 {
      unsafe {
        var pointer = malloc(4);
        if (pointer == null) { return 1; }
        _store<i32>(pointer, 0, 42);
        var result = _load<i32>(pointer, 0);
        free(pointer);
        return result;
      };
    }
  )";
  {
    auto driver = Driver::createForJIT("raw-memory", false, false);
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Null pointers retain their selected type through globals and conditional
 * values. */
TEST(Tooling_Frontend_ScalarPipeline, PreservesNullPointerControlFlow) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var pointer: raw_ptr<u8> = null;
    /** Return one of two typed raw pointers. */
    function select(flag: bool, value: raw_ptr<u8>) raw_ptr<u8> { return flag ? value : null; }
    /** Replace a null global using a literal's static address. */
    function main() i32 {
      if (null != pointer) { return 1; }
      pointer = select(true, "answer");
      if (pointer != null) { return 42; }
      return 0;
    }
  )")),
            42);
}

/** Raw pointer bitcasts preserve the address while changing the pointee type.
 */
TEST(Tooling_Frontend_ScalarPipeline, BitcastsRawPointers) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Cast through a byte pointer before loading the original unsigned byte. */
    function main() i32 {
      var pointer = _bitcast<raw_ptr<i8>>("*".raw());
      return unsafe { _convert<i32>(_load<u8>(pointer, 0)); };
    }
  )")),
            42);
}

/** Raw loads remain rejected before emission when no unsafe scope encloses
 * them. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsUncheckedRawMemory) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Attempt a raw load without an unsafe boundary. */
    function main() i32 { return _convert<i32>(_load<u8>("*".raw(), 0)); }
  )"),
               SunError);
}

/** A raw reference conversion retains an address selected from ordinary
 * storage. */
TEST(Tooling_Frontend_ScalarPipeline, ConvertsRawPointersToReferences) {
  const std::string source = R"(
    /** Write through a raw pointer converted back to a checked reference. */
    function main() i32 {
      var source = 1;
      var pointer = _address_of<i32>(source);
      var selected: ref i32 = unsafe { _to_ref<i32>(pointer); };
      selected = 42;
      return source;
    }
  )";
  {
    auto driver = Driver::createForJIT("raw-reference", false, false);
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** A reference made from a named local raw pointer cannot escape its lifetime.
 */
TEST(Tooling_Frontend_ScalarPipeline, RejectsRawReferenceLifetimeEscape) {
  const std::string source = R"(
    /** Attempt to return a reference constrained by a local pointer's lifetime. */
    function escaped() ref i32 {
      var pointer: raw_ptr<i32> = null;
      return unsafe { _to_ref<i32>(pointer); };
    }
    /** Keep the invalid function uncalled; lifetime checking still rejects it. */
    function main() i32 { return 0; }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_THROW(driver->executeString(source), SunError);
  }
}

/** Unsafe reinterpretation can select a different referent type without
 * changing the address. */
TEST(Tooling_Frontend_ScalarPipeline, ReinterpretsRawReferencePointee) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Read one literal byte through an explicitly reinterpreted signed pointer. */
    function main() i32 { return unsafe { _convert<i32>(_to_ref<i8>("*".raw())); }; }
  )")),
            42);
}

/** Type tests retain existing trait resolution and never execute their
 * operands. */
TEST(Tooling_Frontend_ScalarPipeline, ChecksTypesWithoutEvaluatingOperands) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var calls = 0;
    /** Record any unexpected runtime evaluation of a tested expression. */
    function tick() i32 { calls += 1; return 0; }
    /** Ask both a trait and a concrete type predicate. */
    function main() i32 {
      if (_is<_Integer>(tick()) and _is<i32>(tick())) { return calls + 42; }
      return 0;
    }
  )")),
            42);
}

/** Unsupported Boolean conversion targets still fail in the existing intrinsic
 * analyzer. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsBooleanConversionTarget) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(
                   "function main() i32 { return _convert<bool>(1); }"),
               SunError);
}

/** Selected call conversions retain raw-pointer reads and reference arguments.
 */
TEST(Tooling_Frontend_ScalarPipeline, PreservesRawPointerArgumentConversions) {
  const std::string source = R"(
    /** Write through the reference selected by the call resolver. */
    function update(value: ref i32) void { value = 21; }
    /** Select the scalar overload corresponding to the raw pointer pointee. */
    function twice(value: i32) i32 { return value * 2; }
    /** Keep a wider overload available to verify selection. */
    function twice(value: i64) i64 { return value * 3; }
    /** Forward an address through both established argument conversions. */
    function main() i32 {
      var source = 1;
      var pointer = _address_of<i32>(source);
      update(pointer);
      return twice(pointer);
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Overflow predicates use the common width and evaluate both operands once. */
TEST(Tooling_Frontend_ScalarPipeline,
     ChecksDivisionOverflowWithOrderedOperands) {
  const std::string source = R"(
    var calls = 0;
    /** Record the order of the two unsigned operands. */
    function operand(value: u64) u64 { calls = calls * 10 + _convert<i32>(value); return value; }
    /** Check signed boundaries and unsigned operand evaluation. */
    function main() i32 {
      var minimum: i8 = -128;
      if (not _division_overflows(minimum, -1i8)) { return 1; }
      if (_division_overflows(minimum, 1i8)) { return 2; }
      if (_division_overflows(minimum, -1i64)) { return 3; }
      if (_division_overflows(operand(1u64), operand(2u64))) { return 4; }
      return calls + 30;
    }
  )";
  {
    auto driver = Driver::createForJIT();
    EXPECT_EQ(std::get<int32_t>(driver->executeString(source)), 42);
  }
}

/** Selected bit intrinsics retain width, zero behavior, and argument order. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesResolvedBitIntrinsics) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var calls = 0;
    /** Record ordered evaluation before returning an unsigned operand. */
    function operand(value: i32) u64 { calls = calls * 10 + value; return 18446744073709551615u64; }
    /** Exercise each fixed-width bit operation through semantic output. */
    function main() i32 {
      if (_mul_hi_u64(operand(1), operand(2)) != 18446744073709551614u64) { return 1; }
      if (_ctlz_u64(0u64) != 64u64 or _cttz_u64(0u64) != 64u64) { return 2; }
      if (_ctlz_u64(1u64) != 63u64 or _cttz_u64(8u64) != 3u64) { return 3; }
      if (_bswap_u16(258u16) != 513u16) { return 4; }
      if (_bswap_u32(1u32) != 16777216u32) { return 5; }
      if (_bswap_u64(1u64) != 72057594037927936u64) { return 6; }
      return calls + 30;
    }
  )")),
            42);
}

/** Raw allocation, copying, overlap, filling, and typed access share existing
 * generators. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesResolvedMemoryIntrinsics) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Exercise raw memory operations under their required unsafe boundary. */
    function main() i32 {
      return unsafe {
        var first = _malloc(24);
        var second = _aligned_alloc(24, 32);
        if (first == null or second == null) { _free(first); _free(second); return 1; }
        _memset(first, 0, 24);
        _store_i64(first, 0, 42);
        _memcpy(second, first, 24);
        _memmove(_ptr_offset(second, 8), second, 16);
        var result = _convert<i32>(_load_i64(second, 1));
        if (_alignment_padding(second, 32) != 0i64) { result = 2; }
        _free(second);
        _free(first);
        result;
      };
    }
  )")),
            42);
}

/** An if at the end of a block preserves matching values from its arms. */
TEST(Tooling_Frontend_ScalarPipeline, ReturnsTrailingIfValue) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Select a trailing branch value inside an unsafe expression block. */
    function main() i32 {
      var selected = true;
      return unsafe { if (selected) { 42; } else { 0; } };
    }
  )")),
            42);
}

/** Printing preserves argument conversions, string behavior, and Unicode
 * output. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesResolvedPrintIntrinsics) {
  auto driver = Driver::createForJIT();
  testing::internal::CaptureStdout();
  auto result = driver->executeString(R"(
    /** Print through every selected scalar output representation. */
    function main() i32 {
      _print_i32(-2);
      _print_char(' ');
      _print_i64(3i64);
      _print_char(' ');
      _print_u64(4294967295u32);
      _print_char(' ');
      _print_f64(4.5);
      _print_char(' ');
      _println_str("ok");
      _print_bytes(_bitcast<raw_ptr<i8>>("ab".raw()), 2);
      _print_newline();
      return 42;
    }
  )");
  const auto output = testing::internal::GetCapturedStdout();
  EXPECT_EQ(std::get<int32_t>(result), 42);
  EXPECT_EQ(output, "-2 3 4294967295 4 ok\nab\n");
}

/** Atomics preserve selected widths, old values, and acquire-release
 * operations. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesResolvedAtomicIntrinsics) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Exercise typed atomic operations on live aligned local storage. */
    function main() i32 {
      var small = 0;
      var wide = 0i64;
      var unsignedWide = 0u64;
      return unsafe {
        var p = _address_of<i32>(small);
        var q = _address_of<i64>(wide);
        var r = _address_of<u64>(unsignedWide);
        _atomic_store_i32(p, 20);
        if (_atomic_fetch_add_i32(p, 3) != 20) { return 1; }
        if (_atomic_fetch_sub_i32(p, 2) != 23) { return 2; }
        if (_atomic_cmpxchg_i32(p, 21, 42) != 21) { return 3; }
        _atomic_store_i64(q, -5i64);
        if (_atomic_fetch_add_i64(q, 3i64) != -5i64) { return 4; }
        if (_atomic_fetch_sub_i64(q, 2i64) != -2i64) { return 5; }
        if (_atomic_cmpxchg_i64(q, -4i64, 42i64) != -4i64) { return 6; }
        _atomic_store_u64(r, 18446744073709551615u64);
        if (_atomic_fetch_add_u64(r, 1u64) != 18446744073709551615u64) { return 7; }
        if (_atomic_fetch_sub_u64(r, 1u64) != 0u64) { return 8; }
        if (_atomic_cmpxchg_u64(r, 18446744073709551615u64, 42u64) != 18446744073709551615u64) { return 9; }
        _atomic_fence_release();
        _atomic_fence_acquire();
        if (_atomic_load_i64(q) != 42i64 or _atomic_load_u64(r) != 42u64) { return 10; }
        _atomic_load_i32(p);
      };
    }
  )")),
            42);
}

/** Native IO calls preserve negative-descriptor failures without external side
 * effects. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesResolvedNativeIoIntrinsics) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Exercise file and socket status propagation using invalid descriptors. */
    function main() i32 {
      return unsafe {
        if (__file_close(-1) >= 0) { return 1; }
        if (__lseek(-1, 0, 0) >= 0i64) { return 2; }
        if (__fsync(-1) >= 0) { return 3; }
        if (__ftruncate(-1, 0) >= 0) { return 4; }
        if (__write(-1, null, 0) >= 0i64) { return 5; }
        if (__read(-1, null, 0) >= 0i64) { return 6; }
        if (__listen(-1, 1) >= 0) { return 7; }
        if (__shutdown(-1, 0) >= 0) { return 8; }
        if (__bind_ipv4(-1, 0, 0) >= 0) { return 9; }
        if (__connect_ipv4(-1, 0, 0) >= 0) { return 10; }
        if (__accept_fd(-1) >= 0) { return 11; }
        42;
      };
    }
  )")),
            42);
}

/** Target predicates omit impossible calls before linking their native symbols.
 */
TEST(Tooling_Frontend_ScalarPipeline, PrunesUnavailableTargetBranches) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Deliberately unavailable symbol on an impossible target branch. */
    extern "C" function sun_migration_unavailable_symbol() i32;
    /** No compilation target is both Linux and Windows. */
    function main() i32 {
      if (_target_is("linux") and _target_is("windows")) {
        return unsafe { sun_migration_unavailable_symbol(); };
      }
      return 42;
    }
  )")),
            42);
}

/** Vector operations preserve scalar pointer arguments and target-dependent
 * allocation. */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesResolvedVectorIntrinsics) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Fill and combine vector lanes in checked scratch and aligned heap storage. */
    function main() i32 {
      return unsafe {
        var a = _bitcast<raw_ptr<f32>>(_stack_alloc(32));
        var b = _bitcast<raw_ptr<f32>>(_stack_alloc(32));
        var output = _bitcast<raw_ptr<f32>>(_aligned_malloc<f32>(32));
        if (output == null) { return 1; }
        _simd_f32x8_splat(a, 6.0f32);
        _simd_f32x8_splat(b, 7.0f32);
        _simd_f32x8_mul(output, a, b);
        var result = _convert<i32>(_load<f32>(output, 7));
        _simd_f32x4_copy(a, output);
        if (_load<f32>(a, 3) != 42.0f32) { result = 2; }
        _free(output);
        result;
      };
    }
  )")),
            42);
}

/** Raw scalar initialization preserves default zero, selected values, and no-op
 * destruction. */
TEST(Tooling_Frontend_ScalarPipeline, InitializesResourceFreeRawStorage) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var calls = 0;
    /** Record pointer evaluation even when the element has no destructor. */
    function pointer(value: raw_ptr<i32>) raw_ptr<i32> { calls += 1; return value; }
    /** Initialize scalar storage and release it after explicit destruction. */
    function main() i32 {
      return unsafe {
        var allocation = _malloc(8);
        var address = _bitcast<raw_ptr<i32>>(allocation);
        if (address == null) { return 1; }
        _init<i32>(address);
        if (_load<i32>(address, 0) != 0) { _free(allocation); return 2; }
        _init<i32>(address, 41);
        var result = _load<i32>(address, 0);
        _deinit<i32>(pointer(address));
        _free(allocation);
        result + calls;
      };
    }
  )")),
            42);
}

/** Payload enums retain inline storage across construction, calls, and matches.
 */
TEST(Tooling_Frontend_ScalarPipeline, ExecutesScalarPayloadEnums) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Carry either a pair of integers or no payload. */
    enum Pair { Values(i32, i64), Empty }
    /** Return a freshly constructed inline enum. */
    function make() Pair { return Pair.Values(20, 22i64); }
    /** Inspect payloads without consuming the caller's enum storage. */
    function read(value: ref Pair) i32 {
      return match value { Pair.Values(a, b) => a + _convert<i32>(b), Pair.Empty => 0 };
    }
    /** Move a constructed enum and inspect the resulting owner twice. */
    function main() i32 {
      var first = make();
      var second = first;
      if (read(second) != 42) { return 1; }
      return read(second);
    }
  )")),
            42);
}

/** Payload enum transfers invalidate the previous owner even when payloads need
 * no drop. */
TEST(Tooling_Frontend_ScalarPipeline, RejectsPayloadEnumReadAfterMove) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Carry one owned scalar payload. */
    enum Value { Some(i32), None }
    /** Attempt to read the former owner after an explicit value transfer. */
    function main() i32 {
      var first = Value.Some(42);
      var second = first;
      return match first { Value.Some(value) => value, Value.None => 0 };
    }
  )"),
               SunError);
}

/** Arrays retain inline payload enum storage when constructed and indexed. */
TEST(Tooling_Frontend_ScalarPipeline, StoresPayloadEnumsInArrays) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Carry an integer inside inline enum storage. */
    enum Value { Some(i32), None }
    /** Borrow an array element without moving its owner. */
    function read(value: ref Value) i32 {
      return match value { Value.Some(n) => n, Value.None => 0 };
    }
    /** Construct and inspect two distinct inline elements. */
    function main() i32 {
      var values = [Value.Some(20), Value.Some(22)];
      return read(values[0]) + read(values[1]);
    }
  )")),
            42);
}

/** Raw initialization and loads transfer resource-free enum storage explicitly.
 */
TEST(Tooling_Frontend_ScalarPipeline, InitializesPayloadEnumRawStorage) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Carry an integer inside inline enum storage. */
    enum Value { Some(i32), None }
    /** Initialize raw storage, read its value, and release the allocation. */
    function main() i32 {
      return unsafe {
        var allocation = _malloc(_sizeof<Value>());
        var address = _bitcast<raw_ptr<Value>>(allocation);
        _init<Value>(address, Value.Some(42));
        var value = _load<Value>(address, 0);
        var result = match value { Value.Some(n) => n, Value.None => 0 };
        _deinit<Value>(address);
        _free(allocation);
        result;
      };
    }
  )")),
            42);
}

/** C trailing arguments retain integer signs, floating precision and string
 * data. */
TEST(Tooling_Frontend_ScalarPipeline, PromotesForeignVariadicArguments) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    extern function snprintf(buffer: raw_ptr<i8>, size: u64, format: raw_ptr<u8>, ...) i32;
    /** Format promoted values in explicitly allocated storage. */
    function main() i32 {
      var negative: i8 = -7;
      var positive: u8 = 255;
      var fraction: f32 = 1.5;
      return unsafe {
        var buffer: raw_ptr<i8> = _malloc(64);
        var size = snprintf(buffer, 64u64, "%d %u %.1f %s", negative, positive, fraction, "ok");
        var first = _load<u8>(buffer, 0);
        _free(buffer);
        if (size != 13 or first != 45u8) { return 1; }
        42;
      };
    }
  )")),
            42);
}

/** A fallible semantic entrypoint preserves the native argument convention. */
TEST(Tooling_Frontend_ScalarPipeline, PassesArgumentsToThrowingMain) {
  auto driver = Driver::createForJIT();
  const char* arguments[] = {"program", "argument", nullptr};
  EXPECT_EQ(std::get<int32_t>(
                driver->executeString(R"(
    /** Return a value derived from the supplied argument count. */
    function main(argc: i32, argv: raw_ptr<raw_ptr<i8>>) i32 throws {
      return argc + 40;
    }
  )",
                                      2, const_cast<char**>(arguments))),
            42);
}

/** The JIT reads the established pointer-and-length result representation. */
TEST(Tooling_Frontend_ScalarPipeline, ReturnsStringFromSemanticMain) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<std::string>(driver->executeString(R"(
    /** Return stable literal storage to the JIT caller. */
    function main() static_ptr<u8> { return "hello"; }
  )")),
            "hello");
}

/** Pointer reinterpretation preserves its address through the semantic
 * pipeline. */
TEST(Tooling_Frontend_ScalarPipeline, ReinterpretsRawPointerElementType) {
  auto driver = Driver::createForJIT("semantic_pointer_reinterpret");
  EXPECT_EQ(driver->executeString(R"(
    /** Reinterpret an existing address and recover its original element. */
    function main() i32 {
      var value: i32 = 42;
      return unsafe {
        var bytes = _ptr_as_raw<u8>(_address_of<i32>(value));
        var integers = _ptr_as_raw<i32>(bytes);
        _load<i32>(integers, 0);
      };
    }
  )"),
            42);
}

/** Arrays retain both components of immutable string handles. */
TEST(Tooling_Frontend_ScalarPipeline, StoresStaticPointersInFixedArray) {
  auto driver = Driver::createForJIT("semantic_static_pointer_array");
  EXPECT_EQ(driver->executeString(R"(
    /** Read a selected string handle from inline array storage. */
    function main() i32 {
      var values: array<static_ptr<u8>, 2> = ["abc", "hello"];
      return _convert<i32>(values[1].length()) + 37;
    }
  )"),
            42);
}

/** Returning a void expression evaluates its effects before leaving the caller.
 */
TEST(Tooling_Frontend_ScalarPipeline, ReturnsVoidCallAfterItsEffects) {
  auto driver = Driver::createForJIT("semantic_void_return");
  EXPECT_EQ(driver->executeString(R"(
    var result: i32 = 0;
    /** Record the effect of the returned call. */
    function update() void { result = 42; }
    /** Return the void expression without executing the following assignment. */
    function forward() void { return update(); result = 1; }
    /** Read the completed effect. */
    function main() i32 { forward(); return result; }
  )"),
            42);
}

/** A borrowed integer keeps its original width during overload selection. */
TEST(Tooling_Frontend_ScalarPipeline, SelectsMatchingBorrowRepresentation) {
  auto driver = Driver::createForJIT("semantic_borrow_overload");
  EXPECT_EQ(driver->executeString(R"(
    /** Distinguish the wider overload. */
    function choose(value: const ref i64, marker: i64) i32 { return 1; }
    /** Select the overload matching the borrowed storage. */
    function choose(value: const ref i32, marker: i32) i32 { return value; }
    /** Keep reference arguments from matching an incompatible integer width. */
    function main() i32 {
      var value: i32 = 42;
      var reference: ref i32 = value;
      return choose(reference, reference);
    }
  )"),
            42);
}

/** Raw fixed-array storage preserves its elements across initialization and
 * load. */
TEST(Tooling_Frontend_ScalarPipeline, InitializesRawFixedArray) {
  auto driver = Driver::createForJIT("semantic_raw_array");
  EXPECT_EQ(driver->executeString(R"(
    /** Initialize inline array storage and read both elements before releasing it. */
    function main() i32 {
      return unsafe {
        var allocation = _malloc(_sizeof<array<i32, 2>>());
        var address = _ptr_as_raw<array<i32, 2>>(allocation);
        _init<array<i32, 2>>(address, [20, 22]);
        var values = _load<array<i32, 2>>(address, 0);
        var result = values[0] + values[1];
        _deinit<array<i32, 2>>(address);
        _free(allocation);
        result;
      };
    }
  )"),
            42);
}

/** Explicit instantiation and aliases retain the selected specialized type. */
TEST(Tooling_Frontend_ScalarPipeline, PublishesExplicitTypeAliases) {
  auto driver = Driver::createForJIT("semantic_type_alias");
  EXPECT_EQ(driver->executeString(R"(
    /** Store a value in the explicitly selected element type. */
    class Box<T> {
      public var value: T;
      /** Move the supplied value into the new box. */
      init(value: T) { this.value = value; }
    }
    declare Box<i32>;
    declare IntBox = Box<i32>;
    /** Construct the resolved alias and read its stored value. */
    function main() i32 {
      var box: IntBox = Box<i32>(42);
      return box.value;
    }
  )"),
            42);
}
