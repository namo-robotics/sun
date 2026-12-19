/** Resolves call results and validates builtin call contracts. */
#include <string>

#include "ast/ast_common.h"
#include "ast/number_expr_ast.h"
#include "semantic_analysis/call_analysis/call_analyzer.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/error.h"
#include "types/enum_type.h"
#include "types/interface_type.h"
#include "types/pointer_types.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

using sun::support::logAndThrowError;

/** Resolves calls using the active semantic session. */
namespace sun::semantic_analysis {
using sun::types::EnumType;
using sun::types::TypePtr;
using sun::types::Types;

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
    auto result = generics_.instantiateGenericEnum("std.Option", {typeArgs[0]});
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
    auto context = ctx_.scope()->lookupClass("std.thread.ThreadContext");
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

  auto* genFuncInfo = ctx_.lookupGenericFunction(lookupName);
  if (!genFuncInfo) {
    logAndThrowError("Unknown generic function: '" + funcName + "'",
                     genericCall.getLocation());
  }

  // No specialization - type args contain type parameters
  // Compute return type from generic function's declared return type
  if (genFuncInfo->returnType.has_value()) {
    SemanticContext::ScopeSwitchGuard definitionScope(
        ctx_, SemanticContext::definitionScopeOf(*genFuncInfo));
    SemanticContext::SourceFileGuard definitionFile(
        ctx_, genFuncInfo->AST->getSourceFileId());
    auto typeParams = sun::ast::typeParameterNames(genFuncInfo->typeParameters);
    ctx_.enterTypeParamScope(typeParams, typeArgs);
    TypePtr returnType =
        resolver_.typeAnnotationToType(*genFuncInfo->returnType);
    ctx_.exitScope();
    return returnType;
  }

  // No declared return type - can't infer without instantiation
  logAndThrowError("Generic function '" + funcName +
                       "' called with unresolved type parameters requires a "
                       "declared return type",
                   genericCall.getLocation());
}

}  // namespace sun::semantic_analysis
