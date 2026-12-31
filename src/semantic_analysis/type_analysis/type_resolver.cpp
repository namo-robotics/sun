/**
 * Resolves written annotations, scoped substitutions, and const views.
 * This contextual part of type analysis may use semantic state and request
 * nominal specializations. Pure inference and checking must not call it.
 */

#include "semantic_analysis/type_analysis/type_resolver.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ast/type_annotation.h"
#include "ast/type_constraint.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/globals.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/type_analysis/type_inferer.h"
#include "semantic_analysis/type_analysis/type_traits.h"
#include "support/error.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/function_type.h"
#include "types/interface_type.h"
#include "types/lambda_type.h"
#include "types/pointer_types.h"
#include "types/reference_type.h"
#include "types/type.h"
#include "types/type_cast.h"
#include "types/type_factory.h"
#include "types/type_parameter_type.h"

using sun::types::InterfaceType;
using sun::types::LambdaType;
using sun::types::ReferenceType;
using sun::types::TypePtr;
using sun::types::Types;

using sun::support::logAndThrowError;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis::type_analysis {
using sun::types::Type;

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/** Uses enclosing source context when a synthesized annotation has no span. */
std::optional<sun::support::SourceLocation> annotationLocation(
    const sun::support::SourceLocation& span,
    const std::optional<sun::support::SourceLocation>& enclosing) {
  if (span.hasSourceLocation()) {
    return span;
  }
  if (enclosing && enclosing->hasSourceLocation()) {
    return enclosing;
  }
  return std::nullopt;
}

/**
 * What `_return_type_of<F>` stands for once F is known. A lambda or function
 * answers with what it returns; a parameter that is still standing for itself
 * keeps the question open, carried as the parameter plus the projection.
 */
TypePtr returnTypeOf(const TypePtr& target,
                     std::optional<sun::support::SourceLocation> at) {
  if (!target) {
    return nullptr;
  }
  if (auto* lambda = sun::types::tryGetType<LambdaType>(target)) {
    return lambda->getReturnType();
  }
  if (auto* func = sun::types::tryGetType<sun::types::FunctionType>(target)) {
    return func->getReturnType();
  }
  if (auto* param =
          sun::types::tryGetType<sun::types::TypeParameterType>(target)) {
    return param->project(sun::types::TypeProjection::ReturnType);
  }
  logAndThrowError("_return_type_of<" + target->toDisplayString() +
                       "> requires a lambda or function type",
                   at);
  return nullptr;
}

}  // namespace

std::shared_ptr<InterfaceType> TypeResolver::resolveConstraintInterface(
    const sun::ast::TypeConstraint& constraint) {
  auto type = typeAnnotationToType(constraint.toAnnotation());
  if (!type || !type->isInterface()) {
    logAndThrowError(
        "constraint '" + constraint.toString() + "' must name an interface",
        constraint.span);
  }
  return std::static_pointer_cast<InterfaceType>(type);
}

