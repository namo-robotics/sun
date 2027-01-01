// constant_value.cpp — Helpers for compile-time values (see constant_value.h)

#include "semantic_analysis/constants/constant_value.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "support/error.h"
#include "types/array_type.h"
#include "types/enum_type.h"
#include "types/type.h"
#include "types/type_factory.h"

using SunType = sun::types::Type;

/** Evaluates constant expressions while a program is being analyzed. */
namespace sun::semantic_analysis::constants {

program::ConstantEvalResult retainConstantResult(
    const ConstantValue& value,
    const std::function<program::TypeId(const sun::types::TypePtr&)>&
        resolveType) {
  using program::ConstantEvalResultKind;
  program::ConstantEvalResult result;
  result.type = resolveType(value.type);
  if (value.isArray()) {
    result.kind = ConstantEvalResultKind::Array;
    for (const auto& element : value.getElements()) {
      result.elements.push_back(retainConstantResult(element, resolveType));
    }
  } else if (value.isString()) {
    result.kind = ConstantEvalResultKind::String;
    result.text = value.getString();
  } else if (value.isFloat()) {
    result.kind = ConstantEvalResultKind::Float;
    result.bits = value.getFloat().bitcastToAPInt().getZExtValue();
  } else if (value.isInteger()) {
    result.kind = ConstantEvalResultKind::Integer;
    result.bits = value.getInteger().getZExtValue();
  } else {
    support::logAndThrowError("Unsupported semantic image constant");
  }
  return result;
}

std::optional<unsigned> getIntegerBitWidth(const SunType& type) {
  switch (type.getKind()) {
    case SunType::Kind::Bool:
      return 1;
    case SunType::Kind::Int8:
    case SunType::Kind::UInt8:
      return 8;
    case SunType::Kind::Int16:
    case SunType::Kind::UInt16:
      return 16;
    case SunType::Kind::Int32:
    case SunType::Kind::UInt32:
    case SunType::Kind::Char:
      return 32;
    case SunType::Kind::Int64:
    case SunType::Kind::UInt64:
      return 64;
    case SunType::Kind::Enum: {
      // A payload-free enum is stored as its underlying integer.
      const auto& enumType = static_cast<const sun::types::EnumType&>(type);
      if (enumType.hasPayload() || !enumType.getUnderlyingType()) {
        return std::nullopt;
      }
      return getIntegerBitWidth(*enumType.getUnderlyingType());
    }
    default:
      return std::nullopt;
  }
}

std::string ConstantValue::toDisplayString() const {
  if (isInteger()) {
    if (type && type->isBool()) {
      return getInteger().isZero() ? "false" : "true";
    }
    llvm::SmallString<32> text;
    getInteger().toString(text, /*Radix=*/10, /*Signed=*/!isUnsigned());
    return std::string(text);
  }
  if (isFloat()) {
    llvm::SmallVector<char, 32> text;
    getFloat().toString(text);
    return std::string(text.begin(), text.end());
  }
  if (isString()) {
    return "\"" + getString() + "\"";
  }
  std::string text = "[";
  for (const auto& element : getElements()) {
    if (text.size() > 1) {
      text += ", ";
    }
    text += element.toDisplayString();
  }
  return text + "]";
}

std::optional<ConstantValue> adoptType(ConstantValue value,
                                       const sun::types::TypePtr& type) {
  if (!type) {
    return std::nullopt;
  }
  value.type = type;

  if (value.isInteger()) {
    auto width = getIntegerBitWidth(*type);
    if (!width || *width != value.getInteger().getBitWidth()) {
      return std::nullopt;
    }
    return value;
  }
  if (value.isFloat()) {
    const bool single =
        &value.getFloat().getSemantics() == &llvm::APFloat::IEEEsingle();
    if (!type->isFloatingPoint() || type->isFloat32() != single) {
      return std::nullopt;
    }
    return value;
  }
  if (value.isString()) {
    return value;
  }

  if (!type->isArray()) {
    return std::nullopt;
  }
  const auto& arrayType = static_cast<const sun::types::ArrayType&>(*type);
  const auto& dimensions = arrayType.getDimensions();
  auto& elements = std::get<ConstantValue::Elements>(value.data);
  if (dimensions.empty() || dimensions[0] != elements.size()) {
    return std::nullopt;
  }
  // An element of a multi-dimensional array is itself an array
  sun::types::TypePtr elementType =
      dimensions.size() == 1
          ? arrayType.getElementType()
          : sun::types::Types::Array(
                arrayType.getElementType(),
                std::vector<size_t>(dimensions.begin() + 1, dimensions.end()));
  for (auto& element : elements) {
    auto typed = adoptType(std::move(element), elementType);
    if (!typed) {
      return std::nullopt;
    }
    element = std::move(*typed);
  }
  return value;
}

}  // namespace sun::semantic_analysis::constants
