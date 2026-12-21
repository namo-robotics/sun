/** Validates declared names, signatures, and lifetime annotations. */
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/expr_ast.h"
#include "ast/function_ast.h"
#include "ast/lambda_ast.h"
#include "ast/prototype_ast.h"
#include "ast/type_annotation.h"
#include "semantic_analysis/capture.h"
#include "semantic_analysis/declaration_analysis/declaration_analyzer.h"
#include "semantic_analysis/declaration_analysis/declaration_rules.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_context.h"
#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "semantic_analysis/type_analysis/type_traits.h"
#include "support/config.h"
#include "support/error.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_parameter_type.h"

using sun::types::TypePtr;
using sun::types::Types;

using sun::ast::ExprAST;
using sun::ast::FunctionAST;
using sun::ast::PrototypeAST;
using sun::support::logAndThrowError;
using sun::support::SourceLocation;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

// -------------------------------------------------------------------
// Signature validation
// -------------------------------------------------------------------

std::vector<TypePtr> DeclarationAnalyzer::validateAndResolveParamTypes(
    PrototypeAST& proto, std::optional<SourceLocation> loc,
    bool allowByValueObjects) {
  // Validate parameter names
  for (const auto& argName : proto.getArgNames()) {
    validateNotReserved(argName, "Parameter name", loc);
  }

  // Resolve parameter types
  std::vector<TypePtr> paramTypes;
  for (auto& [argName, argType] : proto.getMutableArgs()) {
    TypePtr paramType = sema_.typeResolver().typeAnnotationToType(argType);

    /**
     * Check for compound types being passed by value
     */
    if constexpr (sun::support::Config::REQUIRE_REF_FOR_COMPOUND_PARAMS) {
      // C externs are exempt: passing a struct by value is what the C ABI
      // specifies, so it is the callee's signature rather than a Sun choice.
      if (!allowByValueObjects && paramType && paramType->isCompound()) {
        // Error: compound types must be passed by reference
        logAndThrowError("Parameter '" + argName + "' has compound type '" +
                             paramType->toDisplayString() +
                             "' which cannot be passed by value. Use 'ref " +
                             paramType->toDisplayString() + "' instead.",
                         loc);
      }
    }
    // When REQUIRE_REF_FOR_COMPOUND_PARAMS is false, compound types are
    // passed by value with move semantics - no ref wrapping needed.

    paramTypes.push_back(paramType);
  }

  return paramTypes;
}

FunctionInfo DeclarationAnalyzer::getFunctionInfo(FunctionAST& func) {
  SemanticContext::SourceFileGuard sourceFile(ctx_, func.getSourceFileId());
  PrototypeAST& proto = const_cast<PrototypeAST&>(func.getProto());

  const auto& prototypes = ctx_.state().prototypes;
  const auto& signature = prototypes.get(proto);
  if (!signature.definitionScope) {
    logAndThrowError("Internal error: function definition scope was not registered",
                     func.getLocation());
  }
  SemanticContext::ScopeSwitchGuard definitionScope(ctx_,
                                                   signature.definitionScope);

  // Only declared generic parameters may remain unresolved in a signature.
  if (!proto.getTypeParameters().empty()) {
    std::vector<TypePtr> parameters;
    for (size_t i = 0; i < proto.getTypeParameters().size(); ++i) {
      parameters.push_back(sun::semantic_analysis::makeTypeParameter(
          proto.getTypeParameters()[i], ctx_.state().declarationRegistry,
          ctx_.declarationRegistry()
              .getDeclarationIdentity(proto)
              .typeParameters.at(i)));
    }
    ctx_.enterTypeParamScope(proto.getTypeParameterNames(), parameters);
  }

  // Validate function name (if named function, not lambda)
  if (!proto.getName().empty()) {
    validateNotReserved(proto.getName(), "Function name", func.getLocation());
  }

  std::vector<sun::semantic_analysis::Capture> captures;

  // Validate and resolve parameter types. Only C externs may take objects by
  // value; see validateAndResolveParamTypes.
  std::vector<TypePtr> paramTypes = validateAndResolveParamTypes(
      proto, func.getLocation(), /*allowByValueObjects=*/func.isCExtern());

  // Resolve return type if specified; Void for constructors (no return type)
  TypePtr returnType = Types::Void();
  if (proto.hasReturnType()) {
    returnType =
        sema_.typeResolver().typeAnnotationToType(*proto.getReturnType());
    if (!returnType) {
      logAndThrowError("Failed to resolve return type for function '" +
                           proto.getName() + "'",
                       func.getLocation());
    }
  }

  assert(ctx_.expressionFacts().hasName(proto) &&
         "Function declaration must be named first");
  const auto& qualifiedName = ctx_.expressionFacts().name(proto);

  FunctionInfo info;
  info.returnType = returnType;
  info.paramTypes = std::move(paramTypes);
  info.captures = std::move(captures);
  info.qualifiedName = qualifiedName;
  info.declarationId = ctx_.declarationRegistry().getDeclarationId(proto);
  info.canThrow = proto.canThrow();
  info.isCVariadic = proto.isCVariadic();
  info.isCExtern = func.isCExtern();
  info.isForwardDeclaration =
      func.isExtern() && !func.isCExtern() && !func.isPrecompiled();
  info.visibility = func.getVisibility();
  return info;
}

