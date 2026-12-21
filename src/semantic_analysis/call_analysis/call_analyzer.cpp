#include "ast/array_literal_ast.h"
#include "ast/ast_common.h"
#include "ast/call_expr_ast.h"
#include "ast/expr_ast.h"
#include "ast/function_ast.h"
#include "ast/generic_call_ast.h"
#include "ast/member_access_ast.h"
#include "ast/number_expr_ast.h"
#include "ast/type_annotation.h"
#include "ast/variable_reference_ast.h"
#include "intrinsics/intrinsic.h"
#include "semantic_analysis/class_analysis/packed_layout.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/inference_result.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/type_analysis/builtin_methods.h"
#include "semantic_analysis/type_analysis/generic_type_arguments.h"
#include "semantic_analysis/type_analysis/type_checking.h"
#include "types/argument_compatibility.h"
#include "types/class_type.h"
#include "types/function_type.h"
#include "types/interface_type.h"
#include "types/lambda_type.h"
#include "types/module_type.h"
#include "types/pointer_types.h"
#include "types/type.h"
#include "types/type_cast.h"
// call_analyzer.cpp — Semantic analysis of calls. See call_analyzer.h.

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "codegen/intrinsics/intrinsics.h"
#include "semantic_analysis/call_analysis/argument_conversion.h"
#include "semantic_analysis/call_analysis/call_analyzer.h"
#include "semantic_analysis/generic_analysis/generic_type_arguments.h"
#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/symbol_names.h"
#include "semantic_analysis/type_analysis/type_inferer.h"
#include "semantic_analysis/type_analysis/type_rules.h"
#include "support/error.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

using sun::semantic_analysis::QualifiedName;
using sun::types::ClassMethod;
using sun::types::ClassType;
using sun::types::LambdaType;
using sun::types::TypePtr;
using sun::types::Types;

using sun::ast::ASTNodeType;
using sun::ast::CallExprAST;
using sun::ast::ExprAST;
using sun::ast::GenericCallAST;
using sun::ast::MemberAccessAST;
using sun::ast::VariableReferenceAST;
using sun::support::logAndThrowError;
using sun::support::SourceLocation;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
using sun::types::FunctionType;
using sun::types::Type;

using sun::semantic_analysis::type_analysis::tryCoerceIntegerLiteral;
using sun::types::formatTypeList;
using sun::types::isAssignableTo;
using sun::types::unwrapRef;

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/**
 * "\n  - trim()\n  - trim(ref HeapAllocator)" — the candidate list shown
 * after "No matching overload".
 */
std::string formatCandidates(
    const std::string& name,
    const std::vector<std::vector<TypePtr>>& candidates) {
  std::string out;
  for (const auto& params : candidates) {
    out += "\n  - " + name + "(" + formatTypeList(params) + ")";
  }
  return out;
}

/**
 * Precompute contextual types for each unsuffixed integer argument.
 */
std::vector<FunctionArgumentType> functionArgumentTypes(
    const ExpressionFacts& expressionFacts,
    const std::vector<std::unique_ptr<ExprAST>>& args) {
  std::vector<FunctionArgumentType> types(args.size());
  for (size_t i = 0; i < args.size(); ++i) {
    types[i].preferred = expressionFacts.get(*(args[i]));
    if (args[i]->getType() != ASTNodeType::NUMBER) {
      continue;
    }
    const auto& number = static_cast<const sun::ast::NumberExprAST&>(*args[i]);
    if (!number.isInteger() || number.hasSuffix()) {
      continue;
    }
    for (const auto& type : {Types::Int8(), Types::Int16(), Types::Int32(),
                             Types::Int64(), Types::UInt8(), Types::UInt16(),
                             Types::UInt32(), Types::UInt64(), Types::Bool()}) {
      if (sun::semantic_analysis::type_analysis::literalFitsInType(
              number.getMagnitude(), number.isNegative(), type->getKind())) {
        types[i].alternatives.push_back(type);
      }
    }
  }
  return types;
}

/**
 * What to call the callee in diagnostics: a plain call gives its function
 * name, a method call its member name.
 */
std::string calleeDisplayName(const CallExprAST& callExpr) {
  const ExprAST& callee = *callExpr.getCallee();
  if (callee.getType() == ASTNodeType::VARIABLE_REFERENCE) {
    return static_cast<const VariableReferenceAST&>(callee).getName();
  }
  if (callee.getType() == ASTNodeType::MEMBER_ACCESS) {
    return static_cast<const MemberAccessAST&>(callee).getMemberName();
  }
  return "<unknown>";
}

}  // namespace

// -------------------------------------------------------------------
// analyzeCall
// -------------------------------------------------------------------

/** Applies contextual integer literal types before deducing promoted operands.
 */
static void coercePromotedIntegerArguments(
    ExpressionFacts& expressionFacts, const GenericFunctionInfo& generic,
    const std::vector<std::unique_ptr<ExprAST>>& args) {
  if (args.size() != 2 || generic.params.size() != 2 || !generic.returnType) {
    return;
  }

  /** Finds a promotion query connecting this function's two operand types. */
  auto usesPromotion = [&](auto&& self,
                           const sun::ast::TypeAnnotation& annotation) -> bool {
    if (annotation.baseName == "_promoted_integer" &&
        annotation.typeArguments.size() == 2 &&
        annotation.typeArguments[0]->baseName ==
            generic.params[0].second.baseName &&
        annotation.typeArguments[1]->baseName ==
            generic.params[1].second.baseName) {
      return true;
    }
    for (const auto& argument : annotation.typeArguments) {
      if (self(self, *argument)) {
        return true;
      }
    }
    return false;
  };
  if (!usesPromotion(usesPromotion, *generic.returnType)) {
    return;
  }

  auto left = unwrapRef(expressionFacts.get(*(args[0])));
  auto right = unwrapRef(expressionFacts.get(*(args[1])));
  if (left->isIntegral()) {
    tryCoerceIntegerLiteral(expressionFacts, args[1].get(), left, false);
  }
  if (right->isIntegral()) {
    tryCoerceIntegerLiteral(expressionFacts, args[0].get(), right, false);
  }
}

void CallAnalyzer::analyzeCall(CallExprAST& callExpr, TypePtr expectedType,
                               bool receiverAlreadyAnalyzed) {
  if (sema_.phase() == SemanticAnalysisPhase::EvaluateConstants) {
    sema_.declarations().requireFunctionSignatures(
        callExpr.getCallee()->toString());
  }
  if (analyzeSpecialIntrinsicCall(callExpr) ||
      sema_.enums().tryAnalyzeEnumConstruction(callExpr, expectedType)) {
    return;
  }
  const auto argTypes = analyzeCallArguments(callExpr, expectedType);
  auto callee = resolveCallee(callExpr, argTypes, receiverAlreadyAnalyzed);
  const auto signature = resolveCallSignature(callExpr, callee, argTypes);
  const auto funcName = calleeDisplayName(callExpr);
  const bool calleeIsIntrinsic =
      callExpr.getCallee()->getType() == ASTNodeType::VARIABLE_REFERENCE &&
      sun::semantic_analysis::isIntrinsic(funcName);

  checkResolvedCallArguments(callExpr, callee, signature, funcName,
                             calleeIsIntrinsic);
  const auto callableType = ctx_.expressionFacts().get(*callExpr.getCallee());
  checkCallableSafety(callableType, funcName, callExpr.getLocation());
  checkThrowPropagation(callExpr, callee, funcName);
  if (signature.known) {
    validateArguments(ctx_.expressionFacts().arguments(callExpr.getArgs()),
                      signature.paramTypes,
                      callee.function && callee.function->isCVariadic, funcName,
                      callExpr.getLocation());
  }

  const auto resultType = resolveCallResult(callExpr, callee, callableType);
  recordCallResult(callExpr, callee, signature, callableType, resultType,
                   funcName, calleeIsIntrinsic);
}

