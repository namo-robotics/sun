/** @file Checks callable bodies after establishing their parameter and lifetime
 * scopes. */
#include "semantic_analysis/body_analysis/body_analyzer.h"

#include <cstddef>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ast/block_expr_ast.h"
#include "ast/function_ast.h"
#include "ast/lambda_ast.h"
#include "ast/prototype_ast.h"
#include "ast/return_expr_ast.h"
#include "semantic_analysis/declaration_analysis/declaration_rules.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/symbol_names.h"
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "support/error.h"
#include "types/class_type.h"
#include "types/type.h"
#include "types/type_factory.h"

using sun::types::TypePtr;

using sun::ast::BlockExprAST;
using sun::ast::PrototypeAST;
using sun::support::logAndThrowError;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

/** Keeps callable definition-state tracking local to body analysis. */
namespace {
/** Tracks a callable definition while its body is checked.
 * For example, an unknown name in a function body leaves its declaration
 * Failed. Successful checking leaves completion to the semantic record builder.
 * Template validation leaves declaration state unchanged.
 */
class DefinitionGuard {
 public:
  /** Begin definition tracking when semantic construction is enabled.
   * For example, a prepared method transitions from Declared to Defining.
   * @param registry Registry that outlives this guard.
   * @param declarationId Callable whose signature has been resolved.
   * @param constructsDefinition Whether checking constructs a semantic definition.
   */
  DefinitionGuard(DeclarationRegistry& registry, DeclarationId declarationId,
                  bool constructsDefinition)
      : registry_(registry),
        declarationId_(declarationId),
        constructsDefinition_(constructsDefinition),
        exceptionCount_(std::uncaught_exceptions()) {
    if (!constructsDefinition_) {
      return;
    }
    registry_.setDeclarationState(declarationId_, DeclarationState::Defining);
  }

  /** Record failure during unwinding without replacing the original error. */
  ~DefinitionGuard() {
    if (constructsDefinition_ &&
        std::uncaught_exceptions() > exceptionCount_ &&
        registry_.getDeclarationState(declarationId_) ==
            DeclarationState::Defining) {
      registry_.setDeclarationState(declarationId_, DeclarationState::Failed);
    }
  }

  /** Keep failure tracking owned by one analysis scope. */
  DefinitionGuard(const DefinitionGuard&) = delete;
  /** Prevent transferring tracking between existing analysis scopes. */
  DefinitionGuard& operator=(const DefinitionGuard&) = delete;

 private:
  DeclarationRegistry& registry_;
  DeclarationId declarationId_;
  bool constructsDefinition_;
  int exceptionCount_;
};
}  // namespace

void BodyAnalyzer::analyzeBlock(BlockExprAST& block) {
  for (const auto& expression : block.getBody()) {
    sema_.analyzeExpr(*expression);
  }
  sema_.builder().constructBlock(block);
}

/**
 * Sun has no implicit returns: a function whose signature promises a value
 * must leave through an explicit `return` on every path. Checked
 * after the body is analyzed, so match discriminants carry their types.
 */
static void checkAllPathsReturn(const ExpressionFacts& expressionFacts,
                                const PrototypeAST& proto,
                                const BlockExprAST& body,
                                const TypePtr& returnType,
                                const sun::support::SourceLocation& loc) {
  if (!returnType || returnType->isVoid()) {
    return;
  }
  if (sun::semantic_analysis::alwaysExits(expressionFacts, body)) {
    return;
  }
  const std::string name =
      proto.getName().empty() ? "lambda" : "'" + proto.getName() + "'";
  logAndThrowError("Function " + name +
                       " can reach the end of its body without a value: " +
                       "it must end in a `return` on every path. Sun has no "
                       "implicit returns.",
                   loc);
}

