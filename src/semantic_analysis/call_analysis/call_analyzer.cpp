/** @file Resolves callable targets, arguments, intrinsics, and results. */
#include "semantic_analysis/call_analysis/call_analyzer.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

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
#include "codegen/intrinsics/intrinsics.h"
#include "intrinsics/intrinsic.h"
#include "semantic_analysis/call_analysis/argument_conversion.h"
#include "semantic_analysis/class_analysis/packed_layout.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/generic_type_arguments.h"
#include "semantic_analysis/inference_result.h"
#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/symbol_names.h"
#include "semantic_analysis/type_analysis/builtin_methods.h"
#include "semantic_analysis/type_analysis/generic_type_arguments.h"
#include "semantic_analysis/type_analysis/type_checking.h"
#include "semantic_analysis/type_analysis/type_inferer.h"
#include "semantic_analysis/type_analysis/type_rules.h"
#include "semantic_analysis/type_analysis/type_traits.h"
#include "support/error.h"
#include "types/argument_compatibility.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/function_type.h"
#include "types/interface_type.h"
#include "types/lambda_type.h"
#include "types/module_type.h"
#include "types/pointer_types.h"
#include "types/type.h"
#include "types/type_cast.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

/** Resolves callable targets, arguments, intrinsics, and results. */
namespace sun::semantic_analysis {
using sun::ast::ASTNodeType;
using sun::ast::CallExprAST;
using sun::ast::ExprAST;
using sun::ast::GenericCallAST;
using sun::ast::MemberAccessAST;
using sun::ast::VariableReferenceAST;
using sun::semantic_analysis::QualifiedName;
using sun::support::logAndThrowError;
using sun::support::SourceLocation;
using sun::types::ClassMethod;
using sun::types::ClassType;
using sun::types::LambdaType;
using sun::types::TypePtr;
using sun::types::Types;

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
    ExpressionFacts& expressionFacts, const sun::ast::PrototypeAST& generic,
    const std::vector<std::unique_ptr<ExprAST>>& args) {
  if (args.size() != 2 || generic.getArgs().size() != 2 ||
      !generic.getReturnType()) {
    return;
  }

  /** Finds a promotion query connecting this function's two operand types. */
  auto usesPromotion = [&](auto&& self,
                           const sun::ast::TypeAnnotation& annotation) -> bool {
    if (annotation.baseName == "_promoted_integer" &&
        annotation.typeArguments.size() == 2 &&
        annotation.typeArguments[0]->baseName ==
            generic.getArgs()[0].second.baseName &&
        annotation.typeArguments[1]->baseName ==
            generic.getArgs()[1].second.baseName) {
      return true;
    }
    for (const auto& argument : annotation.typeArguments) {
      if (self(self, *argument)) {
        return true;
      }
    }
    return false;
  };
  if (!usesPromotion(usesPromotion, *generic.getReturnType())) {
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
    sema_.analysisResult().recordIntrinsic(callExpr, callableType);
  } else if (callee.classType) {
    sema_.analysisResult().recordClass(callExpr, callExpr.getArgs(),
                                       callee.classType, signature.constructor);
  } else if (callee.function) {
    sema_.analysisResult().recordValue(callExpr, callee.function->declarationId,
                                       resultType);
  } else if (callee.methodDeclaration) {
    sema_.analysisResult().recordValue(callExpr, callee.methodDeclaration,
                                       resultType);
  } else if (callee.selectedDeclaration) {
    ctx_.expressionFacts().setTarget(callExpr, callee.selectedDeclaration);
    sema_.analysisResult().recordValue(callExpr, callee.selectedDeclaration,
                                       resultType);
  } else if (callableType &&
             (sun::types::unwrapRef(callableType)->isFunction() ||
              sun::types::unwrapRef(callableType)->isLambda())) {
    sema_.analysisResult().recordIndirectCall(callExpr, callableType);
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
    // Resolve the name through using statements
    QualifiedName resolved = ctx_.resolveNameWithUsings(varRef.getName());
    // Try to look up function parameters
    auto allFuncs = ctx_.getAllFunctions(resolved.baseName);
    if (!allFuncs.empty()) {
      // Use first overload's param types for type propagation
      expectedParamTypes = ctx_.readCallable(allFuncs[0]).paramTypes;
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
          ctx_.programInterface().declarationRegistry.getSourceKind(
              ctx_.expressionFacts().target(callee)) ==
              DeclarationKind::Function) {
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
  if (ctx_.lookupVariable(varRef.getName())) {
    sema_.analyzeExpr(varRef);
    return out;
  }
  // Resolve the name through using statements (e.g., Vec -> sun_Vec)
  QualifiedName resolved = ctx_.resolveNameWithUsings(varRef.getName());

  // Store the qualified name so codegen doesn't need to do name resolution
  ctx_.expressionFacts().setName(varRef, resolved);

  const auto& args = callExpr.getArgs();
  const auto lookupTypes = functionArgumentTypes(ctx_.expressionFacts(), args);
  if (const auto declaration = ctx_.lookupFunction(
          resolved.baseName, lookupTypes, callExpr.getLocation())) {
    out.function = ctx_.readCallable(*declaration);
  }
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
  if (const auto genericFunc = ctx_.lookupGenericFunction(resolved.baseName)) {
    coercePromotedIntegerArguments(
        ctx_.expressionFacts(),
        ctx_.programInterface().getDeclarationPrototype(genericFunc),
        callExpr.getArgs());
    GenericCallTarget target = resolveGenericCallTarget(
        genericFunc, ctx_.expressionFacts().arguments(callExpr.getArgs()),
        /*writtenTypeArgs=*/{}, varRef.getName(), callExpr.getLocation());
    out.takesPack = target.takesPack;
    if (target.specialized) {
      out.function =
          ctx_.programInterface().getCallableSignature(*target.specialized);
      ctx_.expressionFacts().setName(
          varRef,
          ctx_.programInterface().getDeclarationName(*target.specialized));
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
    for (const auto declaration : allOverloads) {
      const auto overload = ctx_.readCallable(declaration);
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
  if (const auto declaration =
          resolveModuleQualifiedCall(memberAccess, objectType, argTypes)) {
    const auto modFunc = ctx_.readCallable(declaration);
    // Module-qualified call: the overload is chosen from the argument
    // types here. the selected signature must be retained for result typing.
    ctx_.expressionFacts().setExpressionType(
        memberAccess, Types::Function(modFunc.returnType, modFunc.paramTypes,
                                      modFunc.canThrow));
    ctx_.expressionFacts().setTarget(callExpr, modFunc.declarationId);
    CalleeResolution out;
    out.function = modFunc;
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
    sema_.analysisResult().recordStaticPointerQuery(callExpr, memberAccess,
                                                    resultType);
  } else if (objectType && objectType->isArray()) {
    // Array builtin methods: ndims(), dim(i)
    ctx_.expressionFacts().setExpressionType(
        memberAccess, type_analysis::resolveArrayMethodType(
                          memberAccess.getMemberName(), argTypes,
                          memberAccess.getLocation()));
    sema_.analysisResult().recordArrayQuery(callExpr, memberAccess, objectType);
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
      specializer_.findGenericMethodAST(sema_, classType, methodName);
  bool variadicMethod =
      genericMethod && genericMethod->getProto().hasVariadicParam();
  const sun::types::ClassField* callableField = classType->getField(methodName);
  if (callableField && callableField->type &&
      callableField->type->isCallable()) {
    ctx_.expressionFacts().setTarget(memberAccess,
                                     callableField->declarationId);
    ctx_.expressionFacts().setExpressionType(memberAccess, callableField->type);
    sema_.analysisResult().recordField(memberAccess, *memberAccess.getObject(),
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
    auto specialized = specializer_.instantiateGenericMethod(
        sema_, mutableClassType, methodName, typeArgPtrs, packArgTypes);
    if (specialized) {
      ctx_.expressionFacts().setTarget(memberAccess, specialized);
      out.methodDeclaration = specialized;
    }

    if (const ClassMethod* method =
            ctx_.accessibleMethod(*classType, methodName, loc)) {
      TypePtr result;
      std::vector<TypePtr> parameters;
      if (specialized) {
        result = ctx_.programInterface().getCallableReturnType(specialized);
        parameters = ctx_.programInterface().getCallableParamTypes(specialized);
      } else {
        AnalysisContext::ScopeSwitchGuard scope(ctx_, &ctx_.currentScope());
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
      auto specialized = specializer_.instantiateGenericMethod(
          sema_, std::static_pointer_cast<ClassType>(objectType), methodName,
          arguments);
      TypePtr result;
      std::vector<TypePtr> parameters;
      if (specialized) {
        ctx_.expressionFacts().setTarget(memberAccess, specialized);
        out.methodDeclaration = specialized;
        result = ctx_.programInterface().getCallableReturnType(specialized);
        parameters = ctx_.programInterface().getCallableParamTypes(specialized);
      } else {
        AnalysisContext::ScopeSwitchGuard scope(ctx_, &ctx_.currentScope());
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
  if (!fnScope || !fnScope->variadicPack) {
    return;
  }
  const auto& [packName, types, parameters] = *fnScope->variadicPack;

  /** Match an expansion of the current function's pack. */
  const auto isPackExpansion = [&](const std::unique_ptr<ExprAST>& argument) {
    return argument->getType() == ASTNodeType::PACK_EXPANSION &&
           static_cast<const sun::ast::PackExpansionAST&>(*argument)
                   .getPackName() == packName;
  };
  if (std::none_of(args.begin(), args.end(), isPackExpansion)) {
    return;
  }

  // Bind generated references directly to the pack's parameter local IDs.
  // Their labels do not participate in source-name lookup.
  std::vector<std::unique_ptr<ExprAST>> rebuilt;
  rebuilt.reserve(args.size() + types.size());
  for (auto& argument : args) {
    if (isPackExpansion(argument)) {
      for (size_t i = 0; i < types.size(); ++i) {
        const auto parameter = parameters.at(i);
        auto reference = std::make_unique<VariableReferenceAST>(
            ctx_.declarationRegistry().getDeclarationRecord(parameter).name);
        ctx_.expressionFacts().setTarget(*reference, parameter);
        ctx_.expressionFacts().setExpressionType(*reference, types[i]);
        sema_.analysisResult().recordRead(*reference, parameter);
        rebuilt.push_back(std::move(reference));
      }
    } else {
      rebuilt.push_back(std::move(argument));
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

DeclarationId CallAnalyzer::resolveModuleQualifiedCall(
    const MemberAccessAST& memberAccess, const TypePtr& objectType,
    const std::vector<TypePtr>& argTypes) const {
  SymbolMatch match = findModuleCallee(memberAccess, objectType,
                                       SymbolKind::Function, &argTypes);
  if (!match || !match.function) {
    return {};
  }
  const auto signature = ctx_.readCallable(match.function);
  checkExternCallAllowed(signature, memberAccess.getMemberName(),
                         memberAccess.getLocation());
  ctx_.expressionFacts().setName(memberAccess, signature.qualifiedName);
  ctx_.expressionFacts().setTarget(memberAccess, match.function);
  return match.function;
}

std::optional<CallAnalyzer::CalleeResolution>
CallAnalyzer::resolveModuleQualifiedGenericCall(
    const MemberAccessAST& memberAccess, const TypePtr& objectType,
    const std::vector<std::unique_ptr<ExprAST>>& args) {
  SymbolMatch match =
      findModuleCallee(memberAccess, objectType, SymbolKind::GenericFunction);
  if (!match || !match.genericFunction) {
    return std::nullopt;
  }

  coercePromotedIntegerArguments(
      ctx_.expressionFacts(),
      ctx_.programInterface().getDeclarationPrototype(match.genericFunction),
      args);
  auto loc = memberAccess.getLocation();
  GenericCallTarget target = resolveGenericCallTarget(
      match.genericFunction, ctx_.expressionFacts().arguments(args),
      resolver_.resolveTypeArguments(memberAccess.getTypeArguments(), loc,
                                     "generic function call"),
      memberAccess.getMemberName(), loc);
  ctx_.expressionFacts().setTypeArguments(memberAccess, target.typeArgs);
  if (target.specialized) {
    // Codegen calls the name recorded here; it never spells one itself.
    ctx_.expressionFacts().setName(
        memberAccess,
        ctx_.programInterface().getDeclarationName(*target.specialized));
    ctx_.expressionFacts().setTarget(memberAccess, *target.specialized);
  }
  ctx_.expressionFacts().setExpressionType(memberAccess, target.calleeType);

  CalleeResolution out;
  out.takesPack = target.takesPack;
  if (target.specialized) {
    out.selectedDeclaration = *target.specialized;
  }
  return out;
}

QualifiedName CallAnalyzer::resolveGenericFunctionValue(
    ExprAST& reference, DeclarationId generic,
    const sun::types::FunctionType& expected) {
  auto target = resolveGenericCallTarget(
      generic, expected.getParamTypes(), {},
      ctx_.programInterface().getDeclarationName(generic).display(),
      reference.getLocation());
  ctx_.expressionFacts().setExpressionType(reference, target.calleeType);
  if (!target.specialized) {
    return ctx_.programInterface().getDeclarationName(generic);
  }
  const auto selected = *target.specialized;
  ctx_.expressionFacts().setTarget(reference, selected);
  sema_.analysisResult().recordRead(reference, selected);
  return ctx_.programInterface().getDeclarationName(*target.specialized);
}

CallAnalyzer::GenericCallTarget CallAnalyzer::resolveGenericCallTarget(
    DeclarationId genericInfo, const std::vector<TypePtr>& argTypes,
    const std::vector<TypePtr>& writtenTypeArgs, const std::string& displayName,
    std::optional<SourceLocation> loc) {
  GenericCallTarget target;
  if (ctx_.programInterface()
          .getDeclarationConstruction(genericInfo)
          .intrinsicPrototype) {
    target.calleeType = resolveDeclaredIntrinsicSignature(genericInfo, argTypes,
                                                          writtenTypeArgs, loc);
    return target;
  }
  const auto& prototype =
      ctx_.programInterface().getDeclarationPrototype(genericInfo);
  target.typeArgs = writtenTypeArgs;
  if (target.typeArgs.size() < prototype.getTypeParameters().size()) {
    target.typeArgs = sun::semantic_analysis::resolveGenericTypeArguments(
        prototype, argTypes, displayName, loc, writtenTypeArgs);
  }

  bool hasPack = prototype.hasVariadicParam();
  if (specializer_.templateStillAbstract(sema_, genericInfo, target.typeArgs)) {
    // The substituted signature lists the fixed parameters only, so a pack
    // callee's extra arguments must not be counted against it yet.
    target.takesPack = hasPack;
    target.calleeType = specializer_.genericFunctionSignature(
        sema_, genericInfo, target.typeArgs);
    return target;
  }

  std::optional<std::vector<TypePtr>> packArgTypes;
  if (hasPack) {
    packArgTypes = splitPackArgTypes(prototype, argTypes, displayName, loc);
  }
  target.specialized = specializer_.requireGenericSpecialization(
      sema_, genericInfo, target.typeArgs, displayName, loc, packArgTypes);
  target.calleeType =
      ctx_.programInterface().getCallableType(*target.specialized);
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

void CallAnalyzer::checkExternCallAllowed(const CallableInputs& info,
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

  // Resolve the function/class name through using statements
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

  // Resolve the function name through using statements
  QualifiedName resolved = ctx_.resolveNameWithUsings(funcName);
  const std::string& lookupName = resolved.baseName;

  auto genFuncInfo = ctx_.lookupGenericFunction(lookupName);
  if (!genFuncInfo) {
    logAndThrowError("Unknown generic function '" + funcName + "'",
                     genericCall.getLocation());
  }

  if (ctx_.programInterface()
          .getDeclarationConstruction(genFuncInfo)
          .intrinsicPrototype) {
    analyzeDeclaredIntrinsicCall(genericCall, genFuncInfo);
    return;
  }

  // Store the generic function AST on the call node for codegen

  // The callee's own signature, which says whether it ends in a pack.
  const sun::ast::PrototypeAST* calleeProto =
      ctx_.programInterface().getDeclarationSyntax<FunctionAST>(genFuncInfo)
          ? &ctx_.programInterface()
                 .getDeclarationSyntax<FunctionAST>(genFuncInfo)
                 ->getProto()
          : nullptr;
  bool calleeTakesPack = calleeProto && calleeProto->hasVariadicParam();

  // A call may name only the leading type parameters — `f<i32>(x)` for
  // `f<T, U>` — and leave the rest to the arguments, as a call with no type
  // arguments does. That needs the argument types first, and so does a pack:
  // its element types are what the specialization is keyed on.
  bool argsAnalyzed = false;
  std::vector<TypePtr> argTypes;
  if (calleeTakesPack ||
      ctx_.expressionFacts().typeArguments(genericCall).size() <
          ctx_.programInterface()
              .getDeclarationPrototype(genFuncInfo)
              .getTypeParameters()
              .size()) {
    for (const auto& arg : args) {
      sema_.analyzeExpr(*arg);
    }
    // One template forwarding its own pack into another: `g<T>(args...)`.
    if (calleeTakesPack) {
      expandPackArguments(genericCall.getArgsMutable());
    }
    coercePromotedIntegerArguments(
        ctx_.expressionFacts(),
        ctx_.programInterface().getDeclarationPrototype(genFuncInfo), args);
    argTypes = ctx_.expressionFacts().arguments(args);
    argsAnalyzed = true;
    if (ctx_.expressionFacts().typeArguments(genericCall).size() <
        ctx_.programInterface()
            .getDeclarationPrototype(genFuncInfo)
            .getTypeParameters()
            .size()) {
      std::vector<TypePtr> given =
          ctx_.expressionFacts().typeArguments(genericCall);
      ctx_.expressionFacts().setTypeArguments(
          genericCall,
          sun::semantic_analysis::resolveGenericTypeArguments(
              ctx_.programInterface().getDeclarationPrototype(genFuncInfo),
              argTypes, funcName, genericCall.getLocation(), given));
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
  bool allConcrete =
      !specializer_.templateStillAbstract(sema_, genFuncInfo, typeArgs);
  DeclarationId selectedFunction;
  if (allConcrete) {
    const auto specializedFunc = specializer_.requireGenericSpecialization(
        sema_, genFuncInfo, typeArgs, funcName, genericCall.getLocation(),
        packArgTypes);
    // Fixed parameters followed by the pack's elements, so the checks below
    // line up positionally with the expanded argument list.
    expectedParamTypes = ctx_.programInterface()
                             .getCallableSignature(specializedFunc)
                             .paramTypes;
    ctx_.expressionFacts().setCalleeType(
        genericCall, ctx_.programInterface().getCallableType(specializedFunc));
    selectedFunction = specializedFunc;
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
    sema_.analysisResult().recordValue(genericCall, selectedFunction);
  }
}

void CallAnalyzer::analyzeGenericClassConstruction(
    GenericCallAST& genericCall) {
  const std::string& funcName = genericCall.getFunctionName();
  const auto& args = genericCall.getArgs();
  const auto& typeArgs = ctx_.expressionFacts().typeArguments(genericCall);

  // Resolve the class name through using statements
  QualifiedName resolved = ctx_.resolveNameWithUsings(funcName);
  const std::string& lookupName = resolved.baseName;

  if (!ctx_.lookupGenericClass(lookupName)) {
    logAndThrowError("Unknown generic class '" + funcName + "'",
                     genericCall.getLocation());
  }

  // Instantiate the generic class to get init method parameters
  std::vector<TypePtr> expectedParamTypes;
  auto specializedClass =
      specializer_.instantiateGenericClass(sema_, lookupName, typeArgs);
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
  sema_.analysisResult().recordClass(genericCall, args, specializedClass,
                                     constructor);
}

using sun::types::EnumType;

// -------------------------------------------------------------------
// Intrinsic call result resolution
// -------------------------------------------------------------------

TypePtr CallAnalyzer::resolveIntrinsicCallType(
    const GenericCallAST& genericCall) {
  const auto& typeArgs = ctx_.expressionFacts().typeArguments(genericCall);
  const std::string& funcName = genericCall.getFunctionName();

  if (funcName == "_create_interface") {
    const auto& args = genericCall.getArgs();
    if (typeArgs.size() != 1 || args.size() != 3) {
      logAndThrowError("_create_interface<I> requires owner, object and deinit",
                       genericCall.getLocation());
    }
    const auto owner = ctx_.expressionFacts().get(*(args[0]));
    const auto object = ctx_.expressionFacts().get(*(args[1]));
    if (!owner->isRawPointer() || !object->isRawPointer() ||
        !Types::Function(Types::Void(), {owner})
             ->equals(*ctx_.expressionFacts().get(*(args[2])))) {
      logAndThrowError(
          "_create_interface requires raw owner and object pointers and a "
          "matching nonthrowing cleanup function",
          genericCall.getLocation());
    }
    if (typeArgs[0]->isTypeParameter()) {
      return typeArgs[0];
    }
    if (!typeArgs[0]->isInterface()) {
      logAndThrowError("_create_interface requires an interface type",
                       genericCall.getLocation());
    }
    const auto& concrete =
        static_cast<const sun::types::RawPointerType&>(*object)
            .getPointeeType();
    if (concrete->isTypeParameter()) {
      return typeArgs[0];
    }
    if (!concrete->isClass() ||
        !static_cast<const sun::types::ClassType&>(*concrete)
             .convertibleToInterface(
                 static_cast<const sun::types::InterfaceType&>(*typeArgs[0]))) {
      logAndThrowError(
          "create_interface requires a concrete class implementing the "
          "requested dynamic interface",
          genericCall.getLocation());
    }
    return typeArgs[0];
  }

  if (funcName == "_assert_c_layout") {
    if (!ctx_.isAtModuleLevel()) {
      logAndThrowError("_assert_c_layout is only allowed at module scope",
                       genericCall.getLocation());
    }
    if (typeArgs.size() != 1 || !typeArgs[0]->isClass()) {
      logAndThrowError("_assert_c_layout requires one concrete class type",
                       genericCall.getLocation());
    }
    auto& cls = static_cast<const sun::types::ClassType&>(*typeArgs[0]);
    if (genericCall.getArgs().size() != cls.getFields().size() + 2) {
      logAndThrowError(
          "_assert_c_layout requires size, alignment and one offset per field",
          genericCall.getLocation());
    }
    for (const auto& arg : genericCall.getArgs()) {
      auto* number = dynamic_cast<const sun::ast::NumberExprAST*>(arg.get());
      if (!number || !number->isInteger() || number->isNegative() ||
          number->hasSuffix()) {
        logAndThrowError(
            "_assert_c_layout requires nonnegative integer literals",
            arg->getLocation());
      }
    }
    return Types::Void();
  }
  if (funcName == "_aligned_malloc") {
    if (typeArgs.size() != 1 || typeArgs[0]->isVoid() ||
        genericCall.getArgs().size() != 1 ||
        !ctx_.expressionFacts()
             .get(*(genericCall.getArgs()[0]))
             ->isIntegral()) {
      logAndThrowError(
          "_aligned_malloc<T> requires a storage type and one integer byte "
          "count",
          genericCall.getLocation());
    }
    return Types::RawPointer(Types::UInt8());
  }
  if (funcName == "_alignof" || funcName == "_sizeof") {
    if (typeArgs.size() != 1 || typeArgs[0]->isVoid() ||
        !genericCall.getArgs().empty()) {
      logAndThrowError(funcName + " requires one storage type and no arguments",
                       genericCall.getLocation());
    }
    return Types::Int64();
  }
  if (funcName == "_load") {
    return typeArgs.empty() ? nullptr : typeArgs[0];
  }
  if (funcName == "_store" || funcName == "_init") {
    return Types::Void();
  }
  if (funcName == "_ptr_as_raw" || funcName == "_address_of") {
    return typeArgs.empty() ? nullptr : Types::RawPointer(typeArgs[0]);
  }
  if (funcName == "_to_ref") {
    return typeArgs.empty() ? nullptr : Types::Reference(typeArgs[0]);
  }
  if (funcName == "_is") {
    return Types::Bool();
  }
  if (funcName == "_deinit") {
    return Types::Void();
  }
  if (funcName == "_enum_from_int") {
    if (typeArgs.size() != 1 ||
        (!typeArgs[0]->isTypeParameter() &&
         (!typeArgs[0]->isEnum() ||
          static_cast<EnumType*>(typeArgs[0].get())->hasPayload()))) {
      logAndThrowError("_enum_from_int<T>: T must be an enum without payloads",
                       genericCall.getLocation());
    }
    const auto& args = genericCall.getArgs();
    if (args.size() != 1 || !ctx_.expressionFacts().get(*(args[0])) ||
        (!sun::types::unwrapRef(ctx_.expressionFacts().get(*(args[0])))
              ->isIntegral() &&
         !sun::types::unwrapRef(ctx_.expressionFacts().get(*(args[0])))
              ->isTypeParameter())) {
      logAndThrowError(
          "_enum_from_int<T> requires exactly one integer argument",
          genericCall.getLocation());
    }
    auto result =
        specializer_.instantiateGenericEnum(sema_, "std.Option", {typeArgs[0]});
    if (!result) {
      logAndThrowError("_enum_from_int<T> requires the standard library",
                       genericCall.getLocation());
    }
    return result;
  }
  if (funcName == "_convert" || funcName == "_bitcast") {
    return typeArgs.empty() ? nullptr : typeArgs[0];
  }
  // _spawn hands back the context it allocated. The type is the stdlib's own
  // ThreadContext, which only exists when std.thread has been loaded — and
  // _spawn is only ever written inside std.thread, so it always has.
  if (funcName == "_spawn") {
    auto context =
        ctx_.currentScope().lookupClass(ctx_, "std.thread.ThreadContext");
    if (!context) {
      logAndThrowError(
          "_spawn requires the standard library's std.thread module",
          genericCall.getLocation());
    }
    return Types::RawPointer(context);
  }
  if (funcName == "_thread_join") {
    return typeArgs.empty() ? nullptr : typeArgs[0];
  }
  if (funcName == "_thread_join_drop") {
    return Types::Void();
  }

  logAndThrowError("Unknown intrinsic: '" + funcName + "'",
                   genericCall.getLocation());
}

// -------------------------------------------------------------------
// Generic function result resolution
// -------------------------------------------------------------------

TypePtr CallAnalyzer::resolveGenericFunctionCallType(
    const GenericCallAST& genericCall) {
  if (auto calleeType = ctx_.expressionFacts().calleeType(genericCall)) {
    return static_cast<const sun::types::FunctionType&>(*calleeType)
        .getReturnType();
  }
  const auto& typeArgs = ctx_.expressionFacts().typeArguments(genericCall);
  const std::string& funcName = genericCall.getFunctionName();
  QualifiedName resolved = ctx_.resolveNameWithUsings(funcName);
  const std::string& lookupName = resolved.baseName;

  auto genFuncInfo = ctx_.lookupGenericFunction(lookupName);
  if (!genFuncInfo) {
    logAndThrowError("Unknown generic function: '" + funcName + "'",
                     genericCall.getLocation());
  }

  // No specialization - type args contain type parameters
  // Compute return type from generic function's declared return type
  if (ctx_.programInterface()
          .getDeclarationPrototype(genFuncInfo)
          .getReturnType()
          .has_value()) {
    AnalysisContext::DeclarationScopeGuard definitionScope(ctx_, genFuncInfo);
    auto typeParams =
        sun::ast::typeParameterNames(ctx_.programInterface()
                                         .getDeclarationPrototype(genFuncInfo)
                                         .getTypeParameters());
    ctx_.enterTypeParamScope(typeParams, typeArgs);
    TypePtr returnType = resolver_.typeAnnotationToType(
        *ctx_.programInterface()
             .getDeclarationPrototype(genFuncInfo)
             .getReturnType());
    ctx_.exitScope();
    return returnType;
  }

  // No declared return type - can't infer without instantiation
  logAndThrowError("Generic function '" + funcName +
                       "' called with unresolved type parameters requires a "
                       "declared return type",
                   genericCall.getLocation());
}

bool CallAnalyzer::analyzeSpecialIntrinsicCall(CallExprAST& callExpr) {
  const auto* callee =
      dynamic_cast<const VariableReferenceAST*>(callExpr.getCallee());
  if (!callee) {
    return false;
  }
  const auto& name = callee->getName();
  checkRequiresUnsafeBlock(name, callExpr.getLocation());
  if (name == "_assert_c_target" &&
      (!ctx_.isAtModuleLevel() || callExpr.getArgs().size() != 1 ||
       callExpr.getArgs()[0]->getType() != ASTNodeType::STRING_LITERAL)) {
    logAndThrowError(
        "_assert_c_target requires one string literal at module scope",
        callExpr.getLocation());
  }
  if (name == "_target_is") {
    if (callExpr.getArgs().size() != 1 ||
        callExpr.getArgs()[0]->getType() != ASTNodeType::STRING_LITERAL) {
      logAndThrowError(
          "_target_is expects one string literal argument, e.g. "
          "_target_is(\"macos\")",
          callExpr.getLocation());
    }
    const auto& target =
        static_cast<const ast::StringLiteralAST&>(*callExpr.getArgs()[0])
            .getValue();
    if (!sun::intrinsics::isTargetPredicate(target)) {
      logAndThrowError("_target_is does not know the target '" + target +
                           "'; it accepts \"linux\", \"macos\", \"windows\", "
                           "\"x86_64\" and \"aarch64\"",
                       callExpr.getLocation());
    }
  }
  const bool userDefined =
      ctx_.lookupVariable(name) ||
      !ctx_.currentScope().getAllFunctions(ctx_, name).empty() ||
      ctx_.currentScope().lookupGenericFunction(ctx_, name);
  if (userDefined || name != "_division_overflows") {
    return false;
  }
  if (callExpr.getArgs().size() != 2) {
    logAndThrowError(name + " expects two integer operands",
                     callExpr.getLocation());
  }
  auto& left = *callExpr.getArgs()[0];
  auto& right = *callExpr.getArgs()[1];
  sema_.analyzeExpr(left);
  sema_.analyzeExpr(right);
  auto leftType = unwrapRef(ctx_.expressionFacts().get(left));
  auto rightType = unwrapRef(ctx_.expressionFacts().get(right));
  if (leftType->isIntegral()) {
    tryCoerceIntegerLiteral(ctx_.expressionFacts(), &right, leftType, false);
  }
  if (rightType->isIntegral()) {
    tryCoerceIntegerLiteral(ctx_.expressionFacts(), &left, rightType, false);
  }
  leftType = unwrapRef(ctx_.expressionFacts().get(left));
  rightType = unwrapRef(ctx_.expressionFacts().get(right));
  if ((!leftType->isIntegral() && !leftType->isTypeParameter()) ||
      (!rightType->isIntegral() && !rightType->isTypeParameter())) {
    logAndThrowError(name + " requires integer operands",
                     callExpr.getLocation());
  }
  auto numeric = sun::semantic_analysis::type_analysis::TypeInferer::numeric(
      leftType, rightType);
  auto valueType = std::get_if<TypePtr>(&numeric);
  if (!valueType) {
    logAndThrowError("Incompatible checked arithmetic operands",
                     callExpr.getLocation());
  }
  auto result = Types::Bool();
  ctx_.expressionFacts().setExpressionType(
      *(const_cast<ExprAST*>(callExpr.getCallee())),
      std::make_shared<FunctionType>(
          result, std::vector<TypePtr>{*valueType, *valueType}));
  ctx_.expressionFacts().setExpressionType(callExpr, result);

  sema_.analysisResult().recordDivisionOverflow(callExpr, *valueType);
  return true;
}

TypePtr CallAnalyzer::resolveDeclaredIntrinsicSignature(
    DeclarationId intrinsic, const std::vector<TypePtr>& arguments,
    const std::vector<TypePtr>& explicitTypes,
    std::optional<sun::support::SourceLocation> location) {
  const auto& declaration = *ctx_.programInterface()
                                 .getDeclarationConstruction(intrinsic)
                                 .intrinsicPrototype;
  const auto fixed = declaration.getArgs().size();
  if ((!declaration.hasVariadicParam() && arguments.size() != fixed) ||
      arguments.size() < fixed) {
    logAndThrowError("Function '" + declaration.getName() + "' expects " +
                         (declaration.hasVariadicParam() ? "at least " : "") +
                         std::to_string(fixed) + " arguments, got " +
                         std::to_string(arguments.size()),
                     location);
  }
  // These operations still have semantic rules beyond a substituted signature.
  if (sun::codegen::intrinsics::isIntrinsic(declaration.getName()) &&
      !sun::intrinsics::isExceptionIntrinsic(
          sun::intrinsics::getIntrinsic(declaration.getName()))) {
    logAndThrowError("Intrinsic '" + declaration.getName() +
                         "' requires explicit type arguments",
                     location);
  }
  auto types = resolveGenericTypeArguments(
      declaration, arguments, declaration.getName(), location, explicitTypes);
  return specializer_.genericFunctionSignature(sema_, intrinsic, types);
}

void CallAnalyzer::analyzeDeclaredIntrinsicCall(GenericCallAST& call,
                                                DeclarationId intrinsic) {
  std::vector<TypePtr> arguments;
  for (const auto& argument : call.getArgs()) {
    sema_.analyzeExpr(*argument);
    arguments.push_back(ctx_.expressionFacts().get(*(argument)));
  }
  auto signature = resolveDeclaredIntrinsicSignature(
      intrinsic, arguments, ctx_.expressionFacts().typeArguments(call),
      call.getLocation());
  const auto& function = static_cast<const FunctionType&>(*signature);
  sema_.expressions().checkArgumentPlaces(
      call.getArgs(), function.getParamTypes(), call.getFunctionName(),
      call.getLocation());
  validateArguments(arguments, function.getParamTypes(), false,
                    call.getFunctionName(), call.getLocation());
  ctx_.expressionFacts().setCalleeType(call, signature);
  ctx_.expressionFacts().setExpressionType(call, function.getReturnType());
  if (sun::intrinsics::isExceptionIntrinsic(
          sun::intrinsics::getIntrinsic(call.getFunctionName()))) {
    sema_.analysisResult().recordIntrinsic(call, signature);
  }
}

void CallAnalyzer::analyzeIntrinsicCall(GenericCallAST& genericCall) {
  // Intrinsics are handled at codegen time - just analyze arguments
  for (const auto& arg : genericCall.getArgs()) {
    sema_.analyzeExpr(const_cast<ExprAST&>(*arg));
  }
  // Expand any variadic pack into concrete typed args (e.g. _init<T>(p,
  // args...))
  expandPackArguments(genericCall.getArgsMutable());
  if (genericCall.getFunctionName() == "_convert" &&
      genericCall.getArgs().size() != 1) {
    logAndThrowError("_convert<T>() requires exactly one argument",
                     genericCall.getLocation());
  }
  auto resultType = resolveIntrinsicCallType(genericCall);
  ctx_.expressionFacts().setExpressionType(genericCall, resultType);
  if (genericCall.getFunctionName() == "_is") {
    if (genericCall.getArgs().size() != 1 ||
        ctx_.expressionFacts().typeArguments(genericCall).size() != 1) {
      logAndThrowError("_is<T>(value) requires exactly one argument");
    }
    sema_.analysisResult().recordTypeTest(
        genericCall,
        type_analysis::satisfies(
            ctx_.expressionFacts().get(*(genericCall.getArgs().front())),
            ctx_.expressionFacts().typeArguments(genericCall).front()));
  }
  if (genericCall.getFunctionName() == "_convert" &&
      !resultType->isTypeParameter() && !resultType->isNumeric() &&
      !resultType->isChar()) {
    logAndThrowError("_convert<T>: T must be a numeric type or char");
  }
  if (genericCall.getFunctionName() == "_ptr_as_raw") {
    if (genericCall.getArgs().size() != 1 ||
        ctx_.expressionFacts().typeArguments(genericCall).size() != 1) {
      logAndThrowError(
          "_ptr_as_raw<T>() requires one type and one pointer argument",
          genericCall.getLocation());
    }
    const auto source =
        unwrapRef(ctx_.expressionFacts().get(*(genericCall.getArgs().front())));
    if (!source->isRawPointer() && !source->isTypeParameter()) {
      logAndThrowError("_ptr_as_raw<T>() requires a raw pointer argument",
                       genericCall.getLocation());
    }
    sema_.analysisResult().recordValue(genericCall, resultType);
  }
  if (genericCall.getFunctionName() == "_address_of" ||
      genericCall.getFunctionName() == "_to_ref") {
    if (genericCall.getArgs().size() != 1 ||
        ctx_.expressionFacts().typeArguments(genericCall).size() != 1) {
      logAndThrowError(genericCall.getFunctionName() +
                       " requires one type and one argument");
    }
    sema_.analysisResult().recordRawReference(genericCall, resultType);
  }
  if (genericCall.getFunctionName() == "_load" ||
      genericCall.getFunctionName() == "_store") {
    const auto count = genericCall.getFunctionName() == "_load" ? 2u : 3u;
    if (ctx_.expressionFacts().typeArguments(genericCall).size() != 1 ||
        genericCall.getArgs().size() != count) {
      logAndThrowError(genericCall.getFunctionName() +
                       " requires one element type and " +
                       std::to_string(count) + " arguments");
    }
    const auto pointer =
        unwrapRef(ctx_.expressionFacts().get(*(genericCall.getArgs()[0])));
    const auto index =
        unwrapRef(ctx_.expressionFacts().get(*(genericCall.getArgs()[1])));
    if ((!pointer->isRawPointer() && !pointer->isTypeParameter()) ||
        (!index->isIntegral() && !index->isTypeParameter())) {
      logAndThrowError(genericCall.getFunctionName() +
                       " requires a raw pointer and an integer index");
    }
    sema_.analysisResult().recordRawMemory(
        genericCall, resultType,
        ctx_.expressionFacts().typeArguments(genericCall)[0]);
  }
  if (genericCall.getFunctionName() == "_aligned_malloc") {
    sema_.analysisResult().recordAlignedAllocation(
        genericCall, resultType,
        ctx_.expressionFacts().typeArguments(genericCall).at(0));
  }
  if (genericCall.getFunctionName() == "_sizeof" ||
      genericCall.getFunctionName() == "_alignof") {
    sema_.analysisResult().recordTypeQuery(
        genericCall, resultType,
        ctx_.expressionFacts().typeArguments(genericCall).at(0));
  }
  if (genericCall.getFunctionName() == "_convert" &&
      genericCall.getArgs().size() == 1 &&
      ctx_.expressionFacts().get(*(genericCall.getArgs().front()))->isVoid()) {
    logAndThrowError("_convert<T>: unsupported conversion");
  }
  if (genericCall.getFunctionName() == "_convert" &&
      genericCall.getArgs().size() == 1) {
    const auto source =
        unwrapRef(ctx_.expressionFacts().get(*(genericCall.getArgs().front())));
    if (resultType->isChar() || (source && source->isChar())) {
      const auto other = resultType->isChar() ? source : resultType;
      if (other && (other->isFloatingPoint() || other->isBool())) {
        logAndThrowError(
            "_convert<T>: char converts to and from the integer "
            "types only, not '" +
            other->toDisplayString() + "'");
      }
    }
  }
  if (genericCall.getFunctionName() == "_bitcast") {
    if (genericCall.getArgs().size() != 1) {
      logAndThrowError("_bitcast<T>() requires exactly 1 argument");
    }
    if (!resultType ||
        (!resultType->isNumeric() && !resultType->isRawPointer() &&
         !resultType->isTypeParameter())) {
      logAndThrowError("_bitcast<T>: T must be a numeric type or a raw_ptr");
    }
    const auto source =
        ctx_.expressionFacts().get(*(genericCall.getArgs().front()));
    if (source && !source->isTypeParameter() &&
        !resultType->isTypeParameter() &&
        source->isRawPointer() != resultType->isRawPointer()) {
      const std::string hint =
          source->isStaticPointer()
              ? "; take the data pointer out of the static_ptr with '.raw()' "
                "first"
              : "; a bitcast is numeric to numeric or raw_ptr to raw_ptr, "
                "never one to the other";
      logAndThrowError("_bitcast<T>: cannot reinterpret '" +
                       source->toDisplayString() + "' as '" +
                       resultType->toDisplayString() + "'" + hint);
    }
    if (source && source->isNumeric() && resultType->isNumeric() &&
        source->numericBitWidth() != resultType->numericBitWidth()) {
      logAndThrowError("_bitcast<T>: source and target sizes differ");
    }
    if (source && source->isBool() && resultType->isNumeric()) {
      logAndThrowError("_bitcast<T>: source and target sizes differ");
    }
  }
  if (genericCall.getFunctionName() == "_convert" ||
      genericCall.getFunctionName() == "_bitcast") {
    sema_.analysisResult().recordValue(genericCall, resultType);
  }
  // _spawn is the one intrinsic that passes its arguments on to something
  // else — the spawned lambda — so, like any other call, how each argument
  // reaches its parameter is decided here rather than in codegen. A compound
  // argument moves: the thread owns it from the moment it starts.
  if (genericCall.getFunctionName() == "_spawn") {
    recordSpawnArgumentConversions(genericCall);
  }
  if (genericCall.getFunctionName() == "_spawn" ||
      genericCall.getFunctionName() == "_thread_join" ||
      genericCall.getFunctionName() == "_thread_join_drop" ||
      genericCall.getFunctionName() == "_create_interface" ||
      genericCall.getFunctionName() == "_enum_from_int" ||
      genericCall.getFunctionName() == "_assert_c_layout") {
    if (ctx_.expressionFacts().typeArguments(genericCall).size() != 1) {
      logAndThrowError("Runtime ownership operations require one type argument",
                       genericCall.getLocation());
    }
    sema_.analysisResult().recordRuntimeOperation(
        genericCall, resultType,
        ctx_.expressionFacts().typeArguments(genericCall).front());
  }
  if (genericCall.getFunctionName() == "_init" ||
      genericCall.getFunctionName() == "_deinit") {
    const auto& arguments = genericCall.getArgs();
    if (ctx_.expressionFacts().typeArguments(genericCall).size() != 1 ||
        arguments.empty() ||
        (genericCall.getFunctionName() == "_deinit" && arguments.size() != 1)) {
      logAndThrowError(genericCall.getFunctionName() +
                           " requires one type and a pointer argument",
                       genericCall.getLocation());
    }
    const auto pointer =
        unwrapRef(ctx_.expressionFacts().get(*(arguments.front())));
    if (!pointer->isRawPointer() && !pointer->isNullPointer() &&
        !pointer->isTypeParameter()) {
      logAndThrowError(
          genericCall.getFunctionName() + " requires a raw pointer argument",
          genericCall.getLocation());
    }
  }
  // _init likewise forwards its arguments to the constructor they select.
  DeclarationId constructor;
  if (genericCall.getFunctionName() == "_init") {
    constructor = recordInitArgumentConversions(genericCall);
  }
  if (genericCall.getFunctionName() == "_init" ||
      genericCall.getFunctionName() == "_deinit") {
    sema_.analysisResult().recordScalarLifetime(
        genericCall, ctx_.expressionFacts().typeArguments(genericCall).at(0),
        constructor);
  }
}

// Argument 0 is the destination pointer and stands in for itself; the rest
// fill the parameters of the `init` overload they match. Without a matching
// class constructor, codegen reports unexpected arguments. Non-class values
// accept either no argument for zero initialization or one value of the target
// type.
DeclarationId CallAnalyzer::recordInitArgumentConversions(
    GenericCallAST& genericCall) {
  const auto& args = genericCall.getArgs();
  if (args.empty()) {
    return {};  // codegen reports the missing pointer
  }

  std::vector<TypePtr> argTypes = ctx_.expressionFacts().arguments(args);
  std::vector<TypePtr> ctorArgTypes(argTypes.begin() + 1, argTypes.end());

  const ClassMethod* init = nullptr;
  const auto& typeArgs = ctx_.expressionFacts().typeArguments(genericCall);
  if (!typeArgs.empty() && typeArgs[0] && typeArgs[0]->isClass()) {
    init = static_cast<const ClassType&>(*typeArgs[0])
               .getMethodForArgs("init", ctorArgTypes);
  }

  if (!typeArgs.empty() && typeArgs[0] && !typeArgs[0]->isClass() &&
      !typeArgs[0]->isTypeParameter()) {
    auto targetType = typeArgs[0];
    if (ctorArgTypes.size() > 1) {
      logAndThrowError("_init<T> for a non-class type takes at most one value",
                       genericCall.getLocation());
    }
    if (!ctorArgTypes.empty() && !isAssignableTo(ctorArgTypes[0], targetType)) {
      logAndThrowError("_init<T> value must be assignable to " +
                           targetType->toDisplayString(),
                       genericCall.getLocation());
    }
    std::vector<TypePtr> paramTypes{argTypes[0], targetType};
    sun::semantic_analysis::validateArguments(argTypes, paramTypes,
                                              /*cVariadic=*/false, "_init",
                                              genericCall.getLocation());
    return {};
  }

  if (init) {
    const auto* function = ctx_.currentFunctionScope();
    if (init->canThrow && !(function && function->functionCanThrow) &&
        !ctx_.currentScope().hasExceptionHandler()) {
      logAndThrowError(
          "Initializing a throwing constructor requires a try block or a "
          "throws declaration",
          genericCall.getLocation());
    }
    ctx_.expressionFacts().setTarget(genericCall, init->declarationId);
    ctx_.expressionFacts().setExpressionType(genericCall, init->returnType);
  }
  std::vector<TypePtr> paramTypes{argTypes[0]};
  for (size_t i = 0; i < ctorArgTypes.size(); ++i) {
    paramTypes.push_back(init ? init->paramTypes[i] : ctorArgTypes[i]);
  }
  sun::semantic_analysis::validateArguments(argTypes, paramTypes,
                                            /*cVariadic=*/false, "_init",
                                            genericCall.getLocation());
  return init ? init->declarationId : DeclarationId{};
}

// The callee is argument 0 and is taken apart rather than passed on, so it
// stands in for itself; everything after it fills the callee's parameters.
// F may be a lambda or a named-function value.
void CallAnalyzer::recordSpawnArgumentConversions(GenericCallAST& genericCall) {
  const auto& typeArgs = ctx_.expressionFacts().typeArguments(genericCall);
  auto* lambda = typeArgs.empty()
                     ? nullptr
                     : sun::types::tryGetType<LambdaType>(typeArgs[0]);
  auto* namedFn =
      typeArgs.empty()
          ? nullptr
          : sun::types::tryGetType<sun::types::FunctionType>(typeArgs[0]);
  if (!lambda && !namedFn) {
    logAndThrowError("_spawn<F> requires a lambda or function type argument",
                     genericCall.getLocation());
  }

  // The trampoline that runs the thread has no unwind handling, so an error
  // escaping the spawned function would take the process down mid-unwind.
  if (lambda ? lambda->requiresUnsafe() : namedFn->requiresUnsafe()) {
    logAndThrowError(
        "a spawned function must be safe to call; wrap the unsafe call in a "
        "lambda",
        genericCall.getLocation());
  }
  if (lambda ? lambda->canThrow() : namedFn->canThrow()) {
    logAndThrowError(
        "a spawned function must not throw; catch errors inside it and "
        "return them as part of its result",
        genericCall.getLocation());
  }

  const auto& args = genericCall.getArgs();
  std::vector<TypePtr> paramTypes{typeArgs[0]};
  const auto& calleeParams =
      lambda ? lambda->getParamTypes() : namedFn->getParamTypes();
  for (const auto& param : calleeParams) {
    paramTypes.push_back(param);
  }
  if (args.size() != paramTypes.size()) {
    logAndThrowError(
        "_spawn<F> takes the function and one argument per parameter it "
        "declares: " +
            std::to_string(paramTypes.size()) + " in all, got " +
            std::to_string(args.size()),
        genericCall.getLocation());
  }

  // Whatever the thread takes over cannot be used here afterwards.
  for (const auto& arg : args) {
    sema_.expressions().checkMoveSource(*arg, genericCall.getLocation());
  }
  sun::semantic_analysis::validateArguments(
      ctx_.expressionFacts().arguments(args), paramTypes, /*cVariadic=*/false,
      "_spawn", genericCall.getLocation());
}

}  // namespace sun::semantic_analysis