void CallAnalyzer::checkResolvedCallArguments(CallExprAST& callExpr,
                                              const CalleeResolution& callee,
                                              const CallSignature& signature,
                                              const std::string& funcName,
                                              bool calleeIsIntrinsic) {
  const auto& args = callExpr.getArgs();
  const auto& paramTypes = signature.paramTypes;
  // Check argument count. A C-variadic callee fixes only its leading
  // parameters, so extra trailing arguments are allowed.
  bool calleeIsCVariadic = callee.function && callee.function->isCVariadic;
  bool badArgCount = calleeIsCVariadic ? args.size() < paramTypes.size()
                                       : args.size() != paramTypes.size();
  if (signature.known && !callee.takesPack && badArgCount) {
    logAndThrowError("Function '" + funcName + "' expects " +
                         (calleeIsCVariadic ? "at least " : "") +
                         std::to_string(paramTypes.size()) +
                         " arguments, got " + std::to_string(args.size()),
                     callExpr.getLocation());
  }

  checkPackedRefArguments(ctx_.expressionFacts(), args, paramTypes);
  if (signature.known) {
    sema_.expressions().checkArgumentPlaces(args, paramTypes, funcName,
                                            callExpr.getLocation());
  }

  // An overload chosen from the argument types already fits them; anything
  // else is checked argument by argument.
  if (!callee.function) {
    checkArgumentTypes(callExpr, paramTypes, funcName, calleeIsIntrinsic);
  }
}

void CallAnalyzer::checkCallableSafety(const TypePtr& callableType,
                                       const std::string& funcName,
                                       const SourceLocation& location) {
  bool requiresUnsafe = false;
  if (auto* fn =
          sun::types::tryGetType<sun::types::FunctionType>(callableType)) {
    requiresUnsafe = fn->requiresUnsafe();
  } else if (auto* fn = sun::types::tryGetType<LambdaType>(callableType)) {
    requiresUnsafe = fn->requiresUnsafe();
  }
  sema_.expressions().checkUnsafeCall(requiresUnsafe, funcName, location);
}

TypePtr CallAnalyzer::resolveCallResult(const CallExprAST& callExpr,
                                        const CalleeResolution& callee,
                                        const TypePtr& callableType) {
  // A borrow handed out by a method seen through an immutable receiver may
  // only be read through
  TypePtr resultType;
  if (callee.classType) {
    resultType = callee.classType;
  } else if (callableType && callableType->isCallable()) {
    resultType = requireInferredType(
        sun::semantic_analysis::type_analysis::TypeInferer::call(callableType),
        callExpr.getLocation(), "Cannot infer return type for call expression");
  } else if (callExpr.getCallee()->getType() == ASTNodeType::MEMBER_ACCESS) {
    resultType =
        requireResolvedType(ctx_.expressionFacts(), *callExpr.getCallee());
  } else {
    logAndThrowError("Cannot infer return type for call expression",
                     callExpr.getLocation());
  }
  if (callee.receiverImmutable) {
    resultType = resolver_.createConstView(resultType);
  }
  return resultType;
}

void CallAnalyzer::recordCallResult(CallExprAST& callExpr,
                                    const CalleeResolution& callee,
                                    const CallSignature& signature,
                                    const TypePtr& callableType,
                                    const TypePtr& resultType,
                                    const std::string& funcName,
                                    bool calleeIsIntrinsic) {
  ctx_.expressionFacts().setExpressionType(callExpr, resultType);
  if (calleeIsIntrinsic && sun::intrinsics::hasSemanticIntrinsic(
                               sun::intrinsics::getIntrinsic(funcName))) {
    sema_.builder().constructIntrinsic(callExpr, callableType);
  } else if (callee.classType) {
    sema_.builder().constructClass(callExpr, callExpr.getArgs(),
                                   callee.classType, signature.constructor);
  } else if (callee.function) {
    sema_.builder().constructValue(callExpr, callee.function->declarationId,
                                   resultType);
  } else if (callee.methodDeclaration) {
    sema_.builder().constructValue(callExpr, callee.methodDeclaration,
                                   resultType);
  } else if (callee.selectedDeclaration) {
    ctx_.expressionFacts().setTarget(callExpr, callee.selectedDeclaration);
    sema_.builder().constructValue(callExpr, callee.selectedDeclaration,
                                   resultType);
  } else if (callableType &&
             (sun::types::unwrapRef(callableType)->isFunction() ||
              sun::types::unwrapRef(callableType)->isLambda())) {
    sema_.builder().constructIndirectCall(callExpr, callableType);
  }
}

// The `args...` of a call, analyzed and typed. Arguments go first so that
// overload resolution has real types to match, which means an argument that
// needs a hint — an array literal, an overloaded bound method reference —
// has to get it from a provisional look at the callee before it is analyzed.
std::vector<TypePtr> CallAnalyzer::analyzeCallArguments(CallExprAST& callExpr,
                                                        TypePtr expectedType) {
  auto calleeASTType = callExpr.getCallee()->getType();
  // Get parameter types early for array literal type propagation
  std::vector<TypePtr> expectedParamTypes;
  if (calleeASTType == ASTNodeType::VARIABLE_REFERENCE) {
    const auto& varRef =
        static_cast<const VariableReferenceAST&>(*callExpr.getCallee());
    // Resolve the name through using imports
    QualifiedName resolved = ctx_.resolveNameWithUsings(varRef.getName());
    // Try to look up function parameters
    auto allFuncs = ctx_.getAllFunctions(resolved.baseName);
    if (!allFuncs.empty()) {
      // Use first overload's param types for type propagation
      expectedParamTypes = allFuncs[0].paramTypes;
    } else {
      // Check if this is a class constructor (use base name for lookup)
      auto classType = ctx_.lookupClass(resolved.baseName);
      if (classType) {
        // Get init method parameters
        if (auto* initMethod = classType->getMethod("init")) {
          expectedParamTypes = initMethod->paramTypes;
        }
      }
    }
  }

  const auto& args = callExpr.getArgs();

  // Analyze arguments before the callee. Passing the provisional parameter
  // type lets callable values select an overload and still supplies the
  // existing array-literal and bound-method hints.
  for (size_t i = 0; i < args.size(); ++i) {
    const auto& arg = args[i];
    TypePtr expected;
    if (i < expectedParamTypes.size()) {
      const auto& paramType = expectedParamTypes[i];
      if (arg->getType() == ASTNodeType::MEMBER_ACCESS ||
          arg->getType() == ASTNodeType::ARRAY_LITERAL ||
          (paramType && (paramType->isFunction() || paramType->isLambda()))) {
        expected = paramType;
      }
    }
    sema_.analyzeExpr(const_cast<ExprAST&>(*arg), expected);
  }

  // Expand any variadic pack (`f(args...)`) into concrete typed args before
  // overload resolution, so the types below reflect the real arguments.
  expandPackArguments(callExpr.getArgsMutable());

  return ctx_.expressionFacts().arguments(callExpr.getArgs());
}

