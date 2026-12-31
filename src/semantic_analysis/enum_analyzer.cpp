// enum_analyzer.cpp — All enum semantic analysis: definitions, payload
// validation, variant construction, generic enum templates/instantiation, and
// match analysis with exhaustiveness checking.

#include "semantic_analysis/enum_analyzer.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/type_annotation.h"
#include "ast/variable_reference_ast.h"
#include "semantic_analysis/call_analysis/call_analyzer.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declaration_rules.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/type_analysis/type_rules.h"
#include "support/error.h"
#include "types/argument_compatibility.h"
#include "types/enum_type.h"
#include "types/interface_type.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

using sun::types::EnumType;
using sun::types::TypePtr;
using sun::types::Types;

using sun::ast::CallExprAST;
using sun::ast::ExprAST;
using sun::ast::MemberAccessAST;
using sun::support::logAndThrowError;
using sun::support::logWarning;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

using sun::types::isAssignableTo;
using sun::types::unwrapRef;

// -------------------------------------------------------------------
// Local helpers
// -------------------------------------------------------------------

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/**
 * Unify a payload annotation against an argument type, binding directly
 * mentioned type parameters (T, raw_ptr&lt;T&gt;, static_ptr&lt;T&gt;). Nested
 * generic payloads contribute no bindings (annotate the target instead).
 * Returns false on a conflicting binding.
 */
bool unifyPayloadTypeParam(const sun::ast::TypeAnnotation& annot,
                           const TypePtr& argType,
                           const std::vector<std::string>& typeParams,
                           std::map<std::string, TypePtr>& bindings,
                           std::string& conflictParam) {
  if (!argType) {
    return true;
  }
  TypePtr arg = sun::types::unwrapRef(argType);

  bool isParam = false;
  for (const auto& p : typeParams) {
    if (p == annot.baseName) {
      isParam = true;
      break;
    }
  }
  if (isParam && !annot.elementType && annot.typeArguments.empty()) {
    auto it = bindings.find(annot.baseName);
    if (it != bindings.end()) {
      if (!it->second->equals(*arg)) {
        conflictParam = annot.baseName;
        return false;
      }
      return true;
    }
    bindings[annot.baseName] = arg;
    return true;
  }

  if (annot.elementType) {
    if (annot.baseName == "raw_ptr" && arg->isRawPointer()) {
      return unifyPayloadTypeParam(
          *annot.elementType,
          static_cast<sun::types::RawPointerType*>(arg.get())->getPointeeType(),
          typeParams, bindings, conflictParam);
    }
    if (annot.baseName == "static_ptr" && arg->isStaticPointer()) {
      return unifyPayloadTypeParam(
          *annot.elementType,
          static_cast<sun::types::StaticPointerType*>(arg.get())
              ->getPointeeType(),
          typeParams, bindings, conflictParam);
    }
  }
  return true;
}

}  // namespace

// -------------------------------------------------------------------
// Definition analysis
// -------------------------------------------------------------------

void EnumAnalyzer::analyzeEnumDefinition(sun::ast::EnumDefinitionAST& enumDef) {
  if (ctx_.expressionFacts().get(enumDef)) {
    return;
  }
  ctx_.registerDeclarationDefinitionScope(
      ctx_.declarationRegistry().getDeclarationId(enumDef),
      &ctx_.currentScope());
  validateEnumDeclaration(enumDef);

  // Generic enums register as templates only; payload annotations are
  // resolved per instantiation with the type arguments bound
  if (enumDef.isGeneric()) {
    ctx_.currentScope().registerTypeDeclaration(
        enumDef.getName(), ctx_.declarationRegistry().getDeclarationId(enumDef),
        "enum", enumDef.getLocation());

    ctx_.expressionFacts().setExpressionType(enumDef, Types::Void());
    return;
  }

  // Create the enum type
  auto enumType = ctx_.types()->getEnum(
      ctx_.declarationRegistry().getDeclarationId(enumDef),
      ctx_.declarationNames().name(enumDef));
  enumType->setBaseName(enumDef.getName());
  enumType->setUnderlyingType(
      Types::fromString(enumDef.getUnderlyingTypeName()));
  enumType->setVisibility(enumDef.getVisibility());
  enumType->setQualifiedName(ctx_.declarationNames().name(enumDef));

  // Add variants to the enum type (idempotent: declaration collection
  // already registered them)
  for (const auto& variant : enumDef.getVariants()) {
    enumType->addVariant(
        variant.name, variant.value,
        ctx_.declarationRegistry().getDeclarationId(variant.declaration));
  }

  resolveEnumPayloads(enumDef, enumType);

  ctx_.expressionFacts().setExpressionType(enumDef, Types::Void());
  sema_.declarations().prepareEnumDeclaration(enumType);
}

