/** @file Mutable interface definition stored in its declaration record. */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/visibility.h"
#include "types/type.h"

/** Member descriptions used while resolving interface declarations. */
namespace sun::types {
using sun::semantic_analysis::DeclarationId;
/** A non-owning type view of an interface declaration. */
class InterfaceType;

/**
 * Interface field information
 */
struct InterfaceField {
  std::string name;
  TypePtr type;
  sun::semantic_analysis::Visibility visibility =
      sun::semantic_analysis::Visibility::Private;
  DeclarationId declarationId;
};

/**
 * Interface method information
 */
struct InterfaceMethod {
  std::string name;
  std::vector<std::string> typeParameters;  // Generic type params: <T, U>
  TypePtr returnType;
  std::vector<TypePtr> paramTypes;  // Excludes implicit 'this' parameter
  bool hasDefaultImpl;    // true if this method has a default implementation
  bool canThrow = false;  // Calls may unwind and require error handling.
  bool isUnsafe = false;  // Calls require an unsafe block.
  bool isConst = false;   // `const function`: does not change `this`
  sun::semantic_analysis::Visibility visibility =
      sun::semantic_analysis::Visibility::Private;

  DeclarationId declarationId;
  std::vector<DeclarationId> inheritedDeclarations;
  std::vector<TypePtr> genericArguments;
  std::vector<TypePtr> genericConstraints;

  /** Reports whether this declaration still has unbound type parameters. */
  bool isGeneric() const { return !typeParameters.empty(); }
};

}  // namespace sun::types

/** Declaration-owned definitions used during frontend analysis. */
namespace sun::semantic_analysis {

/** Mutable interface definition stored inline in its declaration record.
 * For example, InterfaceType queries these members through the defining record.
 * Publication drops this frontend definition after constructing ID-based data.
 */
struct InterfaceDeclarationData {
  std::string name;
  std::string baseName;
  QualifiedName qualifiedName;
  QualifiedName genericQualifiedName;
  Visibility visibility = Visibility::Private;
  std::vector<std::string> typeParameters;
  std::vector<sun::types::TypePtr> typeArguments;
  std::string baseGenericName;
  std::vector<sun::types::InterfaceField> fields;
  std::vector<sun::types::InterfaceMethod> methods;
  std::shared_ptr<sun::types::InterfaceType> parent;
  std::vector<std::string> lifetimeParameters;
};

}  // namespace sun::semantic_analysis