CallAnalyzer::CalleeResolution CallAnalyzer::resolveCallee(
    CallExprAST& callExpr, const std::vector<TypePtr>& argTypes,
    bool receiverAlreadyAnalyzed) {
  ExprAST& callee = const_cast<ExprAST&>(*callExpr.getCallee());
  switch (callee.getType()) {
    case ASTNodeType::VARIABLE_REFERENCE:
      return resolveNamedCallee(
          callExpr, static_cast<VariableReferenceAST&>(callee), argTypes);
    case ASTNodeType::MEMBER_ACCESS:
      return resolveMemberCallee(callExpr,
                                 static_cast<MemberAccessAST&>(callee),
                                 argTypes, receiverAlreadyAnalyzed);
    default:
      // Not a simple variable reference or method call - analyze the callee
      // expression
      sema_.analyzeExpr(callee);
      if (callee.getType() == ASTNodeType::QUALIFIED_NAME &&
          ctx_.expressionFacts().target(callee) &&
          ctx_.state().declarationRegistry.getSourceKind(
              ctx_.expressionFacts().target(callee)) ==
              sun::semantic_analysis::DeclarationKind::Function) {
        ctx_.expressionFacts().setTarget(callExpr,
                                         ctx_.expressionFacts().target(callee));
      }
      return {};
  }
}

// For function calls by name, do overload resolution before analyzing the
// callee. This avoids errors for overloaded functions referenced by name.
CallAnalyzer::CalleeResolution CallAnalyzer::resolveNamedCallee(
    CallExprAST& callExpr, VariableReferenceAST& varRef,
    const std::vector<TypePtr>& argTypes) {
  CalleeResolution out;
  sema_.declarations().ensureGlobalAnalyzed(varRef.getName());
  if (ctx_.currentScope().lookupVariable(varRef.getName())) {
    sema_.analyzeExpr(varRef);
    return out;
  }
  // Resolve the name through using imports (e.g., Vec -> sun_Vec)
  QualifiedName resolved = ctx_.resolveNameWithUsings(varRef.getName());

  // Store the qualified name so codegen doesn't need to do name resolution
  ctx_.expressionFacts().setName(varRef, resolved);

  const auto& args = callExpr.getArgs();
  const auto lookupTypes = functionArgumentTypes(ctx_.expressionFacts(), args);
  out.function = ctx_.lookupFunction(resolved.baseName, lookupTypes,
                                     callExpr.getLocation());
  if (out.function) {
    for (size_t i = 0; i < out.function->paramTypes.size(); ++i) {
      sema_.expressions().coerceIntegerLiteral(args[i].get(),
                                               out.function->paramTypes[i]);
    }
    checkExternCallAllowed(*out.function, varRef.getName(),
                           callExpr.getLocation());
    ctx_.expressionFacts().setExpressionType(
        varRef,
        Types::Function(out.function->returnType, out.function->paramTypes,
                        out.function->canThrow));
    // Set qualified name from the resolved function (handles import scopes)
    if (!out.function->qualifiedName.empty()) {
      ctx_.expressionFacts().setName(varRef, out.function->qualifiedName);
      ctx_.expressionFacts().setTarget(varRef, out.function->declarationId);
      ctx_.expressionFacts().setTarget(callExpr, out.function->declarationId);
    }
    return out;
  }

  // A class constructor call, ClassName(args...): a stack-allocated instance
  out.classType = ctx_.lookupClass(resolved.baseName);
  if (out.classType) {
    ctx_.expressionFacts().setExpressionType(varRef, out.classType);
    return out;
  }

  // A generic function called without type arguments — `identity(42)`. The
  // arguments say what T is, so instantiate that specialization and let the
  // call resolve to it like any other named function.
  if (const GenericFunctionInfo* genericFunc =
          ctx_.lookupGenericFunction(resolved.baseName)) {
    coercePromotedIntegerArguments(ctx_.expressionFacts(), *genericFunc,
                                   callExpr.getArgs());
    GenericCallTarget target = resolveGenericCallTarget(
        *genericFunc, ctx_.expressionFacts().arguments(callExpr.getArgs()),
        /*writtenTypeArgs=*/{}, varRef.getName(), callExpr.getLocation());
    out.takesPack = target.takesPack;
    if (target.specialized) {
      out.function = target.specialized->asFunctionInfo();
      ctx_.expressionFacts().setName(varRef, target.specialized->qualifiedName);
      ctx_.expressionFacts().setTarget(varRef, out.function->declarationId);
      ctx_.expressionFacts().setTarget(callExpr, out.function->declarationId);
    }
    ctx_.expressionFacts().setExpressionType(varRef, target.calleeType);
    return out;
  }

  // Overloads exist under this name but none took these arguments: say
  // which ones there are.
  auto allOverloads = ctx_.getAllFunctions(resolved.baseName);
  if (!allOverloads.empty()) {
    std::string argTypesStr;
    for (size_t i = 0; i < argTypes.size(); ++i) {
      if (i > 0) {
        argTypesStr += ", ";
      }
      argTypesStr += argTypes[i] ? argTypes[i]->toDisplayString() : "unknown";
    }
    std::string overloadsStr;
    for (const auto& overload : allOverloads) {
      overloadsStr += "\n  - " + resolved.baseName + "(";
      for (size_t i = 0; i < overload.paramTypes.size(); ++i) {
        if (i > 0) {
          overloadsStr += ", ";
        }
        overloadsStr += overload.paramTypes[i]
                            ? overload.paramTypes[i]->toDisplayString()
                            : "unknown";
      }
      if (overload.isCVariadic) {
        overloadsStr += overload.paramTypes.empty() ? "..." : ", ...";
      }
      overloadsStr += ")";
    }
    logAndThrowError("No matching overload of '" + resolved.baseName +
                         "' for argument types (" + argTypesStr +
                         "). Available overloads:" + overloadsStr,
                     callExpr.getLocation());
  }

  // Not a function or class - analyze normally (a variable holding a
  // callable, or an unknown name)
  sema_.analyzeExpr(varRef);
  return out;
}

