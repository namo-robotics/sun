/** @file Assembles resolved representation conversions and borrow
 * compatibility. */
#include <utility>

#include "construction_checks.h"
#include "semantic_analysis/program/builder/expression_inputs.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/conversion_kind.h"
#include "semantic_analysis/program/nodes/convert_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/program/type.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
using builder_detail::require;

void SemanticUnitBuilder::authorizeNominalBorrow(TypeId source, TypeId target) {
  const auto& from = type(source);
  const auto& to = type(target);
  require(from.kind == TypeKind::Nominal && to.kind == TypeKind::Nominal &&
              source != target,
          "Compatible library borrows require distinct nominal types");
  if (!active().acceptsNominalBorrow(source, target)) {
    active().nominalBorrows_.emplace_back(source, target);
  }
}

SemanticNodeId SemanticUnitBuilder::buildConvert(TypeId type,
                                                 ValueCategory category,
                                                 SourceOrigin origin,
                                                 SemanticNodeId value,
                                                 ConversionKind conversionKind,
                                                 ConvertOptions options) {
  ConvertNode node(type, category, origin, value, conversionKind);
  node.method = std::move(options.method);
  node.integerConversion = std::move(options.integerConversion);
  node.floatingConversion = std::move(options.floatingConversion);
  node.retainPointerLifetime = std::move(options.retainPointerLifetime);
  return add(node);
}

bool SemanticUnitBuilder::booleanSign(SemanticNodeId value) const {
  state(value);
  const auto selected = logicalSignedness_.find(value.index());
  return selected == logicalSignedness_.end() || selected->second;
}

SemanticNodeId SemanticUnitBuilder::convert(SemanticNodeId value, TypeId target,
                                            SourceOrigin source,
                                            bool signedReturn) {
  const auto from = this->getNode(value)->type;
  if (from == target) {
    return value;
  }
  if (auto found = enumRepresentations_.find(from.index());
      found != enumRepresentations_.end()) {
    const auto representation =
        add(ConvertNode(found->second, ValueCategory::Value, source, value,
                        ConversionKind::EnumToInteger));
    return convert(representation, target, source, signedReturn);
  }
  auto input = this->type(from);
  if (auto sign = logicalSignedness_.find(value.index());
      sign != logicalSignedness_.end()) {
    input.isSigned = sign->second;
  }
  const auto output = this->type(target);
  if (input.kind == TypeKind::Nominal && output.kind == TypeKind::Nominal) {
    auto ancestor = from;
    while (ancestor != target && !this->type(ancestor).interfaces.empty()) {
      ancestor = this->type(ancestor).interfaces.front();
    }
    if (ancestor == target) {
      return add(ConvertNode(target, ValueCategory::Value, source, value,
                             ConversionKind::UpcastInterface));
    }
  }

  if (input.kind == TypeKind::Lambda && output.kind == TypeKind::Lambda &&
      input.result == output.result && input.parameters == output.parameters &&
      input.canThrow == output.canThrow &&
      input.requiresUnsafe == output.requiresUnsafe &&
      (!input.hasRefEnvironment || output.hasRefEnvironment)) {
    return add(ConvertNode(target, ValueCategory::Value, source, value,
                           ConversionKind::PassValue));
  }
  if (output.kind == TypeKind::Pointer &&
      (input.kind == TypeKind::NullPointer ||
       (input.kind == TypeKind::StaticPointer &&
        input.element == output.element))) {
    return add(ConvertNode(target, ValueCategory::Value, source, value,
                           input.kind == TypeKind::NullPointer
                               ? ConversionKind::NullToPointer
                               : ConversionKind::StaticToRawPointer));
  }
  if (input.kind == TypeKind::Pointer && output.kind == TypeKind::Pointer) {
    return add(ConvertNode(target, ValueCategory::Value, source, value,
                           ConversionKind::Bitcast));
  }
  if (input.kind == TypeKind::Float || output.kind == TypeKind::Float) {
    ConvertNode converted(target, ValueCategory::Value, source, value,
                          ConversionKind::ExplicitCast);
    if (input.kind == TypeKind::Float && output.kind == TypeKind::Float) {
      converted.floatingConversion = input.bitWidth < output.bitWidth
                                         ? FloatingConversion::Extend
                                         : FloatingConversion::Truncate;
    } else if (input.kind == TypeKind::Float) {
      converted.floatingConversion = signedReturn || output.isSigned
                                         ? FloatingConversion::ToSigned
                                         : FloatingConversion::ToUnsigned;
    } else {
      converted.floatingConversion = signedReturn || input.isSigned
                                         ? FloatingConversion::FromSigned
                                         : FloatingConversion::FromUnsigned;
    }
    return add(converted);
  }
  if ((input.kind != TypeKind::Integer && input.kind != TypeKind::Bool &&
       input.kind != TypeKind::Char) ||
      (output.kind != TypeKind::Integer && output.kind != TypeKind::Bool &&
       output.kind != TypeKind::Char)) {
    support::logAndThrowError(
        "Scalar return or conversion requires an integer value");
  }

  ConvertNode converted(target, ValueCategory::Value, source, value,
                        ConversionKind::ExplicitCast);
  if (scalarWidth(from) == scalarWidth(target)) {
    converted.integerConversion = IntegerConversion::PreserveBits;
  } else if (scalarWidth(from) > scalarWidth(target)) {
    converted.integerConversion = IntegerConversion::Truncate;
  } else {
    converted.conversionKind =
        signedReturn
            ? (input.kind == TypeKind::Bool ? ConversionKind::SignExtendBoolean
                                            : ConversionKind::SignExtendInteger)
            : ConversionKind::WidenNumeric;
    converted.integerConversion = signedReturn || input.isSigned
                                      ? IntegerConversion::SignExtend
                                      : IntegerConversion::ZeroExtend;
  }
  return add(converted);
}

void SemanticUnitBuilder::setBooleanSign(SemanticNodeId id, bool isSigned) {
  state(id);
  logicalSignedness_.insert_or_assign(id.index(), isSigned);
}

}  // namespace sun::semantic_analysis::program
