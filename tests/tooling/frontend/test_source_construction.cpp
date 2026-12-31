/** @file Tests builder ownership of temporary source construction state. */
#include <gtest/gtest.h>

#include <memory>

#include "ast/bool_literal_ast.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program_analysis_result.h"
#include "semantic_analysis/program_interface.h"

/** Keeps source construction tests independent of the analyzer orchestrator. */
namespace {
using sun::semantic_analysis::ProgramInterface;
using sun::semantic_analysis::program::SemanticUnitBuilder;

/** Builders sharing checked facts retain separate source mappings. */
TEST(Tooling_Frontend_SourceConstruction, BuildersDoNotShareSourceMappings) {
  auto state = std::make_shared<ProgramInterface>();
  sun::semantic_analysis::ProgramAnalysisResult checked(state);
  SemanticUnitBuilder first(checked);
  SemanticUnitBuilder second(checked);
  sun::ast::BoolLiteralAST literal(true);
  first.constructValue(literal);

  const auto empty = second.finishProgramConstruction();
  EXPECT_TRUE(empty->sourceValues().empty());
  EXPECT_EQ(empty->tree().size(), 0u);
  const auto populated = first.finishProgramConstruction();
  EXPECT_EQ(populated->sourceValues().size(), 1u);
  EXPECT_EQ(populated->tree().size(), 1u);
}

/** Copying syntax into semantic origins preserves both ends of its range. */
TEST(Tooling_Frontend_SourceConstruction, OriginsPreserveCompleteSourceRanges) {
  auto state = std::make_shared<ProgramInterface>();
  sun::semantic_analysis::ProgramAnalysisResult checked(state);
  SemanticUnitBuilder builder(checked);
  sun::ast::BoolLiteralAST literal(true);
  sun::support::SourceLocation location(3, 5, 24, "literal.sun");
  location.setEnd(3, 9, 28);
  literal.setLocation(location);
  builder.constructValue(literal);
  const auto program = builder.finishProgramConstruction();
  ASSERT_EQ(program->sourceValues().size(), 1u);
  const auto& stored =
      program->source(program->sourceValues().front().origin.syntax);
  EXPECT_EQ(stored.filePath, location.filePath);
  EXPECT_EQ(stored.offset, location.offset);
  EXPECT_EQ(stored.line, location.line);
  EXPECT_EQ(stored.column, location.column);
  EXPECT_EQ(stored.endOffset, location.endOffset);
  EXPECT_EQ(stored.endLine, location.endLine);
  EXPECT_EQ(stored.endColumn, location.endColumn);
}
}  // namespace