void DeclarationAnalyzer::applyFunctionInfoToProto(PrototypeAST& proto,
                                                   const FunctionInfo& info) {
  ctx_.expressionFacts().setName(proto, info.qualifiedName);
  ctx_.state().prototypes.get(proto).setCaptures(info.captures);
  ctx_.state().prototypes.get(proto).setResolvedParamTypes(info.paramTypes);
  ctx_.state().prototypes.get(proto).setResolvedReturnType(info.returnType);
}

void DeclarationAnalyzer::checkAnnotationLifetimes(
    const sun::ast::TypeAnnotation& annot, const SourceLocation& location) {
  auto checkName = [&](const std::string& name) {
    if (name == "_") {
      return;
    }
    if (name == "this") {
      if (!ctx_.allowsThisLifetime()) {
        logAndThrowError(
            "the 'this lifetime is only usable inside class and interface "
            "members - it names the receiver's lifetime",
            location);
      }
      return;
    }
    if (std::find(ctx_.activeLifetimeNames().begin(),
                  ctx_.activeLifetimeNames().end(),
                  name) == ctx_.activeLifetimeNames().end()) {
      logAndThrowError("use of undeclared lifetime '" + name +
                           ". Declare it on a function (function f<'" + name +
                           ">) or lambda literal (<'" + name +
                           ">(...) => ...), or on the class (class C<'" + name +
                           ">)",
                       location);
    }
  };
  if (!annot.lifetimeName.empty()) {
    checkName(annot.lifetimeName);
  }
  for (const auto& name : annot.lifetimeArguments) {
    checkName(name);
  }
  if (annot.elementType) {
    checkAnnotationLifetimes(*annot.elementType, location);
  }
  for (const auto& param : annot.paramTypes) {
    checkAnnotationLifetimes(*param, location);
  }
  if (annot.returnType) {
    checkAnnotationLifetimes(*annot.returnType, location);
  }
  for (const auto& typeArg : annot.typeArguments) {
    checkAnnotationLifetimes(*typeArg, location);
  }
}

void DeclarationAnalyzer::checkSignatureLifetimes(
    const PrototypeAST& proto, const SourceLocation& location) {
  rejectDuplicateLifetimes(proto.getLifetimeParameters(), "");
  for (const auto& lp : proto.getLifetimeParameters()) {
    if (std::find(ctx_.activeLifetimeNames().begin(),
                  ctx_.activeLifetimeNames().end(),
                  lp.name) != ctx_.activeLifetimeNames().end()) {
      logAndThrowError("lifetime '" + lp.name +
                           " is already declared by an enclosing declaration",
                       lp.span);
    }
  }
  SemanticContext::LifetimeScopeGuard lifetimes(ctx_);
  for (const auto& lp : proto.getLifetimeParameters()) {
    ctx_.declareLifetime(lp.name);
  }
  for (const auto& [argName, argType] : proto.getArgs()) {
    checkAnnotationLifetimes(argType, location);
  }
  if (proto.hasReturnType()) {
    checkAnnotationLifetimes(*proto.getReturnType(), location);
  }
}

FunctionInfo DeclarationAnalyzer::getLambdaInfo(sun::ast::LambdaAST& lambda) {
  PrototypeAST& proto = const_cast<PrototypeAST&>(lambda.getProto());

  // Build captures using current scope information
  std::vector<sun::semantic_analysis::Capture> captures = buildCaptures(lambda);

  // Validate and resolve parameter types
  std::vector<TypePtr> paramTypes = validateAndResolveParamTypes(proto);

  // Resolve return type (Sun requires return type annotations on lambdas,
  // parser enforces this, but check defensively)
  TypePtr returnType = Types::Void();
  if (proto.hasReturnType()) {
    returnType =
        sema_.typeResolver().typeAnnotationToType(*proto.getReturnType());
    if (!returnType) {
      logAndThrowError("Failed to resolve return type for lambda",
                       lambda.getLocation());
    }
  }

  return {returnType, paramTypes, captures};
}

void DeclarationAnalyzer::validateTypeParameter(const TypePtr& type,
                                                const ExprAST& node) {
  if (!type || !type->isTypeParameter()) {
    return;
  }

  auto* typeParam =
      static_cast<const sun::types::TypeParameterType*>(type.get());

  // Type traits (_Integer, _Float, etc.) are not scope-bound type parameters
  if (sun::semantic_analysis::type_analysis::isTypeTrait(
          typeParam->getName())) {
    return;
  }

  TypePtr found = ctx_.findTypeParameter(typeParam->getName());
  if (!found) {
    const SourceLocation& loc = node.getLocation();
    std::string msg = "Unknown type parameter '" + typeParam->getName() +
                      "' at " + std::to_string(loc.line) + ":" +
                      std::to_string(loc.column) + " in '" + node.toString() +
                      "'. This is a bug in the compiler - please report it.";
    logAndThrowError(msg, loc);
  }
}

}  // namespace sun::semantic_analysis
