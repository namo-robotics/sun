/** @file Mutable class definition owned by its declaration during resolution.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/visibility.h"
#include "types/type.h"

/** Field and method descriptions used while resolving class declarations. */
namespace sun::types {
using sun::semantic_analysis::DeclarationId;
/** A non-owning type view of a class declaration. */
class ClassType;

/**
 * Class field information
 */
struct ClassField {
  std::string name;
  TypePtr type;
  size_t index;  // Index in the struct
  sun::semantic_analysis::Visibility visibility =
      sun::semantic_analysis::Visibility::Private;
  DeclarationId declarationId;
};

/**
 * Class method information
 */
struct ClassMethod {
  std::string name;
  std::vector<std::string> typeParameters;  // Generic type params: <T, U>
  TypePtr returnType;
  std::vector<TypePtr> paramTypes;  // Excludes implicit 'this' parameter
  bool isConstructor;               // true if this is the 'init' method
  bool canThrow = false;            // declared with 'throws' — may unwind
  bool isUnsafe = false;            // Calls require an unsafe block.
  bool isConst = false;             // `const function`: does not change `this`
  sun::semantic_analysis::Visibility visibility =
      sun::semantic_analysis::Visibility::Private;
  bool isSynthesizedConstructor = false;
  DeclarationId declarationId;
  DeclarationId defaultImplementation;

  /** Reports whether this declaration still has unbound type parameters. */
  bool isGeneric() const { return !typeParameters.empty(); }
};

}  // namespace sun::types

/** Declaration-owned inputs and results used during frontend analysis. */
namespace sun::semantic_analysis {

/** Mutable definition of a class while its semantic records are constructed.
 * For example, adding a field through ClassType updates this declaration-owned
 * definition. Published records retain ID-based metadata instead of these
 * frontend type references.
 */
struct ClassDeclarationData {
  std::string name;
  std::string baseName;
  QualifiedName qualifiedName;
  std::vector<sun::types::TypePtr> typeArguments;
  std::string baseGenericName;
  QualifiedName genericQualifiedName;
  std::vector<sun::types::ClassField> fields;
  std::vector<sun::types::ClassMethod> methods;
  std::unordered_map<DeclarationId, DeclarationId> interfaceImplementations;
  std::vector<DeclarationId> implementedInterfaces;
  /** Implemented interfaces whose ABI does not support dynamic dispatch. */
  std::vector<DeclarationId> staticOnlyInterfaces;
  uint64_t alignment = 0;
  bool isException = false;
  std::shared_ptr<sun::types::ClassType> exceptionParent;
  bool isPacked = false;
  std::vector<std::string> lifetimeParameters;
  Visibility visibility = Visibility::Private;
  DeclarationId deinitializer;
};

}  // namespace sun::semantic_analysis
