/**
 * Matches read-only parameter shapes to deduce generic type arguments.
 * Keep deduction independent of semantic sessions and declaration lookup.
 * Callers supply resolved facts, request specializations, and report failures.
 */

#include "semantic_analysis/type_analysis/generic_type_arguments.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include "ast/type_annotation.h"
#include "semantic_analysis/type_analysis/type_inferer.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/function_type.h"
#include "types/interface_type.h"
#include "types/lambda_type.h"
#include "types/pointer_types.h"
#include "types/type.h"
#include "types/type_parameter_type.h"
#include "types/type_utils.h"

/** Deduces type arguments from supplied parameter and argument shapes. */
namespace sun::semantic_analysis::type_analysis {
using sun::types::ArrayType;
using sun::types::ClassType;
using sun::types::EnumType;
using sun::types::FunctionType;
using sun::types::InterfaceType;
using sun::types::LambdaType;
using sun::types::RawPointerType;
using sun::types::StaticPointerType;
using sun::types::TypeParameterType;
using sun::types::TypePtr;
using sun::types::unwrapRef;

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/** Reports whether a name is one of the declared generic parameters. */
bool isNamed(const std::vector<std::string>& typeParams,
             const std::string& name) {
  return std::find(typeParams.begin(), typeParams.end(), name) !=
         typeParams.end();
}

/**
 * The element a pointer or array parameter binds against.
 */
TypePtr elementOf(const TypePtr& type) {
  if (type->isArray()) {
    return static_cast<const ArrayType*>(type.get())->getElementType();
  }
  if (type->isRawPointer()) {
    return static_cast<const RawPointerType*>(type.get())->getPointeeType();
  }
  if (type->isStaticPointer()) {
    return static_cast<const StaticPointerType*>(type.get())->getPointeeType();
  }
  return nullptr;
}

/**
 * The type arguments of a generic class or enum value.
 */
const std::vector<TypePtr>* typeArgumentsOf(const TypePtr& type) {
  if (type->isClass()) {
    return &static_cast<const ClassType*>(type.get())->getTypeArguments();
  }
  if (type->isEnum()) {
    return &static_cast<const EnumType*>(type.get())->getGenericArgs();
  }
  if (type->isInterface()) {
    return &static_cast<const InterfaceType*>(type.get())->getTypeArguments();
  }
  return nullptr;
}

/**
 * Not named `bind`: argument-dependent lookup would pick std::bind for a
 * std::string/shared_ptr/map argument list and silently build a binder.
 */
void bindName(const std::string& name, const TypePtr& value,
              std::map<std::string, TypePtr>& bindings) {
  if (!value) {
    return;
  }
  auto existing = bindings.find(name);
  if (existing == bindings.end()) {
    bindings[name] = value;
  }
}

}  // namespace

/** Infers generic bindings by matching a parameter type against an argument
 * type. */
static void bindTypeShape(const sun::ast::TypeAnnotation& param,
                          const TypePtr& argType,
                          const std::vector<std::string>& typeParams,
                          std::map<std::string, TypePtr>& bindings,
                          bool preserveReference) {
  if (!argType) {
    return;
  }

  // `ref T` against an argument of type T (or ref T)
  if (param.baseName == "ref" && param.elementType) {
    bindTypeShape(*param.elementType, unwrapRef(argType), typeParams, bindings,
                  true);
    return;
  }

  TypePtr value = preserveReference ? argType : unwrapRef(argType);
  if (!value) {
    return;
  }

  // The parameter is the type parameter itself: T, bound to the argument
  if (param.typeArguments.empty() && isNamed(typeParams, param.baseName)) {
    bindName(param.baseName, value, bindings);
    return;
  }

  // Callable annotations can bind parameters nested in their return types.
  if (param.returnType && (value->isFunction() || value->isLambda())) {
    const auto& parameters =
        value->isFunction()
            ? static_cast<const FunctionType&>(*value).getParamTypes()
            : static_cast<const LambdaType&>(*value).getParamTypes();
    auto returned =
        value->isFunction()
            ? static_cast<const FunctionType&>(*value).getReturnType()
            : static_cast<const LambdaType&>(*value).getReturnType();
    for (size_t i = 0; i < param.paramTypes.size() && i < parameters.size();
         ++i) {
      bindTypeShape(*param.paramTypes[i], parameters[i], typeParams, bindings,
                    true);
    }
    bindTypeShape(*param.returnType, returned, typeParams, bindings, true);
    return;
  }

  // array<T> / raw_ptr<T> / static_ptr<T>: bind against the element
  if (param.elementType) {
    if (TypePtr element = elementOf(value)) {
      bindTypeShape(*param.elementType, element, typeParams, bindings, true);
    }
    return;
  }

  // Vec<T>, Map<K, V>, Option<T>: bind against the argument's type arguments
  if (!param.typeArguments.empty()) {
    const std::vector<TypePtr>* args = typeArgumentsOf(value);
    if (!args) {
      return;
    }
    for (size_t i = 0; i < param.typeArguments.size() && i < args->size();
         ++i) {
      bindTypeShape(*param.typeArguments[i], (*args)[i], typeParams, bindings,
                    true);
    }
  }
}

