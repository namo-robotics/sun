#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "ast/ast_common.h"
#include "ast/expr_ast.h"
#include "ast/variable_reference_ast.h"
#include "intrinsics/intrinsic.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/semantic_scope.h"
#include "support/error.h"
#include "types/argument_compatibility.h"
#include "types/class_type.h"
#include "types/function_type.h"
#include "types/lambda_type.h"
#include "types/type.h"
#include "types/type_cast.h"
/** Resolves compiler intrinsics without putting their special rules in ordinary
 * call analysis. */
#include "codegen/intrinsics/intrinsics.h"
#include "semantic_analysis/call_analysis/argument_conversion.h"
#include "semantic_analysis/call_analysis/call_analyzer.h"
#include "semantic_analysis/generic_analysis/generic_type_arguments.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/type_analysis/type_inferer.h"
#include "semantic_analysis/type_analysis/type_rules.h"
#include "semantic_analysis/type_analysis/type_traits.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

/** Checks intrinsic contracts and syntax-dependent compiler operations. */
namespace sun::semantic_analysis {
using sun::ast::ASTNodeType;
using sun::ast::ExprAST;
using sun::ast::VariableReferenceAST;
using sun::semantic_analysis::type_analysis::tryCoerceIntegerLiteral;
using sun::support::logAndThrowError;
using sun::types::FunctionType;
using sun::types::TypePtr;
using sun::types::Types;
using sun::types::unwrapRef;

using sun::types::ClassMethod;
using sun::types::ClassType;
using sun::types::isAssignableTo;
using sun::types::LambdaType;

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
  const bool userDefined = ctx_.currentScope().lookupVariable(name) ||
                           !ctx_.currentScope().getAllFunctions(name).empty() ||
                           ctx_.currentScope().lookupGenericFunction(name);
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

  sema_.builder().constructDivisionOverflow(callExpr, *valueType);
  return true;
}

TypePtr CallAnalyzer::resolveDeclaredIntrinsicSignature(
    const GenericFunctionInfo& intrinsic, const std::vector<TypePtr>& arguments,
    const std::vector<TypePtr>& explicitTypes,
    std::optional<sun::support::SourceLocation> location) {
  const auto& declaration = *intrinsic.intrinsicPrototype;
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
      intrinsic, arguments, declaration.getName(), location, explicitTypes);
  return generics_.genericFunctionSignature(intrinsic, types);
}

void CallAnalyzer::analyzeDeclaredIntrinsicCall(
    GenericCallAST& call, const GenericFunctionInfo& intrinsic) {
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
    sema_.builder().constructIntrinsic(call, signature);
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
    sema_.builder().constructTypeTest(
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
    sema_.builder().constructValue(genericCall, resultType);
  }
  if (genericCall.getFunctionName() == "_address_of" ||
      genericCall.getFunctionName() == "_to_ref") {
    if (genericCall.getArgs().size() != 1 ||
        ctx_.expressionFacts().typeArguments(genericCall).size() != 1) {
      logAndThrowError(genericCall.getFunctionName() +
                       " requires one type and one argument");
    }
    sema_.builder().constructRawReference(genericCall, resultType);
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
    sema_.builder().constructRawMemory(
        genericCall, resultType,
        ctx_.expressionFacts().typeArguments(genericCall)[0]);
  }
  if (genericCall.getFunctionName() == "_aligned_malloc") {
    sema_.builder().constructAlignedAllocation(
        genericCall, resultType,
        ctx_.expressionFacts().typeArguments(genericCall).at(0));
  }
  if (genericCall.getFunctionName() == "_sizeof" ||
      genericCall.getFunctionName() == "_alignof") {
    sema_.builder().constructTypeQuery(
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
    sema_.builder().constructValue(genericCall, resultType);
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
    sema_.builder().constructRuntimeOperation(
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
    sema_.builder().constructScalarLifetime(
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