CallAnalyzer::CalleeResolution CallAnalyzer::resolveMemberCallee(
    CallExprAST& callExpr, MemberAccessAST& memberAccess,
    const std::vector<TypePtr>& argTypes, bool receiverAlreadyAnalyzed) {
  // Operator selection can supply a receiver already analyzed in source order.
  if (!receiverAlreadyAnalyzed) {
    sema_.analyzeExpr(const_cast<ExprAST&>(*memberAccess.getObject()));
  }

  // Get object type (unwrap references)
  TypePtr objectType = ctx_.expressionFacts().get(*(memberAccess.getObject()));
  if (!objectType) {
    objectType =
        requireResolvedType(ctx_.expressionFacts(), *memberAccess.getObject());
  }
  objectType = unwrapRef(objectType);

  if (objectType && objectType->isRawPointer()) {
    const auto pointee =
        static_cast<const sun::types::RawPointerType&>(*objectType)
            .getPointeeType();
    if (pointee && pointee->isClass()) {
      if (!ctx_.isInUnsafeBlock()) {
        logAndThrowError(
            "Dereferencing 'raw_ptr' can only be done in an unsafe block",
            memberAccess.getLocation());
      }
      return resolveMethodCallee(memberAccess, pointee, argTypes);
    }
  }
  if (objectType && objectType->isClass()) {
    return resolveMethodCallee(memberAccess, objectType, argTypes);
  }
  if (const FunctionInfo* modFunc =
          resolveModuleQualifiedCall(memberAccess, objectType, argTypes)) {
    // Module-qualified call: the overload is chosen from the argument
    // types here. the selected signature must be retained for result typing.
    ctx_.expressionFacts().setExpressionType(
        memberAccess, Types::Function(modFunc->returnType, modFunc->paramTypes,
                                      modFunc->canThrow));
    ctx_.expressionFacts().setTarget(callExpr, modFunc->declarationId);
    CalleeResolution out;
    out.function = *modFunc;
    return out;
  }
  // Module-qualified generic call: type arguments written or inferred, and
  // the callee pinned to its specialization.
  if (auto generic = resolveModuleQualifiedGenericCall(memberAccess, objectType,
                                                       callExpr.getArgs())) {
    return *generic;
  }

  CalleeResolution out;
  if (objectType && objectType->isInterface()) {
    const auto& interface =
        static_cast<const sun::types::InterfaceType&>(*objectType);
    const sun::types::InterfaceMethod* selected = nullptr;
    for (const auto& method : interface.getMethods()) {
      if (method.name != memberAccess.getMemberName() || method.isGeneric() ||
          method.paramTypes.size() != argTypes.size()) {
        continue;
      }
      bool compatible = true;
      bool exact = true;
      for (size_t i = 0; i < argTypes.size(); ++i) {
        compatible &= isAssignableTo(argTypes[i], method.paramTypes[i]);
        exact &= argTypes[i] && argTypes[i]->equals(*method.paramTypes[i]);
      }
      if (compatible && (!selected || exact)) {
        selected = &method;
      }
      if (compatible && exact) {
        break;
      }
    }
    if (selected) {
      ctx_.requireAccessible(methodRef(interface, *selected),
                             memberAccess.getLocation());
      out.methodDeclaration = selected->declarationId;
      ctx_.expressionFacts().setTarget(memberAccess, selected->declarationId);
      ctx_.expressionFacts().setExpressionType(
          memberAccess,
          Types::Function(selected->returnType, selected->paramTypes,
                          selected->canThrow, selected->isUnsafe));
      out.receiverImmutable = sema_.expressions().checkMethodReceiver(
          *memberAccess.getObject(), selected->name, selected->isConst, false,
          memberAccess.getLocation());
      return out;
    }
  }
  if (auto* staticPtr = type_analysis::asNonClassStaticPtr(objectType)) {
    // static_ptr<T> builtin methods: length(), raw()
    const auto resultType = type_analysis::resolveStaticPtrMethodType(
        *staticPtr, memberAccess.getMemberName(), callExpr.getArgs().size(),
        memberAccess.getLocation());
    ctx_.expressionFacts().setExpressionType(memberAccess, resultType);
    sema_.builder().constructStaticPointerQuery(callExpr, memberAccess,
                                                resultType);
  } else if (objectType && objectType->isArray()) {
    // Array builtin methods: ndims(), dim(i)
    ctx_.expressionFacts().setExpressionType(
        memberAccess, type_analysis::resolveArrayMethodType(
                          memberAccess.getMemberName(), argTypes,
                          memberAccess.getLocation()));
    sema_.builder().constructArrayQuery(callExpr, memberAccess, objectType);
  } else {
    // Not a class type (interface, module, ptr-to-class, builtin...).
    // Set the type directly (the object is already analyzed) instead of
    // analyzeExpr, so a ptr-to-class method callee is not converted to a
    // bound-method lambda — call position requires a FunctionType.
    ctx_.expressionFacts().setExpressionType(
        memberAccess, sema_.expressions().resolveMemberType(memberAccess));
    if (objectType && objectType->isInterface()) {
      const auto* iface =
          static_cast<const sun::types::InterfaceType*>(objectType.get());
      if (const auto* method = iface->getMethod(memberAccess.getMemberName())) {
        out.methodDeclaration = method->declarationId;
        out.receiverImmutable = sema_.expressions().checkMethodReceiver(
            *memberAccess.getObject(), method->name, method->isConst,
            /*isConstructor=*/false, memberAccess.getLocation());
      }
    }
  }
  return out;
}

CallAnalyzer::CalleeResolution CallAnalyzer::resolveMethodCallee(
    MemberAccessAST& memberAccess, const TypePtr& objectType,
    const std::vector<TypePtr>& argTypes) {
  CalleeResolution out;
  const auto* classType = static_cast<const ClassType*>(objectType.get());
  const std::string& methodName = memberAccess.getMemberName();
  const SourceLocation& loc = memberAccess.getLocation();

  // A non-const method needs a mutable receiver, and a constant one makes
  // any `ref T` result read-only.
  auto checkReceiver = [&](const ClassMethod& method) {
    out.receiverImmutable = sema_.expressions().checkMethodReceiver(
        *memberAccess.getObject(), methodName, method.isConst,
        method.isConstructor, loc);
  };

  // Generic method ending in an `args...` pack (e.g.
  // allocator.create<Point>(...)): specialize HERE, where the actual call
  // argument types are known, so overloaded constructors resolve and the
  // specialization is keyed by the pack's argument types.
  sun::ast::FunctionAST* genericMethod =
      generics_.findGenericMethodAST(classType, methodName);
  bool variadicMethod =
      genericMethod && genericMethod->getProto().hasVariadicParam();
  const sun::types::ClassField* callableField = classType->getField(methodName);
  if (callableField && callableField->type &&
      callableField->type->isCallable()) {
    ctx_.expressionFacts().setTarget(memberAccess,
                                     callableField->declarationId);
    ctx_.expressionFacts().setExpressionType(memberAccess, callableField->type);
    sema_.builder().constructField(memberAccess, *memberAccess.getObject(),
                                   *callableField);
    return out;
  }

  if (variadicMethod && memberAccess.hasTypeArguments()) {
    out.takesPack = true;
    std::vector<TypePtr> typeArgPtrs;
    for (const auto& ta : memberAccess.getTypeArguments()) {
      typeArgPtrs.push_back(resolver_.typeAnnotationToType(*ta));
    }
    ctx_.expressionFacts().setTypeArguments(memberAccess, typeArgPtrs);
    // Only what is left after the method's fixed parameters fills the
    // pack; `create<T>(args...)` has none, but `(x: i32, args...)` does.
    std::vector<TypePtr> packArgTypes = *splitPackArgTypes(
        genericMethod->getProto(), argTypes, methodName, loc);

    auto mutableClassType = std::static_pointer_cast<ClassType>(objectType);
    // Retain the selected specialization independently of its symbol.
    auto specialized = generics_.instantiateGenericMethod(
        mutableClassType, methodName, typeArgPtrs, packArgTypes);
    if (specialized) {
      ctx_.expressionFacts().setTarget(
          memberAccess,
          ctx_.declarationRegistry().getDeclarationId(*(specialized)));
      out.methodDeclaration =
          ctx_.declarationRegistry().getDeclarationId(*(specialized));
    }

    if (const ClassMethod* method =
            ctx_.accessibleMethod(*classType, methodName, loc)) {
      TypePtr result;
      std::vector<TypePtr> parameters;
      if (specialized) {
        result = ctx_.state()
                     .prototypes.get(specialized->getProto())
                     .getResolvedReturnType();
        parameters = ctx_.state()
                         .prototypes.get(specialized->getProto())
                         .getResolvedParamTypes();
      } else {
        SemanticContext::ScopeSwitchGuard scope(ctx_, ctx_.scope());
        ctx_.enterTypeParamScope(method->typeParameters, typeArgPtrs);
        result = resolver_.substituteTypeParameters(method->returnType);
        for (const auto& parameter : method->paramTypes) {
          parameters.push_back(resolver_.substituteTypeParameters(parameter));
        }
      }
      ctx_.expressionFacts().setExpressionType(
          memberAccess, Types::Function(result, std::move(parameters),
                                        method->canThrow, method->isUnsafe));
      checkReceiver(*method);
    }
    return out;
  }

  if (genericMethod && !variadicMethod) {
    const ClassMethod* method =
        ctx_.accessibleMethod(*classType, methodName, loc);
    std::vector<TypePtr> arguments = resolver_.resolveTypeArguments(
        memberAccess.getTypeArguments(), loc, "generic method call");
    if (method && arguments.size() < method->typeParameters.size()) {
      arguments = resolveMethodTypeArguments(
          *method, argTypes, classType->getDisplayName() + "." + methodName,
          loc, arguments);
    }
    ctx_.expressionFacts().setTypeArguments(memberAccess, arguments);
    if (method && !arguments.empty() &&
        arguments.size() == method->typeParameters.size()) {
      auto specialized = generics_.instantiateGenericMethod(
          std::static_pointer_cast<ClassType>(objectType), methodName,
          arguments);
      TypePtr result;
      std::vector<TypePtr> parameters;
      if (specialized) {
        ctx_.expressionFacts().setTarget(
            memberAccess,
            ctx_.declarationRegistry().getDeclarationId(*(specialized)));
        out.methodDeclaration =
            ctx_.declarationRegistry().getDeclarationId(*(specialized));
        result = ctx_.state()
                     .prototypes.get(specialized->getProto())
                     .getResolvedReturnType();
        parameters = ctx_.state()
                         .prototypes.get(specialized->getProto())
                         .getResolvedParamTypes();
      } else {
        SemanticContext::ScopeSwitchGuard scope(ctx_, ctx_.scope());
        ctx_.enterTypeParamScope(method->typeParameters, arguments);
        result = resolver_.substituteTypeParameters(method->returnType);
        for (const auto& parameter : method->paramTypes) {
          parameters.push_back(resolver_.substituteTypeParameters(parameter));
        }
      }
      ctx_.expressionFacts().setExpressionType(
          memberAccess, Types::Function(result, std::move(parameters),
                                        method->canThrow, method->isUnsafe));
    } else {
      ctx_.expressionFacts().setExpressionType(
          memberAccess, sema_.expressions().resolveMemberType(memberAccess));
    }
    if (method) {
      checkReceiver(*method);
    }
    return out;
  }

  // Try to find a method overload matching the argument types
  if (const ClassMethod* method =
          ctx_.accessibleMethodForArgs(*classType, methodName, argTypes, loc)) {
    ctx_.expressionFacts().setTarget(memberAccess, method->declarationId);
    out.methodDeclaration = method->declarationId;
    ctx_.expressionFacts().setExpressionType(
        memberAccess, Types::Function(method->returnType, method->paramTypes,
                                      method->canThrow, method->isUnsafe));
    checkReceiver(*method);
    return out;
  }

  // No overload took these arguments. When the mismatch is the argument
  // *count*, say so here: the fallback below picks an arbitrary overload, and
  // a zero-parameter one leaves nothing for the arity check to compare
  // against (issue #87).
  reportNoMethodForArgCount(*classType, methodName, argTypes, loc);
  // Fall back to first method with this name (will error on type mismatch).
  // Set the type directly (the object is already analyzed) instead of
  // analyzeExpr, so the callee is not converted to a bound-method lambda —
  // call position requires a FunctionType.
  if (const auto* method = ctx_.accessibleMethod(*classType, methodName, loc)) {
    out.methodDeclaration = method->declarationId;
    ctx_.expressionFacts().setTarget(memberAccess, method->declarationId);
    ctx_.expressionFacts().setExpressionType(
        memberAccess, Types::Function(method->returnType, method->paramTypes,
                                      method->canThrow, method->isUnsafe));
    checkReceiver(*method);
  } else {
    ctx_.expressionFacts().setExpressionType(
        memberAccess, sema_.expressions().resolveMemberType(memberAccess));
  }
  return out;
}