/** Infers generic bindings by matching a parameter type against an argument
 * type. */
static void bindTypeShape(const TypePtr& param, const TypePtr& argType,
                          const std::vector<std::string>& typeParams,
                          std::map<std::string, TypePtr>& bindings,
                          bool preserveReference) {
  if (!param || !argType) {
    return;
  }

  // `ref T` against an argument of type T (or ref T)
  if (param->isReference()) {
    bindTypeShape(unwrapRef(param), unwrapRef(argType), typeParams, bindings,
                  true);
    return;
  }

  TypePtr value = preserveReference ? argType : unwrapRef(argType);
  if (!value) {
    return;
  }

  if (param->isTypeParameter()) {
    const auto& name =
        static_cast<const TypeParameterType*>(param.get())->getName();
    if (isNamed(typeParams, name)) {
      bindName(name, value, bindings);
    }
    return;
  }

  // array<T> / raw_ptr<T> / static_ptr<T>: bind against the element
  if (TypePtr paramElement = elementOf(param)) {
    if (TypePtr element = elementOf(value)) {
      bindTypeShape(paramElement, element, typeParams, bindings, true);
    }
    return;
  }

  if (param->isFunction() && value->isFunction()) {
    const auto& p = static_cast<const FunctionType&>(*param);
    const auto& a = static_cast<const FunctionType&>(*value);
    for (size_t i = 0;
         i < p.getParamTypes().size() && i < a.getParamTypes().size(); ++i) {
      bindTypeShape(p.getParamTypes()[i], a.getParamTypes()[i], typeParams,
                    bindings, true);
    }
    bindTypeShape(p.getReturnType(), a.getReturnType(), typeParams, bindings,
                  true);
    return;
  }

  // (A) T, (A, B) T: bind a lambda parameter's signature
  if (param->isLambda() && value->isLambda()) {
    auto* p = static_cast<const LambdaType*>(param.get());
    auto* a = static_cast<const LambdaType*>(value.get());
    const auto& pParams = p->getParamTypes();
    const auto& aParams = a->getParamTypes();
    for (size_t i = 0; i < pParams.size() && i < aParams.size(); ++i) {
      bindTypeShape(pParams[i], aParams[i], typeParams, bindings, true);
    }
    bindTypeShape(p->getReturnType(), a->getReturnType(), typeParams, bindings,
                  true);
    return;
  }

  // Vec<T>, Map<K, V>, Option<T>: bind against the argument's type arguments
  const std::vector<TypePtr>* paramArgs = typeArgumentsOf(param);
  const std::vector<TypePtr>* args =
      paramArgs ? typeArgumentsOf(value) : nullptr;
  if (!paramArgs || !args) {
    return;
  }
  for (size_t i = 0; i < paramArgs->size() && i < args->size(); ++i) {
    bindTypeShape((*paramArgs)[i], (*args)[i], typeParams, bindings, true);
  }
}

/** Deduces a call argument, allowing an outer reference to supply a value
 * parameter. */
void bindTypeParameters(const sun::ast::TypeAnnotation& param,
                        const TypePtr& argType,
                        const std::vector<std::string>& typeParams,
                        std::map<std::string, TypePtr>& bindings) {
  bindTypeShape(param, argType, typeParams, bindings, false);
}

/** Preserves references nested in resolved generic arguments and callable
 * signatures. */