void BodyAnalyzer::analyzeFunction(sun::ast::FunctionAST& func) {
  PrototypeAST& proto = const_cast<PrototypeAST&>(func.getProto());

  if (!requiresFunctionBodyAnalysis(func)) {
    return;
  }

  sema_.requireBodyAnalysisAllowed(func);
  DefinitionGuard definition(
      ctx_.declarationRegistry(),
      ctx_.declarationRegistry().getDeclarationId(func),
      sema_.builder().constructionEnabled());

  // Format the function signature for scope diagnostics.
  std::string funcSig = sun::semantic_analysis::formatFunctionSignature(
      ctx_.expressionFacts().name(proto).display(),
      ctx_.state().prototypes.get(proto).getResolvedParamTypes());

  const auto scopeReturnType = resolveFunctionBodyReturnType(func);
  ctx_.enterFunctionScope(funcSig, ctx_.expressionFacts().name(proto),
                          proto.canThrow(), scopeReturnType);

  declareReceiver(func);

  declareGenericParameters(proto);

  // Field defaults see the definition scope and this, before parameters exist.
  {
    SemanticContext::LifetimeScopeGuard lifetimes(
        ctx_, ctx_.getCurrentClass() != nullptr);
    analyzeFieldInitializers(func);
  }

  declareParameters(proto);
  declareCaptures(proto);

  // Analyze the function body. The signature's lifetime names stay active
  // so annotations inside the body (locals, lambdas) can use them.
  {
    SemanticContext::LifetimeScopeGuard lifetimes(ctx_);
    for (const auto& lp : proto.getLifetimeParameters()) {
      ctx_.declareLifetime(lp.name);
    }
    SemanticContext::LifetimeScopeGuard receiverLifetime(
        ctx_, ctx_.getCurrentClass() != nullptr);
    analyzeFunctionStatements(func);
  }

  // No implicit returns: a non-void signature must be met by an explicit
  // return (or throw) on every path. Moon stubs carry no body to check.
  if (!ctx_.isInMoonScope()) {
    checkAllPathsReturn(ctx_.expressionFacts(), proto, func.getBody(),
                        scopeReturnType, func.getLocation());
  }

  ctx_.exitScope();
}

bool BodyAnalyzer::requiresFunctionBodyAnalysis(
    const sun::ast::FunctionAST& func) {
  const auto& proto = func.getProto();
  rejectRefEnvReturnType(proto.getReturnType(), func.getLocation(),
                         /*allowNamed=*/true);

  // Lifetime names in the signature must be declared; 'this needs a class
  {
    SemanticContext::LifetimeScopeGuard lifetimes(
        ctx_, ctx_.getCurrentClass() != nullptr);
    sema_.declarations().checkSignatureLifetimes(proto, func.getLocation());
  }

  // For extern functions (no body), just validate and return
  if (func.isExtern()) {
    if (!proto.hasReturnType()) {
      logAndThrowError("Extern function '" + proto.getName() +
                           "' must have an explicit return type",
                       func.getLocation());
    }
    if (func.isCExtern()) {
      validateExternSignature(ctx_.state().prototypes, func);
    }
    return false;
  }

  // Compiled declarations may carry an empty block instead of a null body.
  // There are no statements or return paths to recheck in an imported stub.
  if (ctx_.isInMoonScope() && func.getBody().getBody().empty()) {
    return false;
  }

  // A pack's arity and types come from the call site, so a template body
  // holding one has nothing concrete to check yet. Each specialization is
  // prepared on instantiation and checked by the specialization body pass.
  if (proto.hasVariadicParam()) {
    return false;
  }

  // Sun has no va_arg, so C varargs are only meaningful on an extern
  // declaration where the callee is C code.
  if (proto.isCVariadic()) {
    logAndThrowError(
        "C varargs ('...') are only allowed on 'extern function' "
        "declarations; '" +
            proto.getName() + "' has a body",
        func.getLocation());
  }

  return true;
}

TypePtr BodyAnalyzer::resolveFunctionBodyReturnType(
    const sun::ast::FunctionAST& func) {
  const auto& proto = func.getProto();
  // Return type for return-position inference. Some paths (class method
  // pass 2) reach here before the proto's resolved return type is applied;
  // resolve the annotation in the current scope (type parameter bindings for
  // specialized classes are active here).
  TypePtr scopeReturnType =
      ctx_.state().prototypes.get(proto).getResolvedReturnType();
  if (!scopeReturnType && proto.hasReturnType() && !proto.isGeneric()) {
    scopeReturnType =
        sema_.typeResolver().typeAnnotationToType(*proto.getReturnType());
  }

  if (ctx_.getCurrentClass() && proto.getName() == "init" && scopeReturnType &&
      !scopeReturnType->isVoid()) {
    logAndThrowError(
        "Constructors cannot return values; use throws for failures",
        func.getLocation());
  }
  if (func.isTest() && (!scopeReturnType || !scopeReturnType->isVoid())) {
    logAndThrowError(
        "Test functions return void and report failures by throwing",
        func.getLocation());
  }

  if (proto.isConstMethod()) {
    scopeReturnType = sema_.typeResolver().createConstView(scopeReturnType);
  }
  return scopeReturnType;
}