CallAnalyzer::CallSignature CallAnalyzer::resolveCallSignature(
    CallExprAST& callExpr, CalleeResolution& callee,
    const std::vector<TypePtr>& argTypes) {
  TypePtr calleeType = ctx_.expressionFacts().get(*(callExpr.getCallee()));
  if (!calleeType) {
    calleeType =
        requireResolvedType(ctx_.expressionFacts(), *callExpr.getCallee());
  }

  // A module-qualified constructor call (`m.Point(...)`) resolves the callee
  // to the class type; treat it like `Point(...)` below. Only a member of a
  // module names a class this way — a method that returns a class, such as
  // `t.join()` on a `Thread<Point>`, has the same callee type but is a call,
  // not a construction.
  if (!callee.classType && calleeType && calleeType->isClass() &&
      callExpr.getCallee()->getType() == ASTNodeType::MEMBER_ACCESS) {
    const auto& calleeMember =
        static_cast<const MemberAccessAST&>(*callExpr.getCallee());
    TypePtr ownerType = ctx_.expressionFacts().get(*(calleeMember.getObject()));
    if (!ownerType) {
      ownerType = requireResolvedType(ctx_.expressionFacts(),
                                      *calleeMember.getObject());
    }
    if (ownerType && ownerType->isModule()) {
      callee.classType = std::static_pointer_cast<ClassType>(calleeType);
    }
  }

  CallSignature signature;
  if (callee.function) {
    signature.paramTypes = callee.function->paramTypes;
    signature.known = true;
  } else if (auto* function =
                 sun::types::tryGetType<sun::types::FunctionType>(calleeType)) {
    signature.paramTypes = function->getParamTypes();
    signature.known = true;
  } else if (auto* lambda = sun::types::tryGetType<LambdaType>(calleeType)) {
    signature.paramTypes = lambda->getParamTypes();
    signature.known = true;
  } else if (callee.classType && callee.classType->isClass()) {
    if (auto params = resolveConstructorParams(
            *callee.classType, argTypes, callExpr, &signature.constructor)) {
      signature.paramTypes = std::move(*params);
      signature.known = true;
    }
  }
  return signature;
}

void CallAnalyzer::checkArgumentTypes(CallExprAST& callExpr,
                                      const std::vector<TypePtr>& paramTypes,
                                      const std::string& funcName,
                                      bool calleeIsIntrinsic) {
  const auto& args = callExpr.getArgs();
  for (size_t i = 0; i < args.size() && i < paramTypes.size(); ++i) {
    TypePtr argType = ctx_.expressionFacts().get(*(args[i]));
    const TypePtr& paramType = paramTypes[i];

    // Unbound template arguments are checked again with concrete types at
    // specialization, just as they are in argument conversion classification.
    if (sun::semantic_analysis::type_analysis::mentionsTypeParameter(argType) ||
        sun::semantic_analysis::type_analysis::mentionsTypeParameter(
            paramType)) {
      continue;
    }

    // Try to coerce integer literal to parameter type
    if (sema_.expressions().coerceIntegerLiteral(
            const_cast<ExprAST*>(args[i].get()), paramType)) {
      argType = paramType;
    }

    if (!argType || !paramType || paramType->equals(*argType)) {
      continue;
    }
    if (sun::types::argumentAccepts(argType, paramType, calleeIsIntrinsic)) {
      continue;
    }

    // The common way to land here now: handing a borrowed element to a
    // by-value parameter. Say what to do about it.
    std::string hint;
    if (argType->isReference() && !paramType->isReference() &&
        !sun::types::typeCopiesByRead(paramType)) {
      hint = ". It is borrowed, and a '" + paramType->toDisplayString() +
             "' cannot be read out of a borrow: take the parameter by "
             "'ref', pass a clone(), or move the value out first "
             "(pop()/remove()/swap_remove() on a container)";
    }
    logAndThrowError("Type mismatch in argument " + std::to_string(i + 1) +
                         " of call to '" + funcName + "': expected " +
                         paramType->toDisplayString() + ", got " +
                         argType->toDisplayString() + hint,
                     callExpr.getLocation());
  }
}