void bindTypeParameters(const TypePtr& param, const TypePtr& argType,
                        const std::vector<std::string>& typeParams,
                        std::map<std::string, TypePtr>& bindings) {
  bindTypeShape(param, argType, typeParams, bindings, false);
}

/** Reports whether a semantic type contains an unbound generic parameter. */
bool mentionsTypeParameter(const TypePtr& type) {
  if (!type) {
    return false;
  }
  if (type->isTypeParameter()) {
    return true;
  }
  if (type->isReference()) {
    return mentionsTypeParameter(unwrapRef(type));
  }
  if (TypePtr element = elementOf(type)) {
    return mentionsTypeParameter(element);
  }
  if (type->isFunction()) {
    auto* f = static_cast<const FunctionType*>(type.get());
    return std::any_of(f->getParamTypes().begin(), f->getParamTypes().end(),
                       mentionsTypeParameter) ||
           mentionsTypeParameter(f->getReturnType());
  }
  if (type->isLambda()) {
    auto* l = static_cast<const LambdaType*>(type.get());
    return std::any_of(l->getParamTypes().begin(), l->getParamTypes().end(),
                       mentionsTypeParameter) ||
           mentionsTypeParameter(l->getReturnType());
  }
  if (const std::vector<TypePtr>* args = typeArgumentsOf(type)) {
    return std::any_of(args->begin(), args->end(), mentionsTypeParameter);
  }
  return false;
}

/** Checks each type in turn for a type parameter. */
bool anyMentionsTypeParameter(const std::vector<TypePtr>& types) {
  return std::any_of(types.begin(), types.end(), [](const TypePtr& type) {
    return mentionsTypeParameter(type);
  });
}

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/**
 * Turn the bindings into the full type-argument list, in declaration order.
 * A type argument written at the call site is the caller's choice: it
 * replaces whatever the arguments suggested, and an argument that disagrees
 * with it is reported when the specialization is type-checked, not papered
 * over by inference. A binding may still be a type parameter — the call sits
 * in a template body; the caller decides whether it can specialize.
 */
InferenceResult<std::vector<TypePtr>> completeTypeArguments(
    const std::vector<std::string>& typeParams,
    std::map<std::string, TypePtr>& bindings,
    const std::vector<TypePtr>& explicitTypeArgs) {
  for (size_t i = 0; i < explicitTypeArgs.size() && i < typeParams.size();
       ++i) {
    bindings[typeParams[i]] = explicitTypeArgs[i];
  }

  std::vector<TypePtr> typeArgs;
  for (const auto& typeParam : typeParams) {
    auto found = bindings.find(typeParam);
    if (found == bindings.end() || !found->second) {
      return InferenceFailure{
          InferenceFailure::Kind::UnboundParameter, {}, {}, typeParam};
    }
    typeArgs.push_back(found->second);
  }
  return typeArgs;
}

}  // namespace

/** Deduce bindings from supplied parameter shapes, keeping the first binding.
 */
template <class Shape>
InferenceResult<std::vector<TypePtr>> deduce(
    const std::vector<std::string>& parameters,
    const std::vector<Shape>& shapes, const std::vector<TypePtr>& arguments,
    const std::vector<TypePtr>& explicitArguments) {
  std::map<std::string, TypePtr> bindings;
  for (size_t i = 0; i < shapes.size() && i < arguments.size(); ++i) {
    bindTypeParameters(shapes[i], arguments[i], parameters, bindings);
  }
  return completeTypeArguments(parameters, bindings, explicitArguments);
}

InferenceResult<std::vector<TypePtr>> inferTypeArguments(
    const std::vector<std::string>& parameters,
    const std::vector<sun::ast::TypeAnnotation>& shapes,
    const std::vector<TypePtr>& arguments,
    const std::vector<TypePtr>& explicitArguments) {
  return deduce(parameters, shapes, arguments, explicitArguments);
}

InferenceResult<std::vector<TypePtr>> inferTypeArguments(
    const std::vector<std::string>& parameters,
    const std::vector<TypePtr>& shapes, const std::vector<TypePtr>& arguments,
    const std::vector<TypePtr>& explicitArguments) {
  return deduce(parameters, shapes, arguments, explicitArguments);
}
}  // namespace sun::semantic_analysis::type_analysis