void EnumAnalyzer::validateEnumDeclaration(
    const sun::ast::EnumDefinitionAST& enumDef) {
  ctx_.currentScope().registerTypeDeclaration(
      enumDef.getName(), ctx_.declarationRegistry().getDeclarationId(enumDef),
      "enum", enumDef.getLocation());

  // Validate enum name
  validateNotReserved(enumDef.getName(), "Enum name", enumDef.getLocation());

  if (!enumDef.getUnderlyingType().empty() && enumDef.hasAnyPayload()) {
    logAndThrowError("An enum with an underlying type must not have payloads",
                     enumDef.getLocation());
  }

  // Validate variant names and check for duplicates
  std::set<int64_t> seenValues;
  std::set<std::string> seenVariants;
  for (const auto& variant : enumDef.getVariants()) {
    ctx_.registerDeclarationDefinitionScope(
        ctx_.declarationRegistry().getDeclarationId(variant.declaration),
        &ctx_.currentScope());
    validateNotReserved(variant.name, "Enum variant name", variant.location);
    if (seenVariants.count(variant.name)) {
      logAndThrowError("Duplicate enum variant '" + variant.name +
                           "' in enum '" + enumDef.getName() + "'",
                       variant.location);
    }
    seenVariants.insert(variant.name);
    if (!seenValues.insert(variant.value).second) {
      logAndThrowError("Duplicate enum value " + enumDef.getValueText(variant),
                       variant.location);
    }
    if (variant.hasExplicitValue && enumDef.hasAnyPayload()) {
      logAndThrowError("Explicit enum values require an enum without payloads",
                       variant.location);
    }
  }
}

void EnumAnalyzer::resolveEnumPayloads(
    const sun::ast::EnumDefinitionAST& enumDef,
    const std::shared_ptr<sun::types::EnumType>& enumType) {
  // Nominal types are registered before collection. Pending payload constants
  // are resolved before this declaration is completed.
  for (const auto& variant : enumDef.getVariants()) {
    if (!variant.hasPayload()) {
      continue;
    }
    std::vector<TypePtr> payloadTypes;
    for (const auto& annot : variant.payloadTypes) {
      auto payloadType = resolver_.typeAnnotationToType(annot);
      type_analysis::validateEnumPayloadType(payloadType, *enumType,
                                             variant.name, variant.location);
      payloadTypes.push_back(std::move(payloadType));
    }
    enumType->setVariantPayloadTypes(variant.name, std::move(payloadTypes));
  }
}

// -------------------------------------------------------------------
// Variant construction: EnumName.Variant(args...)
// -------------------------------------------------------------------

// The dotted spelling of an enum name as written at a use site: "E" for a
// bare name, "a.b.E" for one reached through its module path. Empty when the
// expression is not a chain of identifiers, or when its head names a local
// variable (which shadows any enum of the same name).
std::string EnumAnalyzer::enumPathOf(const ExprAST& object) {
  if (auto* variable =
          dynamic_cast<const sun::ast::VariableReferenceAST*>(&object)) {
    if (ctx_.lookupVariable(variable->getName())) {
      return "";
    }
    return variable->getName();
  }
  if (auto* member = dynamic_cast<const MemberAccessAST*>(&object)) {
    std::string prefix = enumPathOf(*member->getObject());
    if (!prefix.empty()) {
      return prefix + "." + member->getMemberName();
    }
  }
  return "";
}

