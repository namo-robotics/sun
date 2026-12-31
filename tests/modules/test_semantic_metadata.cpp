#include "../support/analysis_construction.h"
/** @file Checks Moon metadata serialization independently of syntax
 * annotations. */
#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>

#include "ast.pb.h"
#include "moon_bundling/semantic_metadata_types.h"
#include "parsing/lowering_pass.h"
#include "parsing/parser.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"

/** Keeps published-program fixtures local to these serialization checks. */
namespace {
using namespace sun::semantic_analysis::program;
using sun::semantic_analysis::DeclarationKind;

/** Analyze fixture source and destroy syntax before testing metadata consumers.
 */
std::unique_ptr<const SemanticUnit> analyzeMetadata(const std::string& source) {
  auto parser = sun::parsing::Parser::createStringParser(source);
  auto syntax = parser.parseProgram();
  sun::parsing::LoweringPass().run(*syntax);
  auto results = std::make_shared<sun::semantic_analysis::ProgramInterface>();
  sun::semantic_analysis::SemanticAnalyzer analyzer(results);
  return sun::test::analyzeAndBuild(analyzer, *syntax, std::string(64, 'a'));
}

/** Specialized nominal exports retain their template's exact persistent
 * identity. */
TEST(Modules_SemanticMetadata, exports_specialized_nominal_without_syntax) {
  auto program = analyzeMetadata(R"(
    /** Owns one element. */
    class Box<T> { var value: T; }
    var box: Box<i32> = { value: 42 };
  )");
  bool found = false;
  for (auto id : program->declarations().ids()) {
    const auto& declaration = program->declarations().getDefinedRecord(id);
    if (declaration.getKind() != DeclarationKind::Variable ||
        declaration.name != "box") {
      continue;
    }
    const auto& type = program->types().getTypeRecord(declaration.getType());
    const auto& instance =
        program->declarations().getDefinedRecord(type.declaration);
    ASSERT_TRUE(instance.getSpecialization());
    const auto metadata =
        sun::moon_bundling::exportSemanticType(*program, declaration.getType());
    EXPECT_EQ(
        metadata.declaration_persistent_id(),
        program->persistentId(instance.getSpecialization()->origin).encoding());
    ASSERT_EQ(metadata.type_arguments_size(), 1);
    EXPECT_EQ(metadata.type_arguments(0).base_name(), "i32");
    found = true;
  }
  EXPECT_TRUE(found);
}

/** Integer constants retain exact unsigned bits rather than converting through
 * double. */
TEST(Modules_SemanticMetadata, exports_exact_integer_without_syntax) {
  auto program = analyzeMetadata("const limit: u64 = 18446744073709551615u64;");
  ASSERT_EQ(program->initializationOrder().size(), 1u);
  const auto& initializer = program->initializationOrder().front();
  ASSERT_TRUE(initializer.constantEvalResult);
  sun::proto::ast::ConstantValue metadata;
  sun::moon_bundling::exportSemanticConstant(
      *program, *initializer.constantEvalResult, metadata);
  EXPECT_EQ(metadata.integer_bits(), UINT64_MAX);
  EXPECT_EQ(metadata.bit_width(), 64u);
}
}  // namespace