void CallAnalyzer::checkThrowPropagation(const CallExprAST& callExpr,
                                         const CalleeResolution& callee,
                                         const std::string& funcName) {
  bool calleeThrows = callee.function && callee.function->canThrow;
  if (callee.classType) {
    for (const auto& method : callee.classType->getMethods()) {
      if (method.declarationId == ctx_.expressionFacts().target(callExpr)) {
        calleeThrows = calleeThrows || method.canThrow;
      }
    }
  }
  if (!calleeThrows) {
    TypePtr calleeType = ctx_.expressionFacts().get(*(callExpr.getCallee()));
    if (auto* function =
            sun::types::tryGetType<sun::types::FunctionType>(calleeType)) {
      calleeThrows = function->canThrow();
    } else if (auto* lambda = sun::types::tryGetType<LambdaType>(calleeType)) {
      calleeThrows = lambda->canThrow();
    }
  }
  if (calleeThrows) {
    auto* function = ctx_.currentFunctionScope();
    if ((function && function->functionCanThrow) ||
        ctx_.currentScope().hasExceptionHandler()) {
      return;
    }
    logAndThrowError("Call to throwing function '" + funcName +
                         "' requires a try block or a throws declaration",
                     callExpr.getLocation());
  }
}

// -------------------------------------------------------------------
// Shared by the call forms
// -------------------------------------------------------------------

std::optional<std::vector<TypePtr>> CallAnalyzer::resolveConstructorParams(
    const ClassType& classType, const std::vector<TypePtr>& argTypes,
    const ExprAST& call, DeclarationId* selected) {
  const auto& loc = call.getLocation();
  if (const auto* initMethod =
          ctx_.accessibleMethodForArgs(classType, "init", argTypes, loc)) {
    if (initMethod->isUnsafe && !ctx_.isInUnsafeBlock()) {
      logAndThrowError("Calling an unsafe constructor requires an unsafe block",
                       loc);
    }
    ctx_.expressionFacts().setTarget(call, initMethod->declarationId);
    if (selected) {
      *selected = initMethod->declarationId;
    }
    return initMethod->paramTypes;
  }
  if (!classType.getMethod("init")) {
    if (argTypes.empty()) {
      return std::nullopt;
    }
    // No init at all, but arguments were supplied. Field-wise construction
    // is spelled with a struct literal, where each field is named: relying
    // on declaration order would silently change meaning if two same-typed
    // fields were ever reordered.
    logAndThrowError(
        "Class '" + classType.toDisplayString() +
            "' declares no 'init', so it cannot be constructed positionally."
            " Use a struct literal naming each field: `var x: " +
            classType.toDisplayString() + " = { ... };`",
        loc);
  }

  // The class declares one or more init methods but none are compatible
  // with the supplied arguments. List what it does declare — with overloads,
  // "no match" alone leaves the caller guessing which one they nearly hit.
  std::string argList;
  for (size_t i = 0; i < argTypes.size(); ++i) {
    if (i > 0) {
      argList += ", ";
    }
    argList += argTypes[i] ? argTypes[i]->toDisplayString() : "?";
  }
  std::string candidates;
  for (const auto& method : classType.getMethods()) {
    if (method.name != "init") {
      continue;
    }
    std::string params;
    for (size_t i = 0; i < method.paramTypes.size(); ++i) {
      if (i > 0) {
        params += ", ";
      }
      params +=
          method.paramTypes[i] ? method.paramTypes[i]->toDisplayString() : "?";
    }
    candidates += "\n       candidate: init(" + params + ")";
  }
  logAndThrowError("No matching constructor for '" +
                       classType.toDisplayString() + "' with arguments (" +
                       argList + ")" + candidates,
                   loc);
}

void CallAnalyzer::expandPackArguments(
    std::vector<std::unique_ptr<ExprAST>>& args) {
  auto* fnScope = ctx_.currentFunctionScope();
  if (!fnScope || !fnScope->variadicParam) {
    return;
  }
  const auto& [packName, types] = *fnScope->variadicParam;

  // Is there a pack expansion for this function's variadic param to expand?
  auto isPack = [&](const std::unique_ptr<ExprAST>& a) {
    return a->getType() == ASTNodeType::PACK_EXPANSION &&
           static_cast<const sun::ast::PackExpansionAST&>(*a).getPackName() ==
               packName;
  };
  bool hasPack = false;
  for (const auto& a : args) {
    if (isPack(a)) {
      hasPack = true;
      break;
    }
  }
  if (!hasPack) {
    return;
  }

  // Rewrite `args...` into concrete, already-typed references to the elements
  // the pack was materialized as ("args.0", "args.1", ...). Other args pass
  // through unchanged.
  std::vector<std::unique_ptr<ExprAST>> rebuilt;
  rebuilt.reserve(args.size() + types.size());
  for (auto& a : args) {
    if (isPack(a)) {
      for (size_t i = 0; i < types.size(); ++i) {
        auto vref = std::make_unique<VariableReferenceAST>(packName + "." +
                                                           std::to_string(i));
        const auto* binding =
            ctx_.currentScope().lookupVariable(vref->getName());
        if (!binding || !binding->declarationId) {
          logAndThrowError("Variadic element has no declaration identity");
        }
        ctx_.expressionFacts().setTarget(*(vref), binding->declarationId);
        ctx_.expressionFacts().setExpressionType(*(vref), types[i]);
        sema_.builder().constructRead(*vref, binding->declarationId);
        rebuilt.push_back(std::move(vref));
      }
    } else {
      rebuilt.push_back(std::move(a));
    }
  }
  args = std::move(rebuilt);
}

SymbolMatch CallAnalyzer::findModuleCallee(
    const MemberAccessAST& memberAccess, const TypePtr& objectType,
    SymbolKind kind, const std::vector<TypePtr>* argTypes) const {
  if (!objectType || !objectType->isModule()) {
    return {};
  }
  auto* moduleType = static_cast<sun::types::ModuleType*>(objectType.get());
  return ctx_.findSymbolInModule(moduleType->getModulePath(),
                                 memberAccess.getMemberName(), kind, argTypes);
}

const FunctionInfo* CallAnalyzer::resolveModuleQualifiedCall(
    const MemberAccessAST& memberAccess, const TypePtr& objectType,
    const std::vector<TypePtr>& argTypes) const {
  SymbolMatch match = findModuleCallee(memberAccess, objectType,
                                       SymbolKind::Function, &argTypes);
  if (!match || !match.functionInfo) {
    return nullptr;
  }

  checkExternCallAllowed(*match.functionInfo, memberAccess.getMemberName(),
                         memberAccess.getLocation());
  ctx_.expressionFacts().setName(memberAccess,
                                 match.functionInfo->qualifiedName);
  ctx_.expressionFacts().setTarget(memberAccess,
                                   match.functionInfo->declarationId);
  return match.functionInfo;
}

std::optional<CallAnalyzer::CalleeResolution>
CallAnalyzer::resolveModuleQualifiedGenericCall(
    const MemberAccessAST& memberAccess, const TypePtr& objectType,
    const std::vector<std::unique_ptr<ExprAST>>& args) {
  SymbolMatch match =
      findModuleCallee(memberAccess, objectType, SymbolKind::GenericFunction);
  if (!match || !match.genericFunctionInfo) {
    return std::nullopt;
  }

  coercePromotedIntegerArguments(ctx_.expressionFacts(),
                                 *match.genericFunctionInfo, args);
  auto loc = memberAccess.getLocation();
  GenericCallTarget target = resolveGenericCallTarget(
      *match.genericFunctionInfo, ctx_.expressionFacts().arguments(args),
      resolver_.resolveTypeArguments(memberAccess.getTypeArguments(), loc,
                                     "generic function call"),
      memberAccess.getMemberName(), loc);
  ctx_.expressionFacts().setTypeArguments(memberAccess, target.typeArgs);
  if (target.specialized) {
    // Codegen calls the name recorded here; it never spells one itself.
    ctx_.expressionFacts().setName(memberAccess,
                                   target.specialized->qualifiedName);
    ctx_.expressionFacts().setTarget(
        memberAccess, target.specialized->asFunctionInfo().declarationId);
  }
  ctx_.expressionFacts().setExpressionType(memberAccess, target.calleeType);

  CalleeResolution out;
  out.takesPack = target.takesPack;
  if (target.specialized) {
    out.selectedDeclaration =
        target.specialized->asFunctionInfo().declarationId;
  }
  return out;
}