TypePtr TypeResolver::substituteTypeParameters(TypePtr type) {
  if (!type) {
    return nullptr;
  }

  // If it's a type parameter, look up binding in scope stack. A projected one
  // asks after its base and then applies the projection to whatever that
  // turned out to be.
  if (type->isTypeParameter()) {
    auto* tp = dynamic_cast<sun::types::TypeParameterType*>(type.get());
    auto bound = ctx_.findTypeParameter(tp->getProjectionBase());
    if (!bound) {
      return type;
    }
    return tp->getProjection() == sun::types::TypeProjection::ReturnType
               ? returnTypeOf(bound, std::nullopt)
               : bound;
  }

  // Recursively substitute in compound types
  if (type->isReference()) {
    auto* rt = dynamic_cast<ReferenceType*>(type.get());
    auto newReferenced = substituteTypeParameters(rt->getReferencedType());
    if (newReferenced != rt->getReferencedType()) {
      auto result =
          std::make_shared<ReferenceType>(newReferenced, rt->isMutable());
      result->setLifetimeName(rt->getLifetimeName());
      result->setClassLifetimeArgs(rt->getClassLifetimeArgs());
      return result;
    }
    return type;
  }

  if (type->isRawPointer()) {
    auto* pt = dynamic_cast<sun::types::RawPointerType*>(type.get());
    auto newPointee = substituteTypeParameters(pt->getPointeeType());
    if (newPointee != pt->getPointeeType()) {
      return Types::RawPointer(newPointee);
    }
    return type;
  }

  if (type->isStaticPointer()) {
    auto* pt = dynamic_cast<sun::types::StaticPointerType*>(type.get());
    auto newPointee = substituteTypeParameters(pt->getPointeeType());
    if (newPointee != pt->getPointeeType()) {
      return Types::StaticPointer(newPointee);
    }
    return type;
  }

  if (type->isFunction()) {
    auto* ft = dynamic_cast<sun::types::FunctionType*>(type.get());
    auto newRet = substituteTypeParameters(ft->getReturnType());
    std::vector<TypePtr> newParams;
    bool changed = (newRet != ft->getReturnType());
    for (const auto& param : ft->getParamTypes()) {
      auto newParam = substituteTypeParameters(param);
      newParams.push_back(newParam);
      if (newParam != param) {
        changed = true;
      }
    }
    if (changed) {
      return Types::Function(newRet, std::move(newParams), ft->canThrow(),
                             ft->requiresUnsafe());
    }
    return type;
  }

  if (type->isLambda()) {
    auto* lt = dynamic_cast<LambdaType*>(type.get());
    auto newRet = substituteTypeParameters(lt->getReturnType());
    std::vector<TypePtr> newParams;
    bool changed = (newRet != lt->getReturnType());
    for (const auto& param : lt->getParamTypes()) {
      auto newParam = substituteTypeParameters(param);
      newParams.push_back(newParam);
      if (newParam != param) {
        changed = true;
      }
    }
    if (changed) {
      auto substituted = Types::Lambda(newRet, std::move(newParams),
                                       lt->canThrow(), lt->requiresUnsafe());
      // The <'_> marker is part of the type's identity and must survive
      // substitution, or spawn<F>'s specializations would lose it; the
      // lifetime metadata rides along with it
      static_cast<LambdaType*>(substituted.get())
          ->setHasRefCaptures(lt->hasRefCaptures());
      static_cast<LambdaType*>(substituted.get())
          ->setLifetimeName(lt->getLifetimeName());
      return substituted;
    }
    return type;
  }

  // Handle class types with type arguments (e.g., MatrixView<T> ->
  // MatrixView<i32>)
  if (type->isClass()) {
    auto* ct = dynamic_cast<sun::types::ClassType*>(type.get());
    const auto& typeArgs = ct->getTypeArguments();
    if (!typeArgs.empty()) {
      std::vector<TypePtr> newArgs;
      bool changed = false;
      for (const auto& arg : typeArgs) {
        auto newArg = substituteTypeParameters(arg);
        newArgs.push_back(newArg);
        if (newArg != arg) {
          changed = true;
        }
      }
      if (changed) {
        // Re-instantiate the generic with substituted type args
        if (const auto templateDeclaration =
                specializer_.lookupGenericClassOf(sema_, *ct)) {
          return specializer_.instantiateGenericClass(
              sema_, templateDeclaration, newArgs);
        }
        logAndThrowError("Cannot resolve generic class for '" +
                         ct->getDisplayName() + "'");
        return type;
      }
    }
    return type;
  }

  // Handle interface types with type arguments (e.g., IIterator<T> ->
  // IIterator<i32>)
  if (type->isInterface()) {
    auto* it = dynamic_cast<InterfaceType*>(type.get());
    const auto& typeArgs = it->getTypeArguments();
    if (!typeArgs.empty()) {
      std::vector<TypePtr> newArgs;
      bool changed = false;
      for (const auto& arg : typeArgs) {
        auto newArg = substituteTypeParameters(arg);
        newArgs.push_back(newArg);
        if (newArg != arg) {
          changed = true;
        }
      }
      if (changed) {
        const auto templateDeclaration =
            ctx_.lookupGenericInterface(it->sourceDeclaration(
                ctx_.prepareProgramInterface().declarationRegistry));
        if (!templateDeclaration) {
          logAndThrowError("Selected generic interface is not registered");
        }
        return specializer_.instantiateGenericInterface(
            sema_, templateDeclaration, newArgs);
      }
    }
    return type;
  }

  // Handle specialized enums with type arguments (e.g., Option<T> ->
  // Option<i32>)
  if (type->isEnum()) {
    auto* et = dynamic_cast<sun::types::EnumType*>(type.get());
    const auto& typeArgs = et->getGenericArgs();
    if (!typeArgs.empty()) {
      std::vector<TypePtr> newArgs;
      bool changed = false;
      for (const auto& arg : typeArgs) {
        auto newArg = substituteTypeParameters(arg);
        newArgs.push_back(newArg);
        if (newArg != arg) {
          changed = true;
        }
      }
      if (changed) {
        const auto templateDeclaration =
            ctx_.lookupGenericEnum(et->sourceDeclaration(
                ctx_.prepareProgramInterface().declarationRegistry));
        if (!templateDeclaration) {
          logAndThrowError("Selected generic enum is not registered");
        }
        return specializer_.instantiateGenericEnum(sema_, templateDeclaration,
                                                   newArgs);
      }
    }
    return type;
  }

  // Primitives, etc. don't need substitution
  return type;
}