void BodyAnalyzer::declareReceiver(const sun::ast::FunctionAST& func) {
  const auto& proto = func.getProto();
  // Declare 'this' for methods (when we're inside a class context); it is
  // immutable inside a const method
  if (ctx_.getCurrentClass()) {
    ctx_.currentScope().declareVariable("this", ctx_.getCurrentClass(),
                                        /*isParam=*/true,
                                        /*isConst=*/proto.isConstMethod(),
                                        sema_.builder().semanticReceiver(func));
  }
}

void BodyAnalyzer::declareGenericParameters(const PrototypeAST& proto) {
  // If this is a generic function/method, bind each type parameter to itself
  // so the body can be analyzed before any specialization exists. The binding
  // carries the parameter's constraint, which is what lets `<T: IShape>` reach
  // IShape's members on a value of type T (see inferMemberAccessType).
  if (proto.isGeneric()) {
    std::vector<std::string> typeParams;
    std::vector<TypePtr> typeParamTypes;
    for (size_t i = 0; i < proto.getTypeParameters().size(); ++i) {
      const auto& tp = proto.getTypeParameters()[i];
      typeParams.push_back(tp.name);
      typeParamTypes.push_back(sun::semantic_analysis::makeTypeParameter(
          tp, ctx_.state().declarationRegistry,
          ctx_.declarationRegistry()
              .getDeclarationIdentity(proto)
              .typeParameters.at(i)));
    }
    ctx_.currentScope().declareTypeParameters(typeParams, typeParamTypes);
  }
}

void BodyAnalyzer::declareParameters(const PrototypeAST& proto,
                                     const std::vector<TypePtr>* resolved) {
  // Declare parameters
  for (size_t i = 0; i < proto.getArgs().size(); ++i) {
    const auto& [argName, argType] = proto.getArgs()[i];
    TypePtr paramType =
        resolved ? resolved->at(i)
                 : sema_.typeResolver().typeAnnotationToType(argType);
    ctx_.currentScope().declareVariable(
        argName, paramType, true, false,
        ctx_.declarationRegistry().getDeclarationIdentity(proto).parameters.at(
            i));
  }
}

void BodyAnalyzer::declareCaptures(const PrototypeAST& proto) {
  // Add captured variables to scope (so nested functions can see them),
  // marked as captures so mutation checks and nested capture lists can
  // distinguish them from ordinary locals
  for (const auto& cap : ctx_.state().prototypes.get(proto).getCaptures()) {
    ctx_.currentScope().declareVariable(cap.name, cap.type, false, cap.isConst,
                                        cap.declarationId);
    if (VariableInfo* vi = ctx_.currentScope().lookupVariable(cap.name)) {
      vi->captureKind = cap.kind;
      vi->isConst = cap.isConst;
    }
  }
}

void BodyAnalyzer::analyzeFieldInitializers(
    const sun::ast::FunctionAST& function) {
  const auto& statements = function.getBody().getBody();
  for (size_t i = 0; i < function.getFieldInitializerCount(); ++i) {
    sema_.analyzeExpr(*statements.at(i));
  }
}

void BodyAnalyzer::analyzeFunctionStatements(
    const sun::ast::FunctionAST& function) {
  const auto& statements = function.getBody().getBody();
  for (size_t i = function.getFieldInitializerCount(); i < statements.size();
       ++i) {
    sema_.analyzeExpr(*statements[i]);
  }
}

void BodyAnalyzer::analyzeLambda(sun::ast::LambdaAST& lambda) {
  sema_.requireBodyAnalysisAllowed(lambda);
  PrototypeAST& proto = const_cast<PrototypeAST&>(lambda.getProto());

  // Enter function scope (empty signature - lambdas are anonymous)
  // Nested functions in lambdas will still get outer function prefixes
  // Pass canThrow flag from the lambda's prototype
  ctx_.enterFunctionScope(
      "", sun::semantic_analysis::QualifiedName(), proto.canThrow(),
      ctx_.state().prototypes.get(proto).getResolvedReturnType());

  // Lambdas don't have type parameters (no generic lambdas)

  declareParameters(proto);
  declareCaptures(proto);

  // Keep the lambda's lifetime binders active for annotations nested in
  // its body, just as a named function does.
  {
    SemanticContext::LifetimeScopeGuard lifetimes(ctx_);
    for (const auto& lp : proto.getLifetimeParameters()) {
      ctx_.declareLifetime(lp.name);
    }
    analyzeBlock(const_cast<BlockExprAST&>(lambda.getBody()));
  }

  // Same rule as named functions: no implicit returns
  checkAllPathsReturn(
      ctx_.expressionFacts(), proto, lambda.getBody(),
      ctx_.state().prototypes.get(proto).getResolvedReturnType(),
      lambda.getLocation());

  ctx_.exitScope();
}