QualifiedName CallAnalyzer::resolveGenericFunctionValue(
    ExprAST& reference, const GenericFunctionInfo& generic,
    const sun::types::FunctionType& expected) {
  auto target = resolveGenericCallTarget(generic, expected.getParamTypes(), {},
                                         generic.qualifiedName.display(),
                                         reference.getLocation());
  ctx_.expressionFacts().setExpressionType(reference, target.calleeType);
  if (!target.specialized) {
    return generic.qualifiedName;
  }
  const auto selected = target.specialized->asFunctionInfo().declarationId;
  ctx_.expressionFacts().setTarget(reference, selected);
  sema_.builder().constructRead(reference, selected);
  return target.specialized->qualifiedName;
}

CallAnalyzer::GenericCallTarget CallAnalyzer::resolveGenericCallTarget(
    const GenericFunctionInfo& genericInfo,
    const std::vector<TypePtr>& argTypes,
    const std::vector<TypePtr>& writtenTypeArgs, const std::string& displayName,
    std::optional<SourceLocation> loc) {
  GenericCallTarget target;
  if (genericInfo.intrinsicPrototype) {
    target.calleeType = resolveDeclaredIntrinsicSignature(genericInfo, argTypes,
                                                          writtenTypeArgs, loc);
    return target;
  }
  target.typeArgs = writtenTypeArgs;
  if (target.typeArgs.size() < genericInfo.typeParameters.size()) {
    target.typeArgs = sun::semantic_analysis::resolveGenericTypeArguments(
        genericInfo, argTypes, displayName, loc, writtenTypeArgs);
  }

  bool hasPack =
      genericInfo.AST && genericInfo.AST->getProto().hasVariadicParam();
  if (generics_.templateStillAbstract(genericInfo, target.typeArgs)) {
    // The substituted signature lists the fixed parameters only, so a pack
    // callee's extra arguments must not be counted against it yet.
    target.takesPack = hasPack;
    target.calleeType =
        generics_.genericFunctionSignature(genericInfo, target.typeArgs);
    return target;
  }

  std::optional<std::vector<TypePtr>> packArgTypes;
  if (hasPack) {
    packArgTypes = splitPackArgTypes(genericInfo.AST->getProto(), argTypes,
                                     displayName, loc);
  }
  target.specialized = generics_.requireGenericSpecialization(
      genericInfo, target.typeArgs, displayName, loc, packArgTypes);
  target.calleeType = target.specialized->functionType();
  return target;
}

void CallAnalyzer::reportNoMethodForArgCount(
    const ClassType& cls, const std::string& name,
    const std::vector<TypePtr>& argTypes, const SourceLocation& loc) const {
  std::vector<std::vector<TypePtr>> candidates;
  for (const auto& method : cls.getMethods()) {
    if (method.name != name) {
      continue;
    }
    // A generic method's recorded parameters are the uninstantiated ones, so
    // their count is not something to hold the call to.
    if (method.isGeneric()) {
      return;
    }
    if (method.paramTypes.size() == argTypes.size()) {
      return;
    }
    candidates.push_back(method.paramTypes);
  }
  if (candidates.empty()) {
    return;
  }

  logAndThrowError(
      "No matching overload of '" + name + "' for argument types (" +
          formatTypeList(argTypes) +
          "). Available overloads:" + formatCandidates(name, candidates),
      loc);
}

void CallAnalyzer::checkExternCallAllowed(const FunctionInfo& info,
                                          const std::string& displayName,
                                          const SourceLocation& loc) const {
  if (!info.isCExtern || ctx_.isInUnsafeBlock()) {
    return;
  }
  logAndThrowError(
      "Calling extern function '" + displayName +
          "' requires an unsafe block: C code is outside the borrow "
          "checker's guarantees. Wrap the call in `unsafe { ... }`, or "
          "expose it through a safe Sun wrapper.",
      loc);
}

void CallAnalyzer::checkRequiresUnsafeBlock(const std::string& name,
                                            const SourceLocation& loc) const {
  if (ctx_.isInUnsafeBlock() ||
      !sun::codegen::intrinsics::requiresUnsafeBlock(name)) {
    return;
  }
  logAndThrowError(
      "'" + name +
          "' reads or writes memory nothing has checked, so it can only be "
          "used in an unsafe block. Wrap the call in `unsafe { ... }`, or "
          "expose it through a safe Sun wrapper.",
      loc);
}

// -------------------------------------------------------------------
// `name<T>(args)`: intrinsics, generic functions, generic classes
// -------------------------------------------------------------------

void CallAnalyzer::analyzeGenericCall(GenericCallAST& genericCall) {
  const std::string& funcName = genericCall.getFunctionName();

  // Resolve the function/class name through using imports
  QualifiedName resolved = ctx_.resolveNameWithUsings(funcName);
  const std::string& lookupName = resolved.baseName;

  // Resolve type arguments to sun::types::TypePtr
  std::vector<TypePtr> typeArgs;
  for (const auto& ta : genericCall.getTypeArguments()) {
    typeArgs.push_back(resolver_.typeAnnotationToType(*ta));
  }

  // Store resolved type arguments on the AST for codegen
  ctx_.expressionFacts().setTypeArguments(genericCall, typeArgs);

  // Validate type args
  for (auto& typeArg : typeArgs) {
    sema_.declarations().validateTypeParameter(typeArg, genericCall);
  }

  // Dispatch based on call type: intrinsic, generic class, or generic
  // function
  if (sun::codegen::intrinsics::isIntrinsic(funcName) &&
      !sun::intrinsics::isExceptionIntrinsic(
          sun::intrinsics::getIntrinsic(funcName))) {
    checkRequiresUnsafeBlock(funcName, genericCall.getLocation());
    analyzeIntrinsicCall(genericCall);
  } else if (ctx_.lookupGenericClass(lookupName)) {
    analyzeGenericClassConstruction(genericCall);
  } else if (ctx_.lookupGenericFunction(lookupName)) {
    analyzeGenericFunctionCall(genericCall);
  } else {
    logAndThrowError("Unknown generic function or class '" + funcName + "'",
                     genericCall.getLocation());
  }
}

void CallAnalyzer::analyzeSpecializedArguments(
    const std::vector<std::unique_ptr<ExprAST>>& args,
    const std::vector<TypePtr>& expectedParamTypes, bool argsAnalyzed) {
  if (argsAnalyzed) {
    for (size_t i = 0; i < args.size() && i < expectedParamTypes.size(); ++i) {
      if (args[i]->getType() == ASTNodeType::ARRAY_LITERAL) {
        type_analysis::resolveArrayLiteralType(
            ctx_.expressionFacts(),
            static_cast<sun::ast::ArrayLiteralAST&>(*args[i]),
            expectedParamTypes[i]);
      }
    }
  }
  if (!argsAnalyzed) {
    for (size_t i = 0; i < args.size(); ++i) {
      TypePtr hint = i < expectedParamTypes.size() &&
                             args[i]->getType() == ASTNodeType::ARRAY_LITERAL
                         ? expectedParamTypes[i]
                         : nullptr;
      sema_.analyzeExpr(*args[i], hint);
    }
  }
}