// -------------------------------------------------------------------
// Type argument resolution helper
// -------------------------------------------------------------------

std::vector<TypePtr> TypeResolver::resolveTypeArguments(
    const std::vector<std::unique_ptr<sun::ast::TypeAnnotation>>&
        typeAnnotations,
    const std::optional<sun::support::SourceLocation>& location,
    const std::string& context) {
  std::vector<TypePtr> typeArgs;
  for (const auto& typeArg : typeAnnotations) {
    auto argType = typeAnnotationToType(*typeArg);
    if (!argType) {
      logAndThrowError("Invalid type argument in " + context, location);
    }
    typeArgs.push_back(argType);
  }
  return typeArgs;
}

// -------------------------------------------------------------------
// Type annotation to type conversion
// -------------------------------------------------------------------

size_t TypeResolver::resolveArrayDimension(
    const sun::ast::ArrayDimension& dimension) {
  // A numeric source size or an explicit size retained in imported metadata.
  if (dimension.size) {
    return *dimension.size;
  }

  const std::string& name = dimension.constantName;
  const std::string what = "array size '" + name + "'";
  auto reject = [&](const std::string& why) {
    logAndThrowError(what + " " + why, dimension.position);
  };

  // A global may be used before the line that declares it
  const VariableInfo* info = nullptr;
  if (auto dot = name.rfind('.'); dot != std::string::npos) {
    const auto modulePath = name.substr(0, dot);
    const QualifiedName qualifiedName(splitModulePath(modulePath),
                                       name.substr(dot + 1));
    sema_.declarations().ensureModuleGlobalAnalyzed(modulePath,
                                                    qualifiedName.baseName);
    info = ctx_.lookupQualifiedVariable(qualifiedName);
  } else {
    sema_.declarations().ensureGlobalAnalyzed(name);
    info = ctx_.lookupVariable(name);
  }
  if (!info) {
    reject("is not the name of a constant that is visible here");
  }
  if (!info->isGlobal) {
    reject("must be a constant declared at file or module scope, but '" + name +
           "' is a local variable");
  }
  if (!info->isConst) {
    reject("must be a constant, but '" + name +
           "' is a 'var'; declare it with 'const'");
  }

  using sun::semantic_analysis::constants::GlobalInitKind;
  const auto& declarations = ctx_.declarationRegistry();
  const auto* declaration =
      findVariableNode(ctx_.prepareProgramInterface(), info->declarationId);
  if (!declaration) {
    reject(
        "must be known at compile time, but the compiler has no value for '" +
        name + "'");
  }
  const auto& constant = *declaration;
  const auto* decision = ctx_.programInterface().getGlobalInitializer(constant);
  if (!decision) {
    decision = &sema_.evaluateDeclarationConstant(constant);
  }
  if (decision->kind != GlobalInitKind::Image || !decision->value) {
    reject("must be known at compile time, but '" + name +
           "' is initialized at startup because " +
           (decision->reason ? decision->reason->message
                             : std::string("it cannot be evaluated")));
  }

  const auto& value = *decision->value;
  if (!value.isInteger() || !value.type || !value.type->isIntegral()) {
    reject("must be an integer, but '" + name + "' has type '" +
           (value.type ? value.type->toDisplayString() : "unknown") + "'");
  }
  if (!value.isUnsigned() && value.getInteger().isNegative()) {
    reject("must not be negative, but '" + name + "' is " +
           value.toDisplayString());
  }

  return static_cast<size_t>(value.getInteger().getZExtValue());
}

