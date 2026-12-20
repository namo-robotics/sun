/** Provides a type view of a declaration-owned class definition. */
#pragma once

#include <algorithm>
#include <unordered_map>

#include "semantic_analysis/program/declarations/class_declaration_record.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/visibility.h"
#include "types/array_type.h"
#include "types/lambda_type.h"
#include "types/nominal_type.h"
#include "types/pointer_types.h"
#include "types/type_utils.h"

/** Defines shared type descriptions used throughout the compiler. */
namespace sun::types {

/** Describes an interface that a class may implement. */
class InterfaceType;

/**
 * Non-owning type view of a user-defined class declaration.
 * Represents concrete classes, including generic specializations such as
 * List<i32>. Unspecialized class templates remain declaration registrations.
 */
class ClassType : public NominalType {
  friend class sun::semantic_analysis::TypeRegistry;

  /** Access the owning declaration's mutable definition, rejecting stale views.
   * For example, a type retained after its analysis session cannot read fields.
   * @return Definition owned by this type's class declaration record.
   */
  sun::semantic_analysis::ClassDeclarationData& getDeclarationData() const {
    return getDeclarationDefinition<
        sun::semantic_analysis::program::ClassDeclarationRecord>();
  }

 public:
  /** Marks a nominal type as eligible for bounded exception transport. */
  void setException(bool value) { getDeclarationData().isException = value; }

  /** Reports whether this is a declared exception type. */
  bool isException() const { return getDeclarationData().isException; }

  /** Records the parent used for family matching. */
  void setExceptionParent(std::shared_ptr<ClassType> parent) {
    getDeclarationData().exceptionParent = std::move(parent);
  }

  /** Returns the parent used for family matching. */
  const std::shared_ptr<ClassType>& getExceptionParent() const {
    return getDeclarationData().exceptionParent;
  }

  /** Read the access level of the defining class declaration. */
  sun::semantic_analysis::Visibility getVisibility() const {
    return getDeclarationData().visibility;
  }

  /** Set the access level while registering the class declaration. */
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

  /** Create a non-owning type view of a registered class declaration.
   * @param declaration Record that directly owns this class definition.
   */
  explicit ClassType(
      const std::shared_ptr<
          sun::semantic_analysis::program::ClassDeclarationRecord>& declaration)
      : NominalType(declaration) {}

  // The kind every value of this class carries; TypeCheck<T> keys off it
  static constexpr Kind StaticKind = Kind::Class;

  /** Returns the type category used for semantic checks and dispatch. */
  Kind getKind() const override { return StaticKind; }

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

  /**
   * Qualified name accessors
   */
  const sun::semantic_analysis::QualifiedName& getQualifiedName() const {
    return getDeclarationData().qualifiedName;
  }

  /** Records the declaration name together with its enclosing scopes. */
  void setQualifiedName(sun::semantic_analysis::QualifiedName qn) {
    getDeclarationData().qualifiedName = std::move(qn);
  }

  /** Reports whether a name including the enclosing scopes has been assigned.
   */
  bool hasQualifiedName() const {
    return !getDeclarationData().qualifiedName.baseName.empty();
  }