void CallAnalyzer::coerceSpecializedArguments(
    const std::vector<std::unique_ptr<ExprAST>>& args,
    const std::vector<TypePtr>& expectedParamTypes) {
  for (size_t i = 0; i < args.size() && i < expectedParamTypes.size(); ++i) {
    sema_.expressions().coerceIntegerLiteral(
        const_cast<ExprAST*>(args[i].get()), expectedParamTypes[i],
        /*throwOnFail=*/true);
  }
}

void CallAnalyzer::analyzeGenericFunctionCall(GenericCallAST& genericCall) {
  const std::string& funcName = genericCall.getFunctionName();
  const auto& args = genericCall.getArgs();

  // Resolve the function name through using imports
  QualifiedName resolved = ctx_.resolveNameWithUsings(funcName);
  const std::string& lookupName = resolved.baseName;

  auto* genFuncInfo = ctx_.lookupGenericFunction(lookupName);
  if (!genFuncInfo) {
    logAndThrowError("Unknown generic function '" + funcName + "'",
                     genericCall.getLocation());
  }

  if (genFuncInfo->intrinsicPrototype) {
    analyzeDeclaredIntrinsicCall(genericCall, *genFuncInfo);
    return;
  }

  // Store the generic function AST on the call node for codegen

  // The callee's own signature, which says whether it ends in a pack.
  const sun::ast::PrototypeAST* calleeProto =
      genFuncInfo->AST ? &genFuncInfo->AST->getProto() : nullptr;
  bool calleeTakesPack = calleeProto && calleeProto->hasVariadicParam();

  // A call may name only the leading type parameters — `f<i32>(x)` for
  // `f<T, U>` — and leave the rest to the arguments, as a call with no type
  // arguments does. That needs the argument types first, and so does a pack:
  // its element types are what the specialization is keyed on.
  bool argsAnalyzed = false;
  std::vector<TypePtr> argTypes;
  if (calleeTakesPack ||
      ctx_.expressionFacts().typeArguments(genericCall).size() <
          genFuncInfo->typeParameters.size()) {
    for (const auto& arg : args) {
      sema_.analyzeExpr(*arg);
    }
    // One template forwarding its own pack into another: `g<T>(args...)`.
    if (calleeTakesPack) {
      expandPackArguments(genericCall.getArgsMutable());
    }
    coercePromotedIntegerArguments(ctx_.expressionFacts(), *genFuncInfo, args);
    argTypes = ctx_.expressionFacts().arguments(args);
    argsAnalyzed = true;
    if (ctx_.expressionFacts().typeArguments(genericCall).size() <
        genFuncInfo->typeParameters.size()) {
      std::vector<TypePtr> given =
          ctx_.expressionFacts().typeArguments(genericCall);
      ctx_.expressionFacts().setTypeArguments(
          genericCall, sun::semantic_analysis::resolveGenericTypeArguments(
                           *genFuncInfo, argTypes, funcName,
                           genericCall.getLocation(), given));
    }
  }
  const auto& typeArgs = ctx_.expressionFacts().typeArguments(genericCall);

  // Everything past the fixed parameters fills the pack.
  std::optional<std::vector<TypePtr>> packArgTypes;
  if (calleeTakesPack) {
    packArgTypes = splitPackArgTypes(*calleeProto, argTypes, funcName,
                                     genericCall.getLocation());
  }

  // Only instantiate if all type arguments are concrete. Inside a generic
  // function where T is still a type parameter, no real specialization can be
  // made yet - it is created when the outer generic is instantiated with
  // concrete types.
  std::vector<TypePtr> expectedParamTypes;
  bool allConcrete = !generics_.templateStillAbstract(*genFuncInfo, typeArgs);
  DeclarationId selectedFunction;
  if (allConcrete) {
    SpecializedFunctionInfo specializedFunc =
        generics_.requireGenericSpecialization(*genFuncInfo, typeArgs, funcName,
                                               genericCall.getLocation(),
                                               packArgTypes);
    // Fixed parameters followed by the pack's elements, so the checks below
    // line up positionally with the expanded argument list.
    expectedParamTypes = specializedFunc.paramTypes;
    ctx_.expressionFacts().setCalleeType(genericCall,
                                         specializedFunc.functionType());
    selectedFunction = specializedFunc.asFunctionInfo().declarationId;
    ctx_.expressionFacts().setTarget(genericCall, selectedFunction);
  }

  analyzeSpecializedArguments(args, expectedParamTypes, argsAnalyzed);
  coerceSpecializedArguments(args, expectedParamTypes);
  sema_.expressions().checkArgumentPlaces(args, expectedParamTypes, funcName,
                                          genericCall.getLocation());

  if (allConcrete) {
    sun::semantic_analysis::validateArguments(
        ctx_.expressionFacts().arguments(args), expectedParamTypes,
        /*cVariadic=*/false, funcName, genericCall.getLocation());
  }

  ctx_.expressionFacts().setExpressionType(
      genericCall, resolveGenericFunctionCallType(genericCall));
  if (selectedFunction) {
    sema_.builder().constructValue(genericCall, selectedFunction);
  }
}

void CallAnalyzer::analyzeGenericClassConstruction(
    GenericCallAST& genericCall) {
  const std::string& funcName = genericCall.getFunctionName();
  const auto& args = genericCall.getArgs();
  const auto& typeArgs = ctx_.expressionFacts().typeArguments(genericCall);

  // Resolve the class name through using imports
  QualifiedName resolved = ctx_.resolveNameWithUsings(funcName);
  const std::string& lookupName = resolved.baseName;

  if (!ctx_.lookupGenericClass(lookupName)) {
    logAndThrowError("Unknown generic class '" + funcName + "'",
                     genericCall.getLocation());
  }

  // Instantiate the generic class to get init method parameters
  std::vector<TypePtr> expectedParamTypes;
  auto specializedClass =
      generics_.instantiateGenericClass(lookupName, typeArgs);
  if (specializedClass) {
    if (auto* initMethod = ctx_.accessibleMethod(*specializedClass, "init",
                                                 genericCall.getLocation())) {
      expectedParamTypes = initMethod->paramTypes;
    }
  }

  analyzeSpecializedArguments(args, expectedParamTypes, false);

  // Pick the init overload from the argument types, exactly as for a
  // non-generic class. Without this, a call with the wrong argument count
  // would silently skip the constructor in codegen.
  DeclarationId constructor;
  if (specializedClass) {
    if (auto params = resolveConstructorParams(
            *specializedClass, ctx_.expressionFacts().arguments(args),
            genericCall, &constructor)) {
      expectedParamTypes = std::move(*params);
    }
  }

  coerceSpecializedArguments(args, expectedParamTypes);

  if (specializedClass) {
    std::string displayName = specializedClass->toDisplayString() + ".init";
    sema_.expressions().checkArgumentPlaces(
        args, expectedParamTypes, displayName, genericCall.getLocation());
    sun::semantic_analysis::validateArguments(
        ctx_.expressionFacts().arguments(args), expectedParamTypes,
        /*cVariadic=*/false, displayName, genericCall.getLocation());
    // Borrow checking needs the substituted constructor parameters, including
    // references introduced by type arguments such as Unique<T, const ref A>.
    ctx_.expressionFacts().setCalleeType(
        genericCall, Types::Function(specializedClass, expectedParamTypes));
  }

  ctx_.expressionFacts().setExpressionType(genericCall, specializedClass);
  sema_.builder().constructClass(genericCall, args, specializedClass,
                                 constructor);
}

}  // namespace sun::semantic_analysis
