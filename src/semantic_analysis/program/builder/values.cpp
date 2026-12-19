/** @file Builds constants, arithmetic, comparisons and aggregate values. */
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "semantic_analysis/program/builder/expression_inputs.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/compare_node.h"
#include "semantic_analysis/program/nodes/constant_node.h"
#include "semantic_analysis/program/nodes/construct_node.h"
#include "semantic_analysis/program/nodes/floating_node.h"
#include "semantic_analysis/program/nodes/integer_binary_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/program/type.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

SemanticNodeId SemanticUnitBuilder::buildCompare(
    TypeId type, SourceOrigin origin, ComparisonOperation operation,
    bool isUnsigned, SemanticNodeId left, SemanticNodeId right) {
  CompareNode node(type, origin, operation, isUnsigned, left, right);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildConstant(
    TypeId type, ValueCategory category, SourceOrigin origin,
    std::string spelling, std::optional<ConstantEvalResult> evaluated) {
  ConstantNode node(type, category, origin, spelling);
  node.constantEvalResult = std::move(evaluated);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildConstruct(
    TypeId type, ValueCategory category, SourceOrigin origin,
    DeclarationId constructor, std::vector<SemanticNodeId> arguments,
    ConstructOptions options) {
  ConstructNode node(type, category, origin, constructor, arguments);
  node.variant = std::move(options.variant);
  node.fields = std::move(options.fields);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildFloating(TypeId type,
                                                  SourceOrigin origin,
                                                  FloatingOperation operation,
                                                  SemanticNodeId left,
                                                  SemanticNodeId right) {
  FloatingNode node(type, origin, operation, left, right);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildIntegerBinary(
    TypeId type, SourceOrigin origin, IntegerBinaryOperation operation,
    SemanticNodeId left, SemanticNodeId right) {
  IntegerBinaryNode node(type, origin, operation, left, right);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildConstruct(
    const ResolvedConstruction& input) {
  return buildConstruct(input.type, ValueCategory::Value, input.origin,
                        input.constructor, input.arguments,
                        {input.variant, input.fields});
}

SemanticNodeId SemanticUnitBuilder::constant(TypeId type, SourceOrigin source,
                                             uint64_t bits) {
  ConstantNode node(type, ValueCategory::Value, source);
  const auto width = scalarWidth(type);
  if (width < 64) {
    bits &= (uint64_t(1) << width) - 1;
  }
  node.constantEvalResult =
      ConstantEvalResult{type,
                         this->type(type).kind == TypeKind::Float
                             ? ConstantEvalResultKind::Float
                             : ConstantEvalResultKind::Integer,
                         bits,
                         {},
                         {}};
  return add(node);
}

ComparisonOperation SemanticUnitBuilder::comparison(
    ComparisonOperation operation, TypeId type) const {
  if (this->type(type).kind != TypeKind::Float) {
    return operation;
  }

  switch (operation) {
    case ComparisonOperation::Equal:
      return ComparisonOperation::FloatEqual;
    case ComparisonOperation::NotEqual:
      return ComparisonOperation::FloatNotEqual;
    case ComparisonOperation::Less:
      return ComparisonOperation::FloatLess;
    case ComparisonOperation::LessEqual:
      return ComparisonOperation::FloatLessEqual;
    case ComparisonOperation::Greater:
      return ComparisonOperation::FloatGreater;
    case ComparisonOperation::GreaterEqual:
      return ComparisonOperation::FloatGreaterEqual;
    default:
      support::logAndThrowError("Unsupported floating-point comparison");
  }
}

}  // namespace sun::semantic_analysis::program