// Intercepts calls whose callee is `EnumName.Variant` for concrete and
// generic enums, with the enum named bare or through its module path.
// Returns true if the call was an enum construction (analyzed here); false
// lets analyzeCall continue with normal call handling.
bool EnumAnalyzer::tryAnalyzeEnumConstruction(CallExprAST& callExpr,
                                              TypePtr expectedType) {
  if (callExpr.getCallee()->getType() != sun::ast::ASTNodeType::MEMBER_ACCESS) {
    return false;
  }
  auto& memberAccess = static_cast<MemberAccessAST&>(
      const_cast<ExprAST&>(*callExpr.getCallee()));
  std::string enumName = enumPathOf(*memberAccess.getObject());
  if (enumName.empty()) {
    return false;
  }
  if (auto enumType = ctx_.lookupEnum(enumName)) {
    ctx_.expressionFacts().setExpressionType(*memberAccess.getObject(),
                                             enumType);
    analyzeEnumVariantConstruction(callExpr, memberAccess, enumType);
    return true;
  }
  if (const auto genericEnum = ctx_.lookupGenericEnum(enumName)) {
    analyzeGenericEnumConstruction(callExpr, memberAccess, enumName,
                                   genericEnum, expectedType);
    return true;
  }
  return false;
}

void EnumAnalyzer::analyzeEnumVariantConstruction(
    CallExprAST& callExpr, MemberAccessAST& memberAccess,
    const std::shared_ptr<EnumType>& enumType) {
  const std::string& variantName = memberAccess.getMemberName();
  const auto* variant = enumType->getVariant(variantName);
  if (!variant) {
    logAndThrowError("Unknown variant '" + variantName + "' in enum '" +
                         enumType->getDisplayName() + "'",
                     memberAccess.getLocation());
  }
  if (!variant->hasPayload()) {
    logAndThrowError(
        "Variant '" + variantName + "' of enum '" + enumType->getDisplayName() +
            "' carries no payload; write '" + enumType->getBaseName() + "." +
            variantName + "' without arguments",
        callExpr.getLocation());
  }

  const auto& args = callExpr.getArgs();
  if (args.size() != variant->payloadTypes.size()) {
    logAndThrowError(
        "Variant '" + variantName + "' of enum '" + enumType->getDisplayName() +
            "' expects " + std::to_string(variant->payloadTypes.size()) +
            " payload value(s), got " + std::to_string(args.size()),
        callExpr.getLocation());
  }

  for (size_t i = 0; i < args.size(); ++i) {
    const TypePtr& payloadType = variant->payloadTypes[i];
    sema_.analyzeExpr(const_cast<ExprAST&>(*args[i]), payloadType);
    TypePtr argType = ctx_.expressionFacts().get(*(args[i]));
    // A `ref X` payload borrows, so it accepts an X the same way a `ref X`
    // parameter does: the variant stores the argument's address.
    if (argType && payloadType && payloadType->isReference() &&
        !argType->isReference() && unwrapRef(payloadType)->equals(*argType)) {
      continue;
    }
    if (argType && !isAssignableTo(argType, payloadType)) {
      if (!sema_.expressions().coerceIntegerLiteral(
              const_cast<ExprAST*>(args[i].get()), payloadType,
              /*throwOnFail=*/false)) {
        logAndThrowError("Payload value " + std::to_string(i + 1) + " of '" +
                             enumType->getBaseName() + "." + variantName +
                             "' has type '" + argType->toDisplayString() +
                             "', expected '" + payloadType->toDisplayString() +
                             "'",
                         args[i]->getLocation());
      }
    }
  }
  // A `ref X` payload borrows its argument, an owning payload moves it
  sema_.expressions().checkArgumentPlaces(
      args, variant->payloadTypes, enumType->getBaseName() + "." + variantName,
      callExpr.getLocation());

  ctx_.expressionFacts().setExpressionType(memberAccess, enumType);
  ctx_.expressionFacts().setExpressionType(callExpr, enumType);
  sema_.analysisResult().recordEnum(callExpr, enumType, *variant);
}

