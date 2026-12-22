/** @file Provides frontend views of canonical semantic types. */
#include "semantic_analysis/type_registry.h"

#include "semantic_analysis/declarations/lifetime_kind.h"
#include "types/type_factory.h"

/** Resolves declaration identities and structural language types. */
namespace sun::semantic_analysis {
sun::types::TypePtr TypeRegistry::getFrontendType(
    program::TypeId id, const LifetimeContract& lifetimes) {
  using namespace sun::types;
  using program::TypeKind;
  const auto& type = getCanonicalType(id);
  /** Restore a source lifetime spelling from its semantic identity. */
  const auto lifetimeName = [&](const LifetimeUse& use) -> std::string {
    switch (use.kind) {
      case LifetimeKind::Elided:
        return {};
      case LifetimeKind::Anonymous:
        return "_";
      case LifetimeKind::Static:
        return "static";
      case LifetimeKind::Receiver:
        return "this";
      case LifetimeKind::Parameter:
        return declarations_.getDeclarationRecord(use.parameter).name;
    }
    sun::support::logAndThrowError("Unknown canonical lifetime");
  };
  switch (type.kind) {
    case TypeKind::Void:
      return Types::Void();
    case TypeKind::Bool:
      return Types::Bool();
    case TypeKind::Char:
      return Types::Char();
    case TypeKind::Slice:
      return Types::Slice();
    case TypeKind::NullPointer:
      return Types::NullPointer();
    case TypeKind::Integer:
      return Types::fromString(std::string(type.isSigned ? "i" : "u") +
                               std::to_string(type.bitWidth));
    case TypeKind::Float:
      return Types::fromString("f" + std::to_string(type.bitWidth));
    case TypeKind::Nominal:
      switch (declarations_.getSourceKind(type.declaration)) {
        case DeclarationKind::Class:
          return getClass(type.declaration);
        case DeclarationKind::Interface:
          return getInterface(type.declaration);
        case DeclarationKind::Enum:
          return getEnum(type.declaration);
        default:
          sun::support::logAndThrowError("Unexpected nominal declaration");
      }
    case TypeKind::Reference: {
      auto result = std::make_shared<ReferenceType>(
          getFrontendType(type.element), type.isMutable);
      result->setLifetimeName(lifetimeName(lifetimes.lifetime));
      std::vector<std::string> arguments;
      for (const auto& lifetime : lifetimes.arguments) {
        arguments.push_back(lifetimeName(lifetime));
      }
      result->setClassLifetimeArgs(std::move(arguments));
      return result;
    }
    case TypeKind::Pointer:
      return Types::RawPointer(getFrontendType(type.element));
    case TypeKind::StaticPointer:
      return Types::StaticPointer(getFrontendType(type.element));
    case TypeKind::Array:
      return Types::Array(getFrontendType(type.element),
                          {type.dimensions.begin(), type.dimensions.end()});
    case TypeKind::Function:
    case TypeKind::Lambda: {
      std::vector<TypePtr> parameters;
      for (size_t i = 0; i < type.parameters.size(); ++i) {
        parameters.push_back(
            getFrontendType(type.parameters[i], i < lifetimes.parameters.size()
                                                    ? lifetimes.parameters[i]
                                                    : LifetimeContract{}));
      }
      auto result = getFrontendType(
          type.result, lifetimes.results.empty() ? LifetimeContract{}
                                                 : lifetimes.results.front());
      if (type.kind == TypeKind::Function) {
        return Types::Function(result, parameters, type.canThrow,
                               type.requiresUnsafe);
      }
      auto lambda = std::make_shared<LambdaType>(
          result, parameters, type.canThrow, type.requiresUnsafe);
      lambda->setHasRefCaptures(type.hasRefEnvironment);
      lambda->setLifetimeName(lifetimeName(lifetimes.lifetime));
      return lambda;
    }
    case TypeKind::Module:
      return Types::Module(type.name);
    case TypeKind::TypeParameter:
      return Types::TypeParameter(type.name, {}, type.declaration,
                                  declarations_.getSessionIdentity());
  }
  sun::support::logAndThrowError("Unknown canonical type");
}
}  // namespace sun::semantic_analysis