// Analyze one (cloned) method body of a specialized class. The caller has
// entered the specialized class's scope inside the template's definition
// scope, so the body sees exactly the names the template was written against.
void BodyAnalyzer::analyzeMethodWithBindings(
    sun::ast::FunctionAST& methodFunc,
    std::shared_ptr<sun::types::ClassType> classType,
    const std::vector<std::string>& typeParams,
    const std::vector<TypePtr>& typeArgs) {
  sema_.requireBodyAnalysisAllowed(methodFunc);
  SemanticContext::SourceFileGuard sourceFile(ctx_,
                                              methodFunc.getSourceFileId());
  // Step 2: Set up scope with type parameter bindings (only if needed)
  // For generic class methods, type bindings are already in the Class scope
  bool needsTypeParamScope =
      !typeParams.empty() && typeParams.size() == typeArgs.size();
  if (needsTypeParamScope) {
    ctx_.enterTypeParamScope(typeParams, typeArgs);
  }

  // Step 3: Set class context for 'this' member access resolution
  auto savedClass = ctx_.getCurrentClass();
  if (classType) {
    ctx_.setCurrentClass(classType);
  }

  // Step 4: Enter method scope and declare 'this' parameter
  // Compute method signature with substituted param types for nested function
  // qualification
  const auto& proto = methodFunc.getProto();
  std::vector<TypePtr> substitutedParamTypes;
  for (const auto& [argName, argType] : proto.getArgs()) {
    substitutedParamTypes.push_back(
        sema_.typeResolver().typeAnnotationToType(argType));
  }
  std::string methodSig = sun::semantic_analysis::formatFunctionSignature(
      proto.getName(), substitutedParamTypes);
  // Resolve the return type under the active bindings so return-position
  // inference (e.g. `return Option.None;`) has the expected type
  TypePtr methodReturnType;
  if (proto.hasReturnType()) {
    methodReturnType =
        sema_.typeResolver().typeAnnotationToType(*proto.getReturnType());
  }
  FunctionInfo signature{
      methodReturnType ? methodReturnType : sun::types::Types::Void(),
      substitutedParamTypes,
      {}};
  signature.declarationId =
      ctx_.declarationRegistry().getDeclarationId(methodFunc);
  signature.canThrow = proto.canThrow();
  sema_.builder().beginFunctionDeclarationConstruction(methodFunc, signature);
  sema_.builder().beginFunctionConstruction(methodFunc);
  DefinitionGuard definition(
      ctx_.declarationRegistry(),
      ctx_.declarationRegistry().getDeclarationId(methodFunc),
      sema_.builder().constructionEnabled());

  // A const method body sees the const view of its return type
  if (proto.isConstMethod()) {
    methodReturnType = sema_.typeResolver().createConstView(methodReturnType);
  }
  ctx_.enterFunctionScope(
      methodSig, classType->getQualifiedName().memberNamed(proto.getName()),
      proto.canThrow(), methodReturnType);
  if (classType) {
    ctx_.currentScope().declareVariable(
        "this", classType, /*isParam=*/true,
        /*isConst=*/proto.isConstMethod(),
        sema_.builder().semanticReceiver(methodFunc));
  }

  ctx_.expressionFacts().clearTree(methodFunc.getBody());
  analyzeFieldInitializers(methodFunc);

  declareParameters(proto, &substitutedParamTypes);

  if (proto.getName() == "init" && methodReturnType &&
      !methodReturnType->isVoid()) {
    logAndThrowError(
        "Constructors cannot return values; use throws for failures",
        methodFunc.getLocation());
  }

  // Analyze the source body after its parameters are in scope.
  analyzeFunctionStatements(methodFunc);

  if (proto.getName() == "init" && methodReturnType &&
      !methodReturnType->isVoid()) {
    if (!sun::semantic_analysis::alwaysExits(ctx_.expressionFacts(),
                                             methodFunc.getBody())) {
      auto success = std::make_unique<sun::ast::ReturnExprAST>();
      success->setLocation(methodFunc.getLocation());
      analyzeReturnExpr(*success);
      const_cast<BlockExprAST&>(methodFunc.getBody())
          .addExpression(std::move(success));
    }
  }

  sema_.builder().constructBlock(methodFunc.getBody());
  sema_.builder().finishFunctionConstruction(methodFunc);

  // Step 7: Pop scopes and restore context
  ctx_.exitScope();  // method scope
  if (needsTypeParamScope) {
    ctx_.exitScope();  // type param scope
  }
  ctx_.setCurrentClass(savedClass);
}

}  // namespace sun::semantic_analysis
