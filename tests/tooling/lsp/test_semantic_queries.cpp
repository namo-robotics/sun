/** @file Editor semantic queries retain no syntax or analyzer ownership. */
#include <gtest/gtest.h>

#include "driver/driver.h"
#include "driver/execution_utils.h"
#include "lsp/semantic_queries.h"
#include "support/source_location.h"

/** Editor analysis retains its syntax when preparation fails after lowering. */
TEST(Tooling_Lsp_SemanticQueries, preserves_syntax_after_preparation_error) {
  sun::driver::initTestEnvironment();
  auto driver = sun::driver::Driver::createForAOT("semantic_queries");
  auto output = driver->analyzeString(
      "/** Requires interpolation support from the standard library. */\n"
      "function main() void { var message = `Value: ${1}`; }");
  ASSERT_TRUE(output.error);
  EXPECT_NE(output.error->getMessage().find(
                "String interpolation requires the standard library"),
            std::string::npos);
  ASSERT_NE(output.ast, nullptr);
  EXPECT_FALSE(output.ast->getBody().empty());
  EXPECT_EQ(output.semantic, nullptr);
}

/** Queries retain a completed expression after the frontend session is
 * destroyed. */
TEST(Tooling_Lsp_SemanticQueries, survives_frontend_destruction) {
  sun::driver::initTestEnvironment();
  auto driver = sun::driver::Driver::createForAOT("semantic_queries");
  const std::string source =
      "function main() i32 { var value = 42; return value; }";
  auto output = driver->analyzeString(source, "/semantic_queries.sun");
  ASSERT_FALSE(output.error) << output.error->what();
  ASSERT_NE(output.programInterface, nullptr);
  output.ast.reset();
  output.programInterface.reset();
  driver.reset();
  sun::support::SourceLocation position(1, 1, source.rfind("value"),
                                        "/semantic_queries.sun");
  position.endOffset = position.offset + 5;
  sun::lsp::SemanticQueries queries(output.semantic.get(),
                                    output.partial.get());
  EXPECT_EQ(queries.renderType(queries.typeAt(position)), "i32");
  const auto* value = queries.valueAt(position);
  ASSERT_NE(value, nullptr);
  const auto* declaration = queries.declaration(value->target);
  ASSERT_NE(declaration, nullptr);
  EXPECT_EQ(declaration->name, "value");
}

/** An error preserves earlier expression results without publishing the
 * program. */
TEST(Tooling_Lsp_SemanticQueries, preserves_results_before_error) {
  sun::driver::initTestEnvironment();
  auto driver = sun::driver::Driver::createForAOT("semantic_queries");
  const std::string source =
      "function main() i32 { var value = 42; var copy = value; return unknown; "
      "}";
  auto output = driver->analyzeString(source, "/semantic_queries.sun");
  ASSERT_TRUE(output.error);
  ASSERT_EQ(output.semantic, nullptr);
  ASSERT_NE(output.partial, nullptr);
  ASSERT_NE(output.programInterface, nullptr);
  output.ast.reset();
  output.programInterface.reset();
  driver.reset();
  sun::support::SourceLocation position(1, 1, source.rfind("value"),
                                        "/semantic_queries.sun");
  position.endOffset = position.offset + 5;
  sun::lsp::SemanticQueries queries(nullptr, output.partial.get());
  EXPECT_EQ(queries.renderType(queries.typeAt(position)), "i32");
}
