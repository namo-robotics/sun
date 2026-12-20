/** Describes interface requirements, generic arguments, and vtable layout. */
#pragma once

#include "semantic_analysis/program/declarations/interface_declaration_record.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/visibility.h"
#include "types/nominal_type.h"
#include "types/type_utils.h"

/** Defines shared type descriptions used throughout the compiler. */
namespace sun::types {

// Forward declaration for InterfaceType
class InterfaceType;
/** Shared ownership of a semantic interface description. */
using InterfaceTypePtr = std::shared_ptr<InterfaceType>;

/**
 * Interface type for user-defined interfaces
 * Interfaces define a contract that classes must implement
 */
class InterfaceType : public NominalType {
  friend class sun::semantic_analysis::TypeRegistry;

  /** Access the definition stored in the defining declaration record. */
  sun::semantic_analysis::InterfaceDeclarationData& getDeclarationData() const {
    return getDeclarationDefinition<
        sun::semantic_analysis::program::InterfaceDeclarationRecord>();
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

  /** Provides the lifetime parameters associated with this declaration. */
  const std::vector<std::string>& getLifetimeParams() const {
    return getDeclarationData().lifetimeParameters;
  }

  /** Stores the lifetime parameters associated with this declaration. */
  void setLifetimeParams(std::vector<std::string> names) {
    getDeclarationData().lifetimeParameters = std::move(names);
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

  /** Borrow the declaration that directly owns this interface definition.
   * @param declaration Registered interface declaration record.
   */
  explicit InterfaceType(
      const std::shared_ptr<
          sun::semantic_analysis::program::InterfaceDeclarationRecord>&
          declaration)
      : NominalType(declaration) {}

  // The kind every value of this class carries; TypeCheck<T> keys off it
  static constexpr Kind StaticKind = Kind::Interface;

  /** Returns the type category used for semantic checks and dispatch. */
  Kind getKind() const override { return StaticKind; }

  /** Returns the declared name used to identify this object. */
  const std::string& getName() const { return getDeclarationData().name; }

  /**
   * Base name accessors (user-written name for error messages)
   */
  const std::string& getBaseName() const {
    const auto& definition = getDeclarationData();
    return definition.baseName.empty() ? definition.name : definition.baseName;
  }

  /** Sets the unqualified declaration name without changing its enclosing
   * scopes. */
  void setBaseName(std::string bn) {
    getDeclarationData().baseName = std::move(bn);
  }

  /** Reports whether the unqualified declaration name is available. */
  bool hasBaseName() const { return !getDeclarationData().baseName.empty(); }

  /** Provides the generic parameters declared by this type or function. */
  const std::vector<std::string>& getTypeParameters() const {
    return getDeclarationData().typeParameters;
  }

  /** Provides the concrete types supplied for generic specialization. */
  const std::vector<TypePtr>& getTypeArguments() const {
    return getDeclarationData().typeArguments;
  }

  /** Returns the original generic name used to identify this specialization. */
  const std::string& getBaseGenericName() const {
    return getDeclarationData().baseGenericName;
  }

  /** Reports whether this is a generic declaration rather than a concrete
   * instance. */
  bool isGenericDefinition() const {
    return !getDeclarationData().typeParameters.empty();
  }

  /** Reports whether this type was instantiated with concrete type arguments.
   */
  bool isSpecialized() const {
    return !getDeclarationData().typeArguments.empty();
  }

  /** Provides the field declarations belonging to this type. */
  const std::vector<InterfaceField>& getFields() const {
    return getDeclarationData().fields;
  }

  /** Provides the method declarations belonging to this type. */
  const std::vector<InterfaceMethod>& getMethods() const {
    return getDeclarationData().methods;
  }

  /** Returns the resolved direct parent, or null for a root interface. */
  const InterfaceTypePtr& getParent() const {
    return getDeclarationData().parent;
  }

  /** Records the resolved parent and its effective members. */
  void setInheritedShape(InterfaceTypePtr parent,
                         std::vector<InterfaceField> effectiveFields,
                         std::vector<InterfaceMethod> effectiveMethods) {
    auto& definition = getDeclarationData();
    definition.parent = std::move(parent);
    definition.fields = std::move(effectiveFields);
    definition.methods = std::move(effectiveMethods);
  }

  /** Reports nominal conformance to this interface or one of its ancestors. */
  bool extendsInterface(const InterfaceType& target) const {
    if (equals(target)) {
      return true;
    }
    const auto& parent = getDeclarationData().parent;
    return parent && parent->extendsInterface(target);
  }

  /**
   * Returns the (possibly pre-existing) record so callers can set access.
   */
  InterfaceField& addField(const std::string& fieldName, TypePtr fieldType,
                           DeclarationId id = {}) {
    auto& fields = getDeclarationData().fields;
    for (auto& existingField : fields) {
      if (existingField.name == fieldName) {
        return existingField;
      }
    }
    fields.push_back({fieldName, std::move(fieldType),
                      sun::semantic_analysis::Visibility::Private, id});
    return fields.back();
  }

  /** Registers a method signature on this type for lookup and dispatch. */
  InterfaceMethod& addMethod(const std::string& methodName, TypePtr returnType,
                             std::vector<TypePtr> paramTypes,
                             bool hasDefaultImpl = false,
                             std::vector<std::string> typeParams = {}) {
    auto& methods = getDeclarationData().methods;
    methods.push_back({methodName, std::move(typeParams), std::move(returnType),
                       std::move(paramTypes), hasDefaultImpl});
    return methods.back();
  }

  /** Returns the field stored by this object. */
  const InterfaceField* getField(const std::string& fieldName) const {
    for (const auto& field : getDeclarationData().fields) {
      if (field.name == fieldName) {
        return &field;
      }
    }
    return nullptr;
  }

  /** Returns the method stored by this object. */
  const InterfaceMethod* getMethod(const std::string& methodName) const {
    for (const auto& method : getDeclarationData().methods) {
      if (method.name == methodName) {
        return &method;
      }
    }
    return nullptr;
  }

  /**
   * Get methods that don't have default implementations (must be implemented by
   * class)
   */
  std::vector<const InterfaceMethod*> getRequiredMethods() const {
    std::vector<const InterfaceMethod*> required;
    for (const auto& method : getDeclarationData().methods) {
      if (!method.hasDefaultImpl) {
        required.push_back(&method);
      }
    }
    return required;
  }

  /** Returns a readable representation for diagnostics and debugging. */
  std::string toString() const override {
    const auto& definition = getDeclarationData();
    if (!definition.typeArguments.empty()) {
      // Show as BaseInterface<Arg1, Arg2>
      std::string result = definition.baseGenericName + "<";
      for (size_t i = 0; i < definition.typeArguments.size(); ++i) {
        if (i > 0) {
          result += ", ";
        }
        result += definition.typeArguments[i]->toString();
      }
      result += ">";
      return result;
    }
    if (!definition.typeParameters.empty()) {
      // Show as Interface<T, U>
      std::string result = definition.name + "<";
      for (size_t i = 0; i < definition.typeParameters.size(); ++i) {
        if (i > 0) {
          result += ", ";
        }
        result += definition.typeParameters[i];
      }
      result += ">";
      return result;
    }
    return definition.name;
  }

  /** Returns a source-facing type name without internal compiler prefixes. */
  std::string toDisplayString() const override {
    const auto& definition = getDeclarationData();
    std::string base;
    if (!definition.baseName.empty()) {
      base = definition.baseName;
    } else if (!definition.baseGenericName.empty()) {
      base = definition.baseGenericName;
      for (size_t i = 0; i < base.size(); ++i) {
        if (base[i] == '_') {
          base[i] = '.';
        }
      }
    } else {
      base = definition.name;
      for (size_t i = 0; i < base.size(); ++i) {
        if (base[i] == '_') {
          base[i] = '.';
        }
      }
    }
    if (!definition.typeArguments.empty()) {
      std::string result = base + "<";
      for (size_t i = 0; i < definition.typeArguments.size(); ++i) {
        if (i > 0) {
          result += ", ";
        }
        result += definition.typeArguments[i]->toDisplayString();
      }
      result += ">";
      return result;
    }
    return base;
  }

  /** Reports whether the other type has the same semantic identity. */
  bool equals(const Type& other) const override {
    if (auto* i = dynamic_cast<const InterfaceType*>(&other)) {
      return sameDeclaration(*i);
    }
    return false;
  }
};

}  // namespace sun::types