void EnumAnalyzer::analyzeGenericEnumConstruction(
    CallExprAST& callExpr, MemberAccessAST& memberAccess,
    const std::string& genericName, DeclarationId templateDeclaration,
    TypePtr expectedType) {
  const auto* templateSyntax =
      ctx_.programInterface().getDeclarationSyntax<sun::ast::EnumDefinitionAST>(
          templateDeclaration);
  if (!templateSyntax) {
    logAndThrowError("Generic enum has no declaration");
  }
  const std::string& variantName = memberAccess.getMemberName();
  const sun::ast::EnumVariantDecl* variant =
      templateSyntax->getVariant(variantName);
  if (!variant) {
    logAndThrowError(
        "Unknown variant '" + variantName + "' in enum '" + genericName + "'",
        memberAccess.getLocation());
  }
  if (!variant->hasPayload()) {
    logAndThrowError("Variant '" + variantName + "' of enum '" + genericName +
                         "' carries no payload; write '" + genericName + "." +
                         variantName + "' without arguments",
                     callExpr.getLocation());
  }

  const auto& args = callExpr.getArgs();
  if (args.size() != variant->payloadTypes.size()) {
    logAndThrowError(
        "Variant '" + variantName + "' of enum '" + genericName + "' expects " +
            std::to_string(variant->payloadTypes.size()) +
            " payload value(s), got " + std::to_string(args.size()),
        callExpr.getLocation());
  }

  // A contextual specialization fixes every payload type. Analyze its values
  // in that context, including literal byte views and numeric literals.
  if (auto expected =
          std::dynamic_pointer_cast<EnumType>(unwrapRef(expectedType));
      expected && expected->sourceDeclaration(ctx_.declarationRegistry()) ==
                      templateDeclaration) {
    ctx_.expressionFacts().setExpressionType(*memberAccess.getObject(),
                                             expected);
    analyzeEnumVariantConstruction(callExpr, memberAccess, expected);
    return;
  }

  // Analyze arguments to learn their types for unification
  for (const auto& arg : args) {
    sema_.analyzeExpr(const_cast<ExprAST&>(*arg));
  }

  std::map<std::string, TypePtr> bindings;
  for (size_t i = 0; i < args.size(); ++i) {
    std::string conflictParam;
    if (!unifyPayloadTypeParam(
            variant->payloadTypes[i], ctx_.expressionFacts().get(*(args[i])),
            sun::ast::typeParameterNames(templateSyntax->getTypeParameters()),
            bindings, conflictParam)) {
      logAndThrowError("Conflicting types inferred for type parameter '" +
                           conflictParam + "' of '" + genericName + "." +
                           variantName + "'",
                       callExpr.getLocation());
    }
  }

  std::vector<TypePtr> typeArgs;
  for (const auto& parameter : templateSyntax->getTypeParameters()) {
    const std::string& param = parameter.name;
    auto it = bindings.find(param);
    if (it != bindings.end()) {
      typeArgs.push_back(it->second);
      continue;
    }
    logAndThrowError("Cannot infer type argument '" + param + "' for '" +
                         genericName + "." + variantName +
                         "'; add a type annotation to the target",
                     callExpr.getLocation());
  }

  auto specialized =
      specializer_.instantiateGenericEnum(sema_, templateDeclaration, typeArgs);
  if (!specialized) {
    logAndThrowError("Failed to instantiate generic enum '" + genericName + "'",
                     callExpr.getLocation());
  }
  ctx_.expressionFacts().setExpressionType(*memberAccess.getObject(),
                                           specialized);
  analyzeEnumVariantConstruction(callExpr, memberAccess, specialized);
}

// -------------------------------------------------------------------
// Generic enum unit variants: Option.None (type args from expected type)
// -------------------------------------------------------------------

