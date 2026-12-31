#include "../support/analysis_construction.h"
/** Exercises semantic preparation around the pure inference boundary. */
#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <sstream>
#include <vector>

#include "driver/execution_utils.h"
#include "parsing/lowering_pass.h"
#include "parsing/parser.h"
#include "semantic_analysis/analysis_context.h"
#include "semantic_analysis/declarations/records/function_declaration_record.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/nodes/call_node.h"
#include "semantic_analysis/program/nodes/convert_node.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program_analysis_result.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "serialization/ast_deserializer.h"
#include "serialization/ast_serializer.h"

/** Calls retain the return type of the selected overload, including modules. */
TEST(TypeAnalysis_Integration, SelectedOverloadAndGenericCall) {
  EXPECT_EQ(sun::driver::executeString(R"(
    /** Supplies overloaded and generic call targets. */
    public module values {
      /** Return the narrow overload result. */
      public function choose(x: i32) i32 { return 3; }
      /** Return the wide overload result. */
      public function choose(x: bool) i64 { return 42; }
      /** Preserve the argument type and value. */
      public function identity<T>(x: T) T { return x; }
    }
    /** Exercise the prepared types and return the result. */
    function main() i64 {
      return values.identity(values.choose(true));
    }
  )"),
            42);
}

/** Expected types reach literals while unsafe bodies retain their checked
 * result. */
TEST(TypeAnalysis_Integration, ContextualLiteralsAndUnsafeResult) {
  EXPECT_EQ(sun::driver::executeString(R"(
    /** Exercise the prepared types and return the result. */
    function main() i32 {
      var narrow: u8 = 7;
      var result: u8 = true ? narrow : 9;
      var from_block = unsafe { var local: i32 = 35; local; };
      return result + from_block;
    }
  )"),
            42);
}

/** Lambda result typing preserves capture metadata and parameter types. */
TEST(TypeAnalysis_Integration, LambdaCaptureResult) {
  EXPECT_EQ(sun::driver::executeString(R"(
    /** Exercise the prepared types and return the result. */
    function main() i32 {
      var value: i32 = 40;
      var read = [const ref value](extra: i32) => i32 { return value + extra; };
      return read(2);
    }
  )"),
            42);
}

/** Helpers for checking semantic results across a syntax round trip. */
namespace {
/** Collect resolved calls from independently owned semantic output. */
std::vector<const sun::semantic_analysis::program::CallNode*> collectCalls(
    const sun::semantic_analysis::program::SemanticUnit& program) {
  std::vector<const sun::semantic_analysis::program::CallNode*> calls;
  for (auto id : program.tree().ids()) {
    if (const auto* call =
            dynamic_cast<const sun::semantic_analysis::program::CallNode*>(
                &program.tree().node(id))) {
      calls.push_back(call);
    }
  }
  return calls;
}
}  // namespace

/** Reanalysis restores the same selected declarations and numeric conversions.
 */
