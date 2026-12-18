#include "moon_bundling/metadata_types.h"

#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ast.pb.h"
#include "google/protobuf/descriptor.h"
#include "google/protobuf/message.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/semantic_context.h"
#include "semantic_analysis/type_analysis/type_traits.h"
#include "support/error.h"
#include "types.pb.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/function_type.h"
#include "types/interface_type.h"
#include "types/lambda_type.h"
#include "types/nominal_type.h"
#include "types/pointer_types.h"
#include "types/reference_type.h"
#include "types/type.h"
#include "types/type_cast.h"
#include "types/type_factory.h"

/** Builds and loads compiled Moon libraries and their declaration metadata. */
namespace sun::moon_bundling {
namespace pbc = sun::proto::ast;

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/** Serializes a named type with its declaration identity and generic arguments.
 */
void nominal(pbc::TypeAnnotation& out, const sun::types::NominalType& type,
             const std::string& display,
             const std::vector<sun::types::TypePtr>& args,
             const sun::semantic_analysis::DeclarationRegistry& declarations) {
  out.set_base_name(display);
  out.set_declaration_persistent_id(
      sun::semantic_analysis::PersistentDeclarationId::fromDeclaration(
          type.sourceDeclaration(declarations), declarations)
          .encoding());
  for (const auto& arg : args) {
    *out.add_type_arguments() = exportType(arg, declarations);
  }
}

/**
 * A template's parameters are names, even when no specialization was requested.
 */
void parameters(const google::protobuf::Message& message,
                std::set<std::string>& names) {
  const auto* desc = message.GetDescriptor();
  const auto* reflection = message.GetReflection();
  if (const auto* field = desc->FindFieldByName("type_params")) {
    for (int i = 0; i < reflection->FieldSize(message, field); ++i) {
      const auto& parameter = reflection->GetRepeatedMessage(message, field, i);
      names.insert(parameter.GetReflection()->GetString(
          parameter, parameter.GetDescriptor()->FindFieldByName("name")));
    }
  }
  if (const auto* field = desc->FindFieldByName("proto")) {
    parameters(reflection->GetMessage(message, field), names);
  }
}

/** Binds serialized type references to declarations in the current analysis
 * context. */
void bindDeclarationTypes(google::protobuf::Message& message,
                          sun::semantic_analysis::SemanticContext& ctx,
                          std::set<std::string> names, bool inBody = false) {
  parameters(message, names);
  if (message.GetDescriptor() == pbc::TypeAnnotation::descriptor()) {
    auto& annotation = static_cast<pbc::TypeAnnotation&>(message);
    const auto& name = annotation.base_name();
    if (!annotation.has_declaration_persistent_id() && !names.contains(name) &&
        !sun::types::Types::fromString(name) &&
        !sun::semantic_analysis::type_analysis::isTypeTrait(name) &&
        name != "_return_type_of" && name != "_promoted_integer" &&
        name != "_params_of" && name != "ref" && name != "raw_ptr" &&
        name != "static_ptr" && name != "array" && name != "fn" &&
        name != "lambda") {
      sun::semantic_analysis::DeclarationId ref;
      if (auto* generic = ctx.lookupGenericClass(name)) {
        ref = ctx.declarationRegistry().getDeclarationId(*generic->AST);
      } else if (auto* generic = ctx.lookupGenericInterface(name)) {
        ref = ctx.declarationRegistry().getDeclarationId(*generic->AST);
      } else if (auto* generic = ctx.lookupGenericEnum(name)) {
        ref = ctx.declarationRegistry().getDeclarationId(*generic->AST);
      } else if (auto type = ctx.findTypeAlias(name)) {
        auto expanded = exportType(type, ctx.state().declarationRegistry);
        expanded.set_can_error(annotation.can_error() || expanded.can_error());
        if (!annotation.lifetime_arguments().empty()) {
          *expanded.mutable_lifetime_arguments() =
              annotation.lifetime_arguments();
        }
        annotation = std::move(expanded);
      } else if (auto type = ctx.lookupClass(name)) {
        ref = type->sourceDeclaration(ctx.state().declarationRegistry);
      } else if (auto type = ctx.lookupInterface(name)) {
        ref = type->sourceDeclaration(ctx.state().declarationRegistry);
      } else if (auto type = ctx.lookupEnum(name)) {
        ref = type->sourceDeclaration(ctx.state().declarationRegistry);
      } else if (!inBody) {
        sun::support::logAndThrowError(
            "Cannot bind exported type '" + name + "'", ctx.currentLocation());
      }
      if (ref) {
        annotation.set_declaration_persistent_id(
            sun::semantic_analysis::PersistentDeclarationId::fromDeclaration(
                ref, ctx.state().declarationRegistry)
                .encoding());
      }
    }
  } else if (message.GetDescriptor() ==
             pbc::ImplementedInterface::descriptor()) {
    auto& impl = static_cast<pbc::ImplementedInterface&>(message);
    pbc::TypeAnnotation annotation;
    annotation.set_base_name(impl.name());
    bindDeclarationTypes(annotation, ctx, names);
    if (annotation.has_declaration_persistent_id()) {
      impl.set_declaration_persistent_id(
          annotation.declaration_persistent_id());
    }
  } else if (message.GetDescriptor() == pbc::TypeParameter::descriptor()) {
    auto& param = static_cast<pbc::TypeParameter&>(message);
    if (param.has_constraint() &&
        !sun::semantic_analysis::type_analysis::isTypeTrait(
            param.constraint())) {
      pbc::TypeAnnotation annotation;
      annotation.set_base_name(param.constraint());
      bindDeclarationTypes(annotation, ctx, names);
      if (annotation.has_declaration_persistent_id()) {
        param.set_declaration_persistent_id(
            annotation.declaration_persistent_id());
      }
    }
  }
  const auto* reflection = message.GetReflection();
  std::vector<const google::protobuf::FieldDescriptor*> fields;
  reflection->ListFields(message, &fields);
  for (const auto* field : fields) {
    if (field->cpp_type() !=
        google::protobuf::FieldDescriptor::CPPTYPE_MESSAGE) {
      continue;
    }
    bool body = inBody || field->name() == "body";
    if (field->is_repeated()) {
      for (int i = 0; i < reflection->FieldSize(message, field); ++i) {
        bindDeclarationTypes(
            *reflection->MutableRepeatedMessage(&message, field, i), ctx, names,
            body);
      }
    } else {
      bindDeclarationTypes(*reflection->MutableMessage(&message, field), ctx,
                           names, body);
    }
  }
}
}  // namespace