// Returns true if the member access was a generic-enum unit variant handled
// here (resolved type set); false lets the MEMBER_ACCESS case continue.
bool EnumAnalyzer::tryAnalyzeGenericEnumUnitVariant(
    MemberAccessAST& memberAccess, TypePtr expectedType) {
  std::string name = enumPathOf(*memberAccess.getObject());
  if (name.empty()) {
    return false;
  }
  const auto genericEnum = ctx_.lookupGenericEnum(name);
  if (!genericEnum) {
    return false;
  }

  TypePtr expected = expectedType ? unwrapRef(expectedType) : nullptr;
  EnumType* expectedEnum = nullptr;
  if (expected && expected->isEnum()) {
    auto* et = static_cast<EnumType*>(expected.get());
    if (et->sourceDeclaration(ctx_.declarationRegistry()) == genericEnum) {
      expectedEnum = et;
    }
  }
  if (!expectedEnum) {
    logAndThrowError("Cannot infer type arguments for '" + name + "." +
                         memberAccess.getMemberName() +
                         "'; add a type annotation to the target",
                     memberAccess.getLocation());
  }
  const auto* variant = expectedEnum->getVariant(memberAccess.getMemberName());
  if (!variant) {
    logAndThrowError("Unknown variant '" + memberAccess.getMemberName() +
                         "' in enum '" + name + "'",
                     memberAccess.getLocation());
  }
  if (variant->hasPayload()) {
    logAndThrowError("Variant '" + memberAccess.getMemberName() +
                         "' of enum '" + name +
                         "' carries a payload; construct it with '" + name +
                         "." + memberAccess.getMemberName() + "(...)'",
                     memberAccess.getLocation());
  }
  ctx_.expressionFacts().setExpressionType(*memberAccess.getObject(), expected);
  ctx_.expressionFacts().setExpressionType(memberAccess, expected);
  sema_.analysisResult().recordEnumValue(memberAccess, expected,
                                         variant->value);
  return true;
}

// -------------------------------------------------------------------
// Match analysis: variant patterns, payload bindings, exhaustiveness
// -------------------------------------------------------------------

