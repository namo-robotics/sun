/** Describes enum variants, payloads, and representation metadata. */
#pragma once

#include <cassert>

#include "semantic_analysis/program/declarations/enum_declaration_record.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/visibility.h"
#include "types/nominal_type.h"
#include "types/primitive_type.h"
#include "types/type_utils.h"

/** Defines shared type descriptions used throughout the compiler. */
namespace sun::types {
// Forward declaration for EnumType
class EnumType;
/** Shared ownership of a semantic enum description. */
using EnumTypePtr = std::shared_ptr<EnumType>;

/**
 * Enum type for user-defined enums
 * Enums use an integer representation, with variants as named constants
 * Example: enum Color { Red, Green, Blue }
 */
class EnumType : public NominalType {
  friend class sun::semantic_analysis::TypeRegistry;

  /** Access the definition stored in the defining declaration record. */
  sun::semantic_analysis::EnumDeclarationData& getDeclarationData() const {
    return getDeclarationDefinition<
        sun::semantic_analysis::program::EnumDeclarationRecord>();
  }

 public:
  /** The original template name, independent of specialization and source
   * aliases. */
  const sun::semantic_analysis::QualifiedName& getGenericQualifiedName() const {
    return getDeclarationData().genericQualifiedName;
  }

  /** Record the template that produced this type. */
  void setGenericQualifiedName(
      sun::semantic_analysis::QualifiedName qualifiedName) {
    getDeclarationData().genericQualifiedName = std::move(qualifiedName);
  }

  /** Read the declaration's access level. */
  sun::semantic_analysis::Visibility getVisibility() const {
    return getDeclarationData().visibility;
  }

  /** Set the access level during declaration registration. */
  void setVisibility(sun::semantic_analysis::Visibility visibility) {
    getDeclarationData().visibility = visibility;
  }

  /**
   * Source spelling; declaration records carry module ownership.
   */
  const sun::semantic_analysis::QualifiedName& getQualifiedName() const {
    return getDeclarationData().qualifiedName;
  }

  /** Records the declaration name together with its enclosing scopes. */
  void setQualifiedName(sun::semantic_analysis::QualifiedName qn) {
    getDeclarationData().qualifiedName = std::move(qn);
  }

  /** Borrow the declaration that directly owns this enum definition.
   * @param declaration Registered enum declaration record.
   */
  explicit EnumType(
      const std::shared_ptr<
          sun::semantic_analysis::program::EnumDeclarationRecord>& declaration)
      : NominalType(declaration) {}

  /** Return the integer type used to store the enum tag. */
  const TypePtr& getUnderlyingType() const {
    return getDeclarationData().underlyingType;
  }

  /** Set the integer representation before generating enum storage. */
  void setUnderlyingType(TypePtr type) {
    assert(type && type->isIntegral());
    getDeclarationData().underlyingType = std::move(type);
  }

  // The kind every value of this class carries; TypeCheck<T> keys off it
  static constexpr Kind StaticKind = Kind::Enum;

  /** Returns the type category used for semantic checks and dispatch. */
  Kind getKind() const override { return StaticKind; }

  /** Returns the declared name used to identify this object. */
  const std::string& getName() const { return getDeclarationData().name; }

  /** Provides the alternatives declared by this enum. */
  const std::vector<EnumVariant>& getVariants() const {
    return getDeclarationData().variants;
  }

  /**
   * Base name accessor
   */
  const std::string& getBaseName() const {
    const auto& definition = getDeclarationData();
    return definition.baseName.empty() ? definition.name : definition.baseName;
  }

  /** Reports whether the unqualified declaration name is available. */
  bool hasBaseName() const { return !getDeclarationData().baseName.empty(); }

  /** Sets the unqualified declaration name without changing its enclosing
   * scopes. */
  void setBaseName(std::string baseName) {
    getDeclarationData().baseName = std::move(baseName);
  }

  /**
   * Generic specialization origin (e.g. Option_i32 records base "Option" and
   * args [i32]); empty for non-generic enums.
   */
  void setGenericOrigin(std::string base, std::vector<TypePtr> args) {
    auto& definition = getDeclarationData();
    definition.genericBase = std::move(base);
    definition.genericArguments = std::move(args);
  }

  /** Returns the original generic declaration. */
  const std::string& getGenericBase() const {
    return getDeclarationData().genericBase;
  }

  /** Returns the generic type arguments. */
  const std::vector<TypePtr>& getGenericArgs() const {
    return getDeclarationData().genericArguments;
  }

  /** Reports whether this type represents generic specialization values. */
  bool isGenericSpecialization() const {
    return !getDeclarationData().genericBase.empty();
  }

  /**
   * Get user-friendly display name for error messages
   */
  std::string getDisplayName() const {
    const auto& definition = getDeclarationData();
    if (!definition.genericBase.empty()) {
      std::string result = definition.genericBase + "<";
      for (size_t i = 0; i < definition.genericArguments.size(); ++i) {
        if (i > 0) {
          result += ", ";
        }
        result += definition.genericArguments[i]->toDisplayString();
      }
      return result + ">";
    }
    if (!definition.baseName.empty()) {
      return definition.baseName;
    }
    if (!definition.qualifiedName.empty()) {
      return definition.qualifiedName.display();
    }
    return definition.name;
  }

  /** Returns a source-facing type name without internal compiler prefixes. */
  std::string toDisplayString() const override { return getDisplayName(); }

  /** Register a variant once, retaining its declaration identity. */
  void addVariant(const std::string& variantName, int64_t value,
                  DeclarationId declarationId = {}) {
    auto& variants = getDeclarationData().variants;
    for (const auto& v : variants) {
      if (v.name == variantName) {
        return;
      }
    }
    variants.push_back({variantName, value, {}, declarationId});
  }

  /**
   * Attach resolved payload types to a variant (full-analysis phase; payload
   * annotations may reference classes not yet registered during declaration
   * collection).
   */
  void setVariantPayloadTypes(const std::string& variantName,
                              std::vector<TypePtr> payloadTypes) {
    for (auto& v : getDeclarationData().variants) {
      if (v.name == variantName) {
        v.payloadTypes = std::move(payloadTypes);
        return;
      }
    }
    assert(false && "setVariantPayloadTypes: unknown variant");
  }

  /**
   * True if any variant carries a payload (tagged-union representation)
   */
  bool hasPayload() const {
    for (const auto& v : getDeclarationData().variants) {
      if (v.hasPayload()) {
        return true;
      }
    }
    return false;
  }

  /** Returns the variant stored by this object. */
  const EnumVariant* getVariant(const std::string& variantName) const {
    for (const auto& variant : getDeclarationData().variants) {
      if (variant.name == variantName) {
        return &variant;
      }
    }
    return nullptr;
  }

  /**
   * Check if a variant exists by name
   */
  bool hasVariant(const std::string& variantName) const {
    return getVariant(variantName) != nullptr;
  }

  /**
   * Get the number of variants
   */
  size_t getNumVariants() const { return getDeclarationData().variants.size(); }

  /** Returns a readable representation for diagnostics and debugging. */
  std::string toString() const override { return getDeclarationData().name; }

  /** Reports whether the other type has the same semantic identity. */
  bool equals(const Type& other) const override {
    if (auto* e = dynamic_cast<const EnumType*>(&other)) {
      return sameDeclaration(*e);
    }
    return false;
  }
};

}  // namespace sun::types