TEST(TypeAnalysis_Integration, CallFactsAfterSyntaxRoundTrip) {
  using namespace sun::semantic_analysis;
  using namespace sun::types;
  std::istringstream input;
  sun::parsing::Parser parser(input);
  auto original = parser.parseString(R"(
    /** Provide an overloaded call target. */
    function choose(x: i32) i32 { return x; }
    /** Provide an overloaded call target. */
    function choose(x: bool) i64 { return 42; }
    /** Accept a widened integer argument. */
    function widen(x: i64) i64 { return x; }
    /** Exercise the prepared types and return the result. */
    function main() i64 {
      var small: i16 = 7;
      var wide = widen(small);
      return choose(true);
    }
  )");
  sun::parsing::LoweringPass().run(*original);
  SemanticAnalyzer analyzer(std::make_shared<ProgramInterface>());
  const auto beforeProgram =
      sun::test::analyzeAndBuild(analyzer, *original, std::string(64, 'a'));
  const auto before = collectCalls(*beforeProgram);
  ASSERT_EQ(before.size(), 2u);
  ASSERT_EQ(before[0]->arguments.size(), 1u);
  const auto* conversion = dynamic_cast<const program::ConvertNode*>(
      &beforeProgram->tree().node(before[0]->arguments.front()));
  ASSERT_NE(conversion, nullptr);
  EXPECT_EQ(conversion->integerConversion,
            program::IntegerConversion::SignExtend);
  EXPECT_EQ(beforeProgram->types().getTypeRecord(before[1]->type).bitWidth,
            64u);
  const auto& selected =
      beforeProgram->declarations()
          .getDefinedRecord<sun::semantic_analysis::FunctionDeclarationRecord>(
              before[1]->callee);
  EXPECT_EQ(selected.name, "choose");
  const auto& signature = beforeProgram->types().getTypeRecord(selected.type);
  ASSERT_EQ(signature.parameters.size(), 1u);
  EXPECT_EQ(
      beforeProgram->types().getTypeRecord(signature.parameters.front()).kind,
      program::TypeKind::Bool);

  sun::serialization::ASTSerializer serializer;
  sun::serialization::ASTDeserializer deserializer;
  auto restored =
      deserializer.deserializeProgram(serializer.serializeProgram(*original));
  SemanticAnalyzer other(std::make_shared<ProgramInterface>());
  const auto afterProgram =
      sun::test::analyzeAndBuild(other, *restored, std::string(64, 'a'));
  const auto after = collectCalls(*afterProgram);
  ASSERT_EQ(after.size(), before.size());
  for (size_t i = 0; i < after.size(); ++i) {
    EXPECT_EQ(afterProgram->persistentId(after[i]->callee),
              beforeProgram->persistentId(before[i]->callee));
    EXPECT_EQ(afterProgram->persistentId(after[i]->type),
              beforeProgram->persistentId(before[i]->type));
    ASSERT_EQ(after[i]->arguments.size(), before[i]->arguments.size());
    for (size_t j = 0; j < after[i]->arguments.size(); ++j) {
      const auto& actual = afterProgram->tree().node(after[i]->arguments[j]);
      const auto& expected =
          beforeProgram->tree().node(before[i]->arguments[j]);
      EXPECT_EQ(actual.kind(), expected.kind());
      EXPECT_EQ(afterProgram->persistentId(actual.type),
                beforeProgram->persistentId(expected.type));
    }
  }
}

/** A variadic generic method records its concrete signature before result
 * typing. */
TEST(TypeAnalysis_Integration, VariadicMethodSelectedSignature) {
  EXPECT_EQ(sun::driver::executeString(R"(
    /** Supplies a variadic generic method. */
    class Factory {
      /** Preserve the first argument across a variadic call. */
      public method first<T>(value: T, args...) T { return value; }
    }
    /** Exercise the prepared types and return the result. */
    function main() i64 {
      var factory = Factory();
      return factory.first<i64>(42, true);
    }
  )"),
            42);
}

/** Replacing a builder does not promote failed session types to completed ones.
 */
TEST(TypeAnalysis_Integration, ReplacementBuilderPreservesTypeFailure) {
  using namespace sun::semantic_analysis;
  using namespace sun::semantic_analysis::program;
  auto state = std::make_shared<ProgramInterface>();
  AnalysisContext context(state);
  sun::semantic_analysis::ProgramAnalysisResult checked(state);
  const auto failed = state->types->reserveType();
  state->types->failType(failed);
  {
    SemanticUnitBuilder builder(checked);
    EXPECT_EQ(builder.state(failed), RecordState::Failed);
  }
  SemanticUnitBuilder replacement(checked);
  EXPECT_EQ(replacement.state(failed), RecordState::Failed);
  EXPECT_THROW(replacement.type(failed), sun::support::SunError);
  const auto snapshot = replacement.takeSnapshot();
  EXPECT_EQ(snapshot->type(failed), nullptr);
}