TypePtr TypeResolver::typeAnnotationToType(
    const sun::ast::TypeAnnotation& annot) {
  return resolveAnnotation(annot);
}

TypePtr TypeResolver::resolveAnnotation(const sun::ast::TypeAnnotation& annot) {
  if (annot.declarationPersistentId) {
    auto id = ctx_.requireDeclaration(*annot.declarationPersistentId, "",
                                      std::nullopt, annot.baseName);
    std::vector<TypePtr> arguments;
    for (const auto& argument : annot.typeArguments) {
      arguments.push_back(typeAnnotationToType(*argument));
    }
    auto kind = ctx_.programInterface().declarationRegistry.getSourceKind(id);
    if (!arguments.empty()) {
      if (kind == DeclarationKind::Class) {
        const auto templateDeclaration = ctx_.lookupGenericClass(id);
        if (templateDeclaration) {
          return specializer_.instantiateGenericClass(
              sema_, templateDeclaration, arguments);
        }
      } else if (kind == DeclarationKind::Interface) {
        const auto templateDeclaration = ctx_.lookupGenericInterface(id);
        if (templateDeclaration) {
          return specializer_.instantiateGenericInterface(
              sema_, templateDeclaration, arguments);
        }
      } else if (kind == DeclarationKind::Enum) {
        const auto templateDeclaration = ctx_.lookupGenericEnum(id);
        if (templateDeclaration) {
          return specializer_.instantiateGenericEnum(sema_, templateDeclaration,
                                                     arguments);
        }
      }
      logAndThrowError("Imported generic type has no registered template",
                       annot.span);
    }
    if (kind == DeclarationKind::Class) {
      return ctx_.types()->getClass(id);
    }
    if (kind == DeclarationKind::Interface) {
      sema_.interfaces().ensureInterfaceShape(id);
      return ctx_.types()->getInterface(id);
    }
    return ctx_.types()->getEnum(id);
  }
  // Raw pointer types: raw_ptr<T> non-owning pointer for C interop
  if (annot.isRawPointer()) {
    if (!annot.elementType) {
      return nullptr;
    }
    TypePtr pointeeType = typeAnnotationToType(*annot.elementType);
    return Types::RawPointer(pointeeType);
  }

  // Static pointer types: static_ptr<T> pointer to immortal static data
  if (annot.isStaticPointer()) {
    if (!annot.elementType) {
      return nullptr;
    }
    TypePtr pointeeType = typeAnnotationToType(*annot.elementType);
    return Types::StaticPointer(pointeeType);
  }

  // Reference types: ref(T) with implicit dereferencing
  if (annot.isReference()) {
    if (!annot.elementType) {
      return nullptr;
    }
    // `ref array<T>` is the one place an unsized array may be written: a
    // view of some sized array with its rank erased
    TypePtr referencedType;
    if (annot.elementType->isArray() &&
        annot.elementType->arrayDimensions.empty()) {
      if (!annot.elementType->elementType) {
        logAndThrowError("array type requires an element type", annot.span);
      }
      TypePtr elemType = typeAnnotationToType(*annot.elementType->elementType);
      if (!elemType) {
        logAndThrowError("invalid array element type", annot.span);
      }
      referencedType = Types::Array(elemType, {});
    } else {
      referencedType = typeAnnotationToType(*annot.elementType);
    }
    if (!referencedType) {
      return nullptr;
    }
    auto refType =
        Types::Reference(referencedType, /*isMutable=*/!annot.constRef);
    // A named lifetime on the position ('ref 'a Bus') rides along as
    // metadata for the borrow checker; it is not part of the type. So do
    // the class application's lifetime arguments ('ref Bus<'this>'), which
    // must match the class's declared lifetimes one for one.
    static_cast<ReferenceType*>(refType.get())
        ->setLifetimeName(annot.lifetimeName);
    if (!annot.elementType->lifetimeArguments.empty()) {
      auto* referentClass =
          sun::types::tryGetType<sun::types::ClassType>(referencedType);
      size_t declared =
          referentClass ? referentClass->getLifetimeParams().size() : 0;
      if (annot.elementType->lifetimeArguments.size() != declared) {
        logAndThrowError(
            "'" + annot.elementType->baseName + "' declares " +
                std::to_string(declared) + " lifetime parameter(s), but " +
                std::to_string(annot.elementType->lifetimeArguments.size()) +
                " are applied here",
            annot.span);
      }
      static_cast<ReferenceType*>(refType.get())
          ->setClassLifetimeArgs(annot.elementType->lifetimeArguments);
    }
    return refType;
  }

  // Function-pointer types: function (Types) ReturnType
  if (annot.isFunction()) {
    if (annot.returnType && annot.returnType->isAnonymousFrameLambda()) {
      logAndThrowError(
          "an anonymous <'_> lambda type cannot be a return type - its "
          "captured "
          "environment lives in a stack frame that dies when the function "
          "returns",
          annot.span);
    }
    std::vector<TypePtr> paramTypes;
    for (const auto& param : annot.paramTypes) {
      paramTypes.push_back(typeAnnotationToType(*param));
    }
    TypePtr retType = annot.returnType ? typeAnnotationToType(*annot.returnType)
                                       : Types::Void();
    return Types::Function(retType, std::move(paramTypes), annot.canError,
                           annot.requiresUnsafe);
  }

  // Lambda types: () {} (anonymous function, fat pointer call)
  if (annot.isLambda()) {
    if (annot.returnType && annot.returnType->isAnonymousFrameLambda()) {
      logAndThrowError(
          "an anonymous <'_> lambda type cannot be a return type - its "
          "captured "
          "environment lives in a stack frame that dies when the function "
          "returns",
          annot.span);
    }
    std::vector<TypePtr> paramTypes;
    for (const auto& param : annot.paramTypes) {
      paramTypes.push_back(typeAnnotationToType(*param));
    }
    TypePtr retType = annot.returnType ? typeAnnotationToType(*annot.returnType)
                                       : Types::Void();
    bool canThrow =
        annot.canError || (annot.returnType && annot.returnType->canError);
    auto lambdaType = Types::Lambda(retType, std::move(paramTypes), canThrow,
                                    annot.requiresUnsafe);
    // `<'_>(…) => …` admits lambdas whose captured environment lives in a
    // stack frame; a plain annotation admits only environment-free lambdas.
    // A named lifetime ('<'a>') rides along as borrow-checker metadata.
    static_cast<LambdaType*>(lambdaType.get())->setHasRefCaptures(annot.refEnv);
    static_cast<LambdaType*>(lambdaType.get())
        ->setLifetimeName(annot.lifetimeName);
    return lambdaType;
  }

  // Array types: array<T, N> or array<T, M, N>. An unsized array<T> is a
  // view of storage owned elsewhere and may only be written behind `ref`
  // (handled by the reference case above).
  if (annot.isArray()) {
    if (!annot.elementType) {
      logAndThrowError("array type requires an element type", annot.span);
    }
    if (annot.arrayDimensions.empty()) {
      logAndThrowError(
          "an unsized array<T> is a view of a sized array and may only be "
          "used behind ref: write 'ref array<T>' or 'const ref array<T>', or "
          "give it a size: array<T, N>",
          annot.span);
    }
    TypePtr elemType = typeAnnotationToType(*annot.elementType);
    if (!elemType) {
      logAndThrowError("invalid array element type", annot.span);
    }
    std::vector<size_t> dimensions;
    dimensions.reserve(annot.arrayDimensions.size());
    for (const auto& dimension : annot.arrayDimensions) {
      dimensions.push_back(resolveArrayDimension(dimension));
    }
    return Types::Array(elemType, dimensions);
  }

  // Try primitive types first
  TypePtr primitiveType = Types::fromString(annot.baseName);
  if (primitiveType) {
    return primitiveType;
  }

  // Builtin traits are symbolic targets of _is and generic constraints.
  if (sun::semantic_analysis::type_analysis::isTypeTrait(annot.baseName)) {
    return Types::TypeParameter(annot.baseName);
  }

  // Check for type parameter binding (in generic context)
  auto typeParamBinding = ctx_.findTypeParameter(annot.baseName);
  if (typeParamBinding) {
    return typeParamBinding;
  }

  if (annot.baseName == "_promoted_integer") {
    if (annot.typeArguments.size() != 2) {
      logAndThrowError("_promoted_integer takes exactly two type arguments",
                       annot.span);
    }
    auto left = typeAnnotationToType(*annot.typeArguments[0]);
    auto right = typeAnnotationToType(*annot.typeArguments[1]);
    if ((!left->isIntegral() && !left->isTypeParameter()) ||
        (!right->isIntegral() && !right->isTypeParameter())) {
      logAndThrowError("_promoted_integer requires integer types", annot.span);
    }
    return std::get<TypePtr>(TypeInferer::numeric(left, right));
  }

  // _return_type_of<F>: what F returns. A type computed from another type
  // rather than named outright, so it is resolved here rather than looked up.
  if (annot.baseName == "_return_type_of") {
    if (annot.typeArguments.size() != 1) {
      logAndThrowError("_return_type_of takes exactly one type argument",
                       annot.span);
    }
    return returnTypeOf(typeAnnotationToType(*annot.typeArguments[0]),
                        annot.span);
  }

  // Check if this is a generic type usage like List<i32>
  if (annot.isGeneric()) {
    // Convert type arguments to TypePtrs
    std::vector<TypePtr> typeArgs;
    for (const auto& typeArg : annot.typeArguments) {
      auto argType = typeAnnotationToType(*typeArg);
      if (!argType) {
        logAndThrowError(
            "invalid type argument in generic type '" + annot.baseName + "'",
            annot.span);
      }
      typeArgs.push_back(argType);
    }

    // Resolve the base name through using statements
    sun::semantic_analysis::QualifiedName resolved =
        ctx_.resolveNameWithUsings(annot.baseName);

    // Try to instantiate the generic class
    // Use the original dotted name for module-qualified lookups (e.g.,
    // "Test.Inner") so lookupGenericClass can find it via module path.
    // Fall back to resolved.baseName for using-imported names.
    std::string lookupName = annot.baseName.find('.') != std::string::npos
                                 ? annot.baseName
                                 : resolved.baseName;
    // Generic enum (e.g., Option<i32>) — checked first to avoid the noisy
    // unknown-class/interface fallthrough below
    if (const auto templateDeclaration = ctx_.lookupGenericEnum(lookupName)) {
      auto specializedEnum = specializer_.instantiateGenericEnum(
          sema_, templateDeclaration, typeArgs);
      if (specializedEnum) {
        return specializedEnum;
      }
    }

    // Generic interface (e.g., IIterator<i32, Range>)
    if (const auto templateDeclaration =
            ctx_.lookupGenericInterface(lookupName)) {
      auto specializedInterface = specializer_.instantiateGenericInterface(
          sema_, templateDeclaration, typeArgs);
      if (specializedInterface) {
        return specializedInterface;
      }
    }

    // Guarded so the unknown-name case reports here, with a source location,
    // rather than from inside the instantiation helper.
    if (ctx_.lookupGenericClass(lookupName)) {
      auto specializedClass =
          specializer_.instantiateGenericClass(sema_, lookupName, typeArgs);
      if (specializedClass) {
        return specializedClass;
      }
    }

    logAndThrowError("Unknown generic type '" + annot.baseName +
                         "'. No generic class, interface or enum by that name "
                         "is visible here — check the spelling, and that the "
                         "module declaring it is imported in this scope.",
                     annotationLocation(annot.span, ctx_.currentLocation()));
  }

  // Resolve the base name through using statements. A dotted name keeps its
  // module path, so the lookups below can find the symbol inside that module
  // (the generic branch above does the same).
  sun::semantic_analysis::QualifiedName resolved =
      ctx_.resolveNameWithUsings(annot.baseName);
  const std::string& lookupName = annot.baseName.find('.') != std::string::npos
                                      ? annot.baseName
                                      : resolved.baseName;

  // Check for type aliases (lexically scoped)
  auto aliasType = sema_.declarations().resolveTypeAlias(lookupName);
  if (aliasType) {
    return aliasType;
  }

  // Check for user-defined class types
  auto classType = ctx_.lookupClass(lookupName);
  if (classType) {
    if (!ctx_.isCollectingDeclarations()) {
      sema_.declarations().resolvePendingDeclaration(
          classType->getDeclarationId());
    }
    return classType;
  }

  // Check for generic class definitions (used as type parameter in nested
  // generics)
  const auto templateDeclaration = ctx_.lookupGenericClass(lookupName);
  if (templateDeclaration) {
    // This is a reference to a generic class without type arguments
    // Return a type parameter type (this should really be an error in most
    // contexts)
    return Types::TypeParameter(
        annot.baseName, {}, templateDeclaration,
        ctx_.programInterface().declarationRegistry.getSessionIdentity());
  }

  // Check for user-defined interface types
  auto interfaceType = ctx_.lookupInterface(lookupName);
  if (interfaceType) {
    sema_.interfaces().ensureInterfaceShape(interfaceType->getDeclarationId());
    return interfaceType;
  }

  // Check for user-defined enum types
  auto enumType = ctx_.lookupEnum(lookupName);
  if (enumType) {
    return enumType;
  }

  logAndThrowError("Unknown type '" + annot.baseName +
                       "'. No class, interface or enum by that name is "
                       "visible here — check the spelling, and that the "
                       "module declaring it is imported in this scope.",
                   annotationLocation(annot.span, ctx_.currentLocation()));
}