/** Serializes a semantic type with its persistent declaration identity. */
pbc::TypeAnnotation exportType(
    const sun::types::TypePtr& type,
    const sun::semantic_analysis::DeclarationRegistry& declarations) {
  pbc::TypeAnnotation out;
  if (!type) {
    sun::support::logAndThrowError("Cannot export an unresolved type");
  }
  if (auto* value = sun::types::tryGetType<sun::types::ReferenceType>(type)) {
    out.set_base_name("ref");
    out.set_const_ref(!value->isMutable());
    out.set_lifetime_name(value->getLifetimeName());
    *out.mutable_element_type() =
        exportType(value->getReferencedType(), declarations);
    for (const auto& lifetime : value->getClassLifetimeArgs()) {
      out.mutable_element_type()->add_lifetime_arguments(lifetime);
    }
  } else if (auto* value =
                 sun::types::tryGetType<sun::types::RawPointerType>(type)) {
    out.set_base_name("raw_ptr");
    *out.mutable_element_type() =
        exportType(value->getPointeeType(), declarations);
  } else if (auto* value =
                 sun::types::tryGetType<sun::types::StaticPointerType>(type)) {
    out.set_base_name("static_ptr");
    *out.mutable_element_type() =
        exportType(value->getPointeeType(), declarations);
  } else if (auto* value =
                 sun::types::tryGetType<sun::types::ArrayType>(type)) {
    out.set_base_name("array");
    *out.mutable_element_type() =
        exportType(value->getElementType(), declarations);
    for (auto dim : value->getDimensions()) {
      out.add_array_dimensions()->set_size(dim);
    }
  } else if (auto* value =
                 sun::types::tryGetType<sun::types::FunctionType>(type)) {
    out.set_base_name("fn");
    out.set_can_error(value->canThrow());
    out.set_requires_unsafe(value->requiresUnsafe());
    *out.mutable_return_type() =
        exportType(value->getReturnType(), declarations);
    for (const auto& arg : value->getParamTypes()) {
      *out.add_param_types() = exportType(arg, declarations);
    }
  } else if (auto* value =
                 sun::types::tryGetType<sun::types::LambdaType>(type)) {
    out.set_base_name("lambda");
    out.set_can_error(value->canThrow());
    out.set_requires_unsafe(value->requiresUnsafe());
    out.set_ref_env(value->hasRefCaptures());
    out.set_lifetime_name(value->getLifetimeName());
    *out.mutable_return_type() =
        exportType(value->getReturnType(), declarations);
    for (const auto& arg : value->getParamTypes()) {
      *out.add_param_types() = exportType(arg, declarations);
    }
  } else if (auto* value =
                 sun::types::tryGetType<sun::types::ClassType>(type)) {
    nominal(out, *value, value->toDisplayString(), value->getTypeArguments(),
            declarations);
  } else if (auto* value =
                 sun::types::tryGetType<sun::types::InterfaceType>(type)) {
    nominal(out, *value, value->toDisplayString(), value->getTypeArguments(),
            declarations);
  } else if (auto* value = sun::types::tryGetType<sun::types::EnumType>(type)) {
    nominal(out, *value, value->getDisplayName(), value->getGenericArgs(),
            declarations);
  } else {
    out.set_base_name(type->toString());
  }
  return out;
}

/** Resolves serialized type references in the active semantic context. */
void bindMetadataTypes(google::protobuf::Message& message,
                       sun::semantic_analysis::SemanticContext& context) {
  bindDeclarationTypes(message, context, {});
}
}  // namespace sun::moon_bundling