void EnumAnalyzer::analyzeEnumMatch(sun::ast::MatchExprAST& matchExpr,
                                    const std::shared_ptr<EnumType>& enumType,
                                    TypePtr expectedType) {
  std::set<int64_t> coveredTags;
  bool sawWildcard = false;

  for (auto& arm : matchExpr.getArmsMutable()) {
    if (arm.isWildcard) {
      if (sawWildcard) {
        logWarning("Duplicate wildcard arm in match is unreachable",
                   matchExpr.getLocation());
      }
      sawWildcard = true;
      sema_.analyzeExpr(const_cast<ExprAST&>(*arm.body), expectedType);
      continue;
    }
    if (sawWildcard) {
      logWarning(
          "Match arm after wildcard '_' is unreachable",
          arm.pattern ? arm.pattern->getLocation() : matchExpr.getLocation());
    }

    if (arm.bindingType) {
      if (!arm.bindingType->isReference()) {
        logAndThrowError("Typed match bindings must use ref or const ref",
                         arm.pattern->getLocation());
      }
      auto bindingType = resolver_.typeAnnotationToType(*arm.bindingType);
      auto target = unwrapRef(bindingType);
      if (!target->isClass() && !target->isInterface()) {
        logAndThrowError("Typed match bindings require a class or interface",
                         arm.pattern->getLocation());
      }
      auto disc = ctx_.expressionFacts().get(*(matchExpr.getDiscriminant()));
      bool mutableBinding =
          static_cast<sun::types::ReferenceType*>(bindingType.get())
              ->isMutable();
      if (mutableBinding && disc->isReference() &&
          !static_cast<sun::types::ReferenceType*>(disc.get())->isMutable()) {
        logAndThrowError(
            "Cannot bind a mutable reference through a const match "
            "discriminant",
            arm.pattern->getLocation());
      }
      sema_.expressions().checkMethodReceiver(
          *matchExpr.getDiscriminant(), "typed match binding", !mutableBinding,
          false, arm.pattern->getLocation());
      ctx_.expressionFacts().matchedTags(*arm.body).clear();
      bool reachable = false;
      for (const auto& variant : enumType->getVariants()) {
        if (variant.payloadTypes.size() != 1) {
          continue;
        }
        auto payload = variant.payloadTypes.front();
        auto source = unwrapRef(payload);
        bool matches = source->equals(*target);
        if (target->isInterface() && source->isClass()) {
          matches =
              static_cast<sun::types::ClassType*>(source.get())
                  ->implementsInterface(
                      *static_cast<sun::types::InterfaceType*>(target.get()));
        }
        if (target->isInterface() && source->isInterface()) {
          matches =
              static_cast<sun::types::InterfaceType*>(source.get())
                  ->extendsInterface(
                      *static_cast<sun::types::InterfaceType*>(target.get()));
        }
        if (!matches) {
          continue;
        }
        if (mutableBinding && payload->isReference() &&
            !static_cast<sun::types::ReferenceType*>(payload.get())
                 ->isMutable()) {
          logAndThrowError("Cannot bind a mutable reference to a const payload",
                           arm.pattern->getLocation());
        }
        ctx_.expressionFacts().matchedTags(*arm.body).push_back(variant.value);
        reachable |= coveredTags.insert(variant.value).second;
      }
      const auto* functionScope = ctx_.currentFunctionScope();
      const bool optionalPattern =
          functionScope && functionScope->isGenericSpecialization;
      if (ctx_.expressionFacts().matchedTags(*arm.body).empty() &&
          !optionalPattern) {
        logAndThrowError("Typed match pattern matches no variant payloads: '" +
                             bindingType->toDisplayString() + "'",
                         arm.pattern->getLocation());
      }
      if (!reachable &&
          !ctx_.expressionFacts().matchedTags(*arm.body).empty()) {
        logWarning("Typed match arm is unreachable",
                   arm.pattern->getLocation());
      }
      ctx_.expressionFacts().setExpressionType(*(arm.pattern), enumType);
      auto& binding = arm.bindings.front();

      for (const auto& binding : arm.bindings) {
        if (!binding.isWildcard) {
          sema_.declarations().prepareBinding(
              ctx_.declarationRegistry().getDeclarationId(binding.declaration),
              bindingType);
        }
      }
      sema_.analysisResult().recordTypedPattern(arm, enumType, bindingType);
      ctx_.createAndEnterScope();
      if (!binding.isWildcard) {
        ctx_.declareVariable(
            binding.name, bindingType, false, false,
            ctx_.declarationRegistry().getDeclarationId(binding.declaration));
      }
      sema_.analyzeExpr(*arm.body, expectedType);
      ctx_.exitScope();
      continue;
    }

    // Patterns on enum discriminants must be variant paths: Enum.Variant or
    // Enum.Variant(bindings). Resolve structurally - the last path segment
    // names the variant.
    if (arm.pattern->getType() != sun::ast::ASTNodeType::MEMBER_ACCESS) {
      logAndThrowError("Match on enum '" + enumType->getDisplayName() +
                           "' requires variant patterns (e.g. '" +
                           enumType->getBaseName() + ".Variant') or '_'",
                       arm.pattern->getLocation());
    }
    auto& patternAccess = static_cast<MemberAccessAST&>(*arm.pattern);
    const std::string& variantName = patternAccess.getMemberName();

    // The object must name this same enum type, bare or through its module
    // path. For specializations the pattern names the generic (Option.Some
    // on an Option<i32> discriminant, or optlib.Option.Some).
    TypePtr objectType;
    std::string enumName = enumPathOf(*patternAccess.getObject());
    if (!enumName.empty()) {
      objectType = ctx_.lookupEnum(enumName);
      if (!objectType) {
        const auto genericEnum = ctx_.lookupGenericEnum(enumName);
        if (genericEnum) {
          if (genericEnum !=
              enumType->sourceDeclaration(ctx_.declarationRegistry())) {
            logAndThrowError("Pattern does not match discriminant enum '" +
                                 enumType->getDisplayName() + "'",
                             arm.pattern->getLocation());
          }
          objectType = enumType;
        }
      }
    }
    if (!objectType) {
      sema_.analyzeExpr(const_cast<ExprAST&>(*patternAccess.getObject()));
      objectType = requireResolvedType(ctx_.expressionFacts(),
                                       *patternAccess.getObject());
    }
    if (!objectType || !objectType->isEnum() ||
        !objectType->equals(*enumType)) {
      logAndThrowError("Pattern does not match discriminant enum '" +
                           enumType->getDisplayName() + "'",
                       arm.pattern->getLocation());
    }
    const auto* variant = enumType->getVariant(variantName);
    if (!variant) {
      logAndThrowError("Unknown variant '" + variantName + "' in enum '" +
                           enumType->getDisplayName() + "'",
                       arm.pattern->getLocation());
    }

    // Payload arity: bindings must match the variant's payload count
    if (variant->hasPayload()) {
      if (!arm.hasPayloadParens) {
        logAndThrowError("Variant '" + variantName + "' carries " +
                             std::to_string(variant->payloadTypes.size()) +
                             " payload value(s); bind them with '" +
                             enumType->getBaseName() + "." + variantName +
                             "(...)' or '_'",
                         arm.pattern->getLocation());
      }
      if (arm.bindings.size() != variant->payloadTypes.size()) {
        logAndThrowError("Variant '" + variantName + "' has " +
                             std::to_string(variant->payloadTypes.size()) +
                             " payload value(s), but pattern binds " +
                             std::to_string(arm.bindings.size()),
                         arm.pattern->getLocation());
      }
    } else if (arm.hasPayloadParens) {
      logAndThrowError("Variant '" + variantName +
                           "' carries no payload; remove the parentheses",
                       arm.pattern->getLocation());
    }

    if (coveredTags.count(variant->value)) {
      logWarning(
          "Unreachable arm: variant '" + variantName + "' is already matched",
          arm.pattern->getLocation());
    }
    coveredTags.insert(variant->value);
    ctx_.expressionFacts().setVariantTag(*arm.body, variant->value);

    // Set resolved types on the pattern nodes so codegen and tooling see a
    // consistent tree (they are not analyzed via analyzeExpr).
    ctx_.expressionFacts().setExpressionType(patternAccess, enumType);
    if (!enumType->hasPayload()) {
      sema_.analysisResult().recordEnumValue(patternAccess, enumType,
                                             variant->value);
    }
    ctx_.expressionFacts().setExpressionType(*patternAccess.getObject(),
                                             enumType);

    // Bindings live in a per-arm scope
    ctx_.createAndEnterScope();
    for (size_t i = 0; i < arm.bindings.size(); ++i) {
      auto& binding = arm.bindings[i];
      if (!binding.isWildcard) {
        // Registered by plain name, like catch-clause bindings
        ctx_.declareVariable(
            binding.name, variant->payloadTypes[i], false, false,
            ctx_.declarationRegistry().getDeclarationId(binding.declaration));
      }
    }
    if (enumType->hasPayload()) {
      for (size_t index = 0; index < arm.bindings.size(); ++index) {
        const auto& binding = arm.bindings[index];
        if (!binding.isWildcard) {
          sema_.declarations().prepareBinding(
              ctx_.declarationRegistry().getDeclarationId(binding.declaration),
              variant->payloadTypes[index]);
        }
      }
      sema_.analysisResult().recordEnumPattern(arm, enumType, *variant);
    }
    sema_.analyzeExpr(const_cast<ExprAST&>(*arm.body), expectedType);
    ctx_.exitScope();
  }

  // Exhaustiveness: every variant covered, or a wildcard present
  if (!sawWildcard) {
    std::string missing;
    for (const auto& v : enumType->getVariants()) {
      if (!coveredTags.count(v.value)) {
        if (!missing.empty()) {
          missing += ", ";
        }
        missing += v.name;
      }
    }
    if (!missing.empty()) {
      logAndThrowError("Match on enum '" + enumType->getDisplayName() +
                           "' is not exhaustive; missing variants: " + missing,
                       matchExpr.getLocation());
    }
  } else if (coveredTags.size() == enumType->getNumVariants()) {
    logWarning("Wildcard '_' is unreachable: all variants of '" +
                   enumType->getDisplayName() + "' are already matched",
               matchExpr.getLocation());
  }
}

}  // namespace sun::semantic_analysis