// -------------------------------------------------------------------
// Const view
// -------------------------------------------------------------------

// The const view of a type: every `ref` in it becomes `const ref`. A payload
// enum such as Option<ref T> is re-instantiated as Option<const ref T>; both
// lower to the same layout, so a value crosses between them through memory
// without codegen help. Classes are not viewed (a class holding a borrow of
// its receiver is not a pattern the stdlib uses).
TypePtr TypeResolver::createConstView(TypePtr type) {
  if (!type) {
    return type;
  }
  if (type->isReference()) {
    auto* ref = static_cast<const ReferenceType*>(type.get());
    if (!ref->isMutable()) {
      return type;
    }
    return Types::Reference(ref->getReferencedType(), /*isMutable=*/false);
  }
  if (type->isEnum()) {
    auto* enumType = static_cast<const sun::types::EnumType*>(type.get());
    if (!enumType->isGenericSpecialization()) {
      return type;
    }
    std::vector<TypePtr> args;
    bool changed = false;
    for (const auto& arg : enumType->getGenericArgs()) {
      TypePtr viewed = createConstView(arg);
      changed = changed || viewed != arg;
      args.push_back(viewed);
    }
    if (!changed) {
      return type;
    }
    const auto templateDeclaration =
        ctx_.lookupGenericEnum(enumType->sourceDeclaration(
            ctx_.prepareProgramInterface().declarationRegistry));
    if (!templateDeclaration) {
      logAndThrowError("Selected generic enum is not registered");
    }
    return specializer_.instantiateGenericEnum(sema_, templateDeclaration,
                                               args);
  }
  return type;
}

}  // namespace sun::semantic_analysis::type_analysis
