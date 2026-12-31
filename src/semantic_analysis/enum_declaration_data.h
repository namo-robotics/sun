/** @file Mutable enum definition stored in its declaration record. */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/visibility.h"
#include "types/primitive_type.h"
#include "types/type.h"

/** Member descriptions used while resolving enum declarations. */
namespace sun::types {
using sun::semantic_analysis::DeclarationId;
/** A non-owning type view of an enum declaration. */
class EnumType;

/**
 * Enum variant information
 */
struct EnumVariant {
  std::string name;
  int64_t value;  // Tag bits; the enum representation determines signedness
  std::vector<TypePtr> payloadTypes;  // empty = unit variant
  DeclarationId declarationId;

  /** Reports whether this object has payload. */
  bool hasPayload() const { return !payloadTypes.empty(); }
};

}  // namespace sun::types

/** Declaration-owned definitions used during frontend analysis. */
namespace sun::semantic_analysis {

/** Mutable enum definition stored inline in its declaration record.
 * For example, EnumType queries these members through the defining record.
 * Publication drops this frontend definition after constructing ID-based data.
 */
struct EnumDeclarationData {
  std::string name;
  std::string baseName;
  QualifiedName qualifiedName;
  QualifiedName genericQualifiedName;
  Visibility visibility = Visibility::Private;
  std::vector<sun::types::EnumVariant> variants;
  sun::types::TypePtr underlyingType =
      std::make_shared<sun::types::PrimitiveType>(
          sun::types::Type::Kind::Int32);
  std::string genericBase;
  std::vector<sun::types::TypePtr> genericArguments;
};

}  // namespace sun::semantic_analysis