  /**
   * Get user-friendly display name for error messages
   * For specialized classes: "Vec<i32>" or "std.Vec<i32>"
   * For non-specialized classes, preserve the source spelling.
   */
  std::string getDisplayName() const {
    const auto& definition = getDeclarationData();
    // Prefer the structured name: QualifiedName::display() spells the scope
    // path with dots and drops bundle hash segments. A specialization shows
    // the generic it came from, with its arguments spelled out.
    std::string base;
    if (!definition.baseName.empty()) {
      base = definition.baseName;
    } else if (!definition.genericQualifiedName.empty()) {
      base = definition.genericQualifiedName.display();
    } else if (!definition.qualifiedName.baseName.empty()) {
      base = definition.qualifiedName.display();
    } else {
      base = definition.name;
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

  /** Provides the concrete types supplied for generic specialization. */
  const std::vector<TypePtr>& getTypeArguments() const {
    return getDeclarationData().typeArguments;
  }

  /** Returns the original generic name used to identify this specialization. */
  const std::string& getBaseGenericName() const {
    return getDeclarationData().baseGenericName;
  }

  /**
   * Qualified name of the generic this specialization was instantiated from
   * (scope path + plain base name), for scope-tree lookups
   */
  const sun::semantic_analysis::QualifiedName& getGenericQualifiedName() const {
    return getDeclarationData().genericQualifiedName;
  }

  /** Updates the generic qualified name stored by this object. */
  void setGenericQualifiedName(sun::semantic_analysis::QualifiedName qn) {
    getDeclarationData().genericQualifiedName = std::move(qn);
  }

  /** Reports whether this type was instantiated with concrete type arguments.
   */
  bool isSpecialized() const {
    return !getDeclarationData().typeArguments.empty();
  }

  /** Provides the field declarations belonging to this type. */
  const std::vector<ClassField>& getFields() const {
    return getDeclarationData().fields;
  }

  /** The selected cleanup method, if this class defines one. */
  DeclarationId getDeinitializer() const {
    return getDeclarationData().deinitializer;
  }

  /** Select the cleanup method on the defining class declaration. */
  void setDeinitializer(DeclarationId declaration) {
    getDeclarationData().deinitializer = declaration;
  }

  /** Provides the method declarations belonging to this type. */
  const std::vector<ClassMethod>& getMethods() const {
    return getDeclarationData().methods;
  }

  /** Record the concrete method selected for an interface declaration. */
  void bindInterfaceMethod(DeclarationId requirement,
                           DeclarationId implementation) {
    getDeclarationData().interfaceImplementations[requirement] = implementation;
  }

  /** Retrieve the concrete method selected during conformance checking. */
  DeclarationId getInterfaceMethod(DeclarationId requirement) const {
    const auto& implementations = getDeclarationData().interfaceImplementations;
    auto found = implementations.find(requirement);
    if (found == implementations.end()) {
      logAndThrowError("Interface method implementation has not been resolved");
    }
    return found->second;
  }

  /** Provides the interfaces implemented by this class. */
  const std::vector<DeclarationId>& getImplementedInterfaces() const {
    return getDeclarationData().implementedInterfaces;
  }

  /** Reports whether this object has field. */
  bool hasField(const std::string& fieldName) const {
    return getField(fieldName) != nullptr;
  }

  /**
   * Returns the new record so callers can set its access info.
   */
  ClassField& addField(const std::string& fieldName, TypePtr fieldType,
                       DeclarationId id = {}) {
    // Caller should check hasField() first and report error with position
    auto& fields = getDeclarationData().fields;
    fields.push_back({fieldName, std::move(fieldType), fields.size(),
                      sun::semantic_analysis::Visibility::Private, id});
    return fields.back();
  }

  /** Registers a method signature on this type for lookup and dispatch. */
  ClassMethod& addMethod(const std::string& methodName, TypePtr returnType,
                         std::vector<TypePtr> paramTypes,
                         bool isConstructor = false,
                         std::vector<std::string> typeParams = {},
                         bool canThrow = false) {
    auto& methods = getDeclarationData().methods;
    methods.push_back({methodName, std::move(typeParams), std::move(returnType),
                       std::move(paramTypes), isConstructor, canThrow});
    return methods.back();
  }

  /** Record a resolved interface implemented by this class. */
  void addImplementedInterface(const InterfaceType& interface);

  /** Check conformance using the interface's session and declaration ID. */
  bool implementsInterface(const InterfaceType& interface) const;

  /** Mark an implementation whose return ABI prevents dynamic dispatch. */
  void markStaticOnlyInterface(const InterfaceType& interface);

  /** Report whether a resolved interface can be used as a fat pointer. */
  bool convertibleToInterface(const InterfaceType& interface) const;

  /** Retrieve a selected field independently of its spelling and layout. */
  const ClassField* getField(DeclarationId id) const {
    if (!id) {
      return nullptr;
    }
    for (const auto& field : getDeclarationData().fields) {
      if (field.declarationId == id) {
        return &field;
      }
    }
    return nullptr;
  }

  /** Returns the field stored by this object. */
  const ClassField* getField(const std::string& fieldName) const {
    for (const auto& field : getDeclarationData().fields) {
      if (field.name == fieldName) {
        return &field;
      }
    }
    return nullptr;
  }

  /** Retrieve a selected method without repeating overload resolution. */
  const ClassMethod* getMethod(DeclarationId declaration) const {
    if (!declaration) {
      return nullptr;
    }
    for (const auto& method : getDeclarationData().methods) {
      if (method.declarationId == declaration) {
        return &method;
      }
    }
    logAndThrowError("Selected method does not belong to this class");
  }

  /** Returns the method stored by this object. */
  const ClassMethod* getMethod(const std::string& methodName) const {
    for (const auto& method : getDeclarationData().methods) {
      if (method.name == methodName) {
        return &method;
      }
    }
    return nullptr;
  }

  /**
   * Returns true if an array argument of type `from` is compatible with an
   * array parameter of type `to` (same element type, with an unsized parameter
   * accepting any sized array). Mirrors the array coercion allowed elsewhere so
   * that e.g. array<i32, 3, 2> can be passed where array<i32> is expected.
   */
  static bool isArrayCompatible(const TypePtr& from, const TypePtr& to) {
    if (!from || !to || !from->isArray() || !to->isArray()) {
      return false;
    }
    auto* toArr = static_cast<const ArrayType*>(to.get());
    auto* fromArr = static_cast<const ArrayType*>(from.get());
    return toArr->isCompatibleWith(*fromArr);
  }

  /**
   * True if an argument of type `from` reaches an interface-typed parameter
   * `to` by conversion to a borrowed fat pointer.
   * Mirrors the interface rules of isAssignableTo
   * (type_analysis/type_checking.cpp) so that overload selection accepts what a
   * single known signature accepts. Implemented with complete interface and
   * lifetime information.
   */
  static bool isInterfaceConvertible(const TypePtr& from, const TypePtr& to);

  /**
   * The method named `methodName` whose parameters accept `argTypes`, under
   * the same rules a call site applies (types/argument_compatibility.h). An
   * overload matching every argument exactly is preferred over one that
   * needs conversions; among the latter the first declared wins. Null when
   * no overload accepts the arguments.
   */
  const ClassMethod* getMethodForArgs(
      const std::string& methodName,
      const std::vector<TypePtr>& argTypes) const;

  /**
   * Get the constructor method (named "init")
   */
  const ClassMethod* getConstructor() const {
    for (const auto& method : getDeclarationData().methods) {
      if (method.isConstructor) {
        return &method;
      }
    }
    return nullptr;
  }

  /** Returns a readable representation for diagnostics and debugging. */
  std::string toString() const override {
    const auto& definition = getDeclarationData();
    if (!definition.typeArguments.empty() &&
        !definition.baseGenericName.empty()) {
      // Show specialized type like "List<i32>"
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
    return definition.name;
  }

  /** Returns a source-facing type name without internal compiler prefixes. */
  std::string toDisplayString() const override { return getDisplayName(); }

  /** Reports whether the other type has the same semantic identity. */
  bool equals(const Type& other) const override {
    if (auto* c = dynamic_cast<const ClassType*>(&other)) {
      return sameDeclaration(*c);
    }
    return false;
  }

  /** Returns the explicit minimum byte alignment, or zero for natural layout.
   */
  uint64_t getAlignment() const { return getDeclarationData().alignment; }

  /** Sets the minimum alignment before the class layout is materialized. */
  void setAlignment(uint64_t alignment) {
    auto& definition = getDeclarationData();
    if (alignment && (definition.isPacked || (alignment & (alignment - 1)) ||
                      alignment > 65536)) {
      logAndThrowError(
          "Invalid explicit class alignment in declaration metadata");
    }
    definition.alignment = alignment;
  }

  /** Returns whether the class has no inter-field padding and alignment 1. */
  bool isPacked() const { return getDeclarationData().isPacked; }

  /** Sets packing before the class layout is materialized. */
  void setPacked(bool v) { getDeclarationData().isPacked = v; }
};

}  // namespace sun::types
