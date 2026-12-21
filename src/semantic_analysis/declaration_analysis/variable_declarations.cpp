/** Checks bindings and resolves global initializer dependencies. */
#include <algorithm>
#include <memory>
#include <string>
#include <utility>

#include "ast/ast_common.h"
#include "ast/expr_ast.h"
#include "ast/reference_creation_ast.h"
#include "ast/variable_creation_ast.h"
#include "semantic_analysis/declaration_analysis/declaration_analyzer.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/globals.h"
#include "semantic_analysis/inference_result.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/type_analysis/c_abi_types.h"
#include "semantic_analysis/type_analysis/type_inferer.h"
#include "support/error.h"
#include "types/argument_compatibility.h"
#include "types/class_type.h"
#include "types/type.h"
#include "types/type_utils.h"

using sun::types::ClassType;
using sun::types::TypePtr;

using sun::ast::ASTNodeType;
using sun::ast::ExprAST;
using sun::support::logAndThrowError;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

using sun::semantic_analysis::containsCall;
using sun::semantic_analysis::isBorrowableLvalue;
using sun::types::isAssignableTo;
using sun::types::unwrapRef;

void DeclarationAnalyzer::analyzeVariableCreation(
    sun::ast::VariableCreationAST& varCreate) {
  if (isTrackedGlobal(varCreate)) {
    // An earlier use may already have analyzed this global, which gave it
    // its type
    if (!ctx_.expressionFacts().get(varCreate)) {
      analyzeGlobal(varCreate, ctx_.currentScope());
    }
    return;
  }
  analyzeVariableDeclaration(varCreate);
}

bool DeclarationAnalyzer::isTrackedGlobal(
    const sun::ast::VariableCreationAST& varCreate) {
  return ctx_.isAtModuleLevel() && ctx_.expressionFacts().hasName(varCreate) &&
         ctx_.declarationRegistry().getDeclarationId(varCreate) &&
         ctx_.declarationRegistry().findGlobal(
             ctx_.expressionFacts().name(varCreate)) ==
             ctx_.declarationRegistry().getDeclarationId(varCreate);
}

void DeclarationAnalyzer::verifyGlobalVarIsNotRepeated(
    const sun::ast::VariableCreationAST& global) const {
  auto repeated =
      std::find(globalsInProgress_.begin(), globalsInProgress_.end(), &global);
  if (repeated == globalsInProgress_.end()) {
    return;
  }
  const std::string& name = global.getName();
  std::string cycle;
  for (auto step = repeated; step != globalsInProgress_.end(); ++step) {
    cycle += (*step)->getName() + " -> ";
  }
  logAndThrowError(
      "Global variable '" + name + "' depends on itself: " + cycle + name,
      global.getLocation());
}

void DeclarationAnalyzer::analyzeGlobal(sun::ast::VariableCreationAST& global,
                                        SemanticScope& scope) {
  const auto id = ctx_.declarationRegistry().getDeclarationId(global);
  if (ctx_.declarationRegistry().getDeclarationState(id) ==
      DeclarationState::Pending) {
    resolvePendingDeclaration(global);
    if (ctx_.expressionFacts().get(global)) {
      return;
    }
  }
  const std::string& name = global.getName();
  verifyGlobalVarIsNotRepeated(global);

  // A class field or a function signature asks for its array sizes while
  // declarations are still being collected, when no function can be called
  // yet: functions are registered after the types their signatures mention.
  if (ctx_.isCollectingDeclarations() && global.getValue()) {
    if (containsCall(*global.getValue())) {
      logAndThrowError(
          "'" + name +
              "' is needed by a class field or a function signature, so its "
              "value cannot come from calling a function; write the value "
              "out, or compute it from other constants",
          global.getLocation());
    }
  }

  // The initializer belongs to the scope and file of the declaration, and to
  // no class or function, wherever the use that asked for it happens to be.
  SemanticContext::ScopeSwitchGuard scopeSwitch(ctx_, &scope);
  SemanticContext::SourceFileGuard sourceFile(ctx_, global.getSourceFileId());
  auto savedClass = ctx_.getCurrentClass();
  SemanticContext::LifetimeScopeGuard lifetimes(ctx_, false, true);
  ctx_.setCurrentClass(nullptr);
  globalsInProgress_.push_back(&global);

  /** Puts back the analysis state of the code that used the global. */
  struct Restore {
    DeclarationAnalyzer& sema;
    std::shared_ptr<sun::types::ClassType> currentClass;

    /** Restores the saved state, including when an error unwinds. */
    ~Restore() {
      sema.ctx_.setCurrentClass(currentClass);
      sema.globalsInProgress_.pop_back();
    }
  } restore{*this, std::move(savedClass)};

  analyzeVariableDeclaration(global);
  // Inside a module it is also reachable as `module.name`. A bundle's hash
  // scope is not a module the program can name.
  if (scope.getType() == ScopeType::Module &&
      !isLibraryScope(scope.scopeName)) {
    registerModuleVariable(global);
  }
}

void DeclarationAnalyzer::registerModuleVariable(
    sun::ast::VariableCreationAST& varCreate) {
  if (auto type = ctx_.expressionFacts().get(varCreate)) {
    ctx_.currentScope().declareModuleVariable(
        ctx_.expressionFacts().name(varCreate), type, varCreate.getVisibility(),
        varCreate.isConst(), varCreate.isCExtern(),
        ctx_.declarationRegistry().getDeclarationId(varCreate));
  }
}

void DeclarationAnalyzer::ensureGlobalAnalyzed(const std::string& name) {
  if (UnanalyzedGlobal global = ctx_.currentScope().findUnanalyzedGlobal(
          name, ctx_.declarationRegistry(), ctx_.expressionFacts())) {
    analyzeGlobal(*global.node, *global.scope);
  }
}

void DeclarationAnalyzer::ensureModuleGlobalAnalyzed(
    const std::string& modulePath, const std::string& name) {
  auto* moduleScope = ctx_.lookupModuleScope(modulePath);
  if (!moduleScope) {
    return;
  }
  const auto& declarations = ctx_.declarationRegistry();
  const auto* global = findVariableNode(
      declarations,
      declarations.findGlobal(QualifiedName(moduleScope->scopePath, name)));
  if (global && !ctx_.expressionFacts().get(*(global))) {
    analyzeGlobal(const_cast<sun::ast::VariableCreationAST&>(*global),
                  *moduleScope);
  }
}

void DeclarationAnalyzer::analyzeVariableDeclaration(
    sun::ast::VariableCreationAST& varCreate) {
  if (varCreate.isCExtern()) {
    analyzeExternVariable(varCreate);
    return;
  }

  TypePtr declaredType;
  const auto prepared = preparedGlobalTypes_.find(&varCreate);
  if (prepared != preparedGlobalTypes_.end()) {
    declaredType = prepared->second;
  } else if (varCreate.hasTypeAnnotation()) {
    checkAnnotationLifetimes(*varCreate.getTypeAnnotation(),
                             varCreate.getLocation());
    declaredType = sema_.typeResolver().typeAnnotationToType(
        *varCreate.getTypeAnnotation());
  }

  const auto initializerType =
      analyzeVariableInitializer(varCreate, declaredType);
  const auto type =
      resolveVariableBinding(varCreate, declaredType, initializerType);
  validateVariableStorageType(varCreate, type);

  if (prepared == preparedGlobalTypes_.end()) {
    ctx_.currentScope().declareVariable(
        varCreate.getName(), type,
        /*isParam=*/false, varCreate.isConst(),
        ctx_.declarationRegistry().getDeclarationId(varCreate));
  }
  ctx_.expressionFacts().setExpressionType(varCreate, type);
  sema_.builder().constructVariable(varCreate, type);
}

void DeclarationAnalyzer::collectSourceVariable(
    sun::ast::VariableCreationAST& variable) {
  if (!variable.hasTypeAnnotation() || ctx_.expressionFacts().get(variable) ||
      preparedGlobalTypes_.contains(&variable)) {
    return;
  }
  checkAnnotationLifetimes(*variable.getTypeAnnotation(),
                           variable.getLocation());
  const auto type =
      sema_.typeResolver().typeAnnotationToType(*variable.getTypeAnnotation());
  validateVariableStorageType(variable, type);
  const auto localId = ctx_.declarationRegistry().getDeclarationId(variable);
  ctx_.currentScope().declareVariable(variable.getName(), type, false,
                                      variable.isConst(), localId);
  ctx_.currentScope().declareModuleVariable(
      ctx_.expressionFacts().name(variable), type, variable.getVisibility(),
      variable.isConst(), false, localId);
  preparedGlobalTypes_.emplace(&variable, type);
  sema_.builder().beginVariableDeclarationConstruction(variable, type);
}

void DeclarationAnalyzer::collectExternVariable(
    sun::ast::VariableCreationAST& varCreate) {
  if (!varCreate.hasTypeAnnotation()) {
    logAndThrowError("Extern variable '" + varCreate.getName() +
                         "' requires an explicit type",
                     varCreate.getLocation());
  }

  TypePtr type =
      sema_.typeResolver().typeAnnotationToType(*varCreate.getTypeAnnotation());
  QualifiedName qualified = ctx_.expressionFacts().name(varCreate);
  ctx_.expressionFacts().setExpressionType(varCreate, type);

  auto found = ctx_.scope()->variables.find(varCreate.getName());
  if (found != ctx_.scope()->variables.end()) {
    if (!found->second.isCExtern || !found->second.type || !type ||
        !found->second.type->equals(*type)) {
      logAndThrowError("Conflicting declaration of extern variable '" +
                           varCreate.getName() + "'",
                       varCreate.getLocation());
    }
    return;
  }

  ctx_.currentScope().declareVariable(
      varCreate.getName(), type, false, false,
      ctx_.declarationRegistry().getDeclarationId(varCreate));
  ctx_.currentScope().declareModuleVariable(
      qualified, type, varCreate.getVisibility(), false, true,
      ctx_.declarationRegistry().getDeclarationId(varCreate));
  sema_.builder().constructVariable(varCreate, type);
}

void DeclarationAnalyzer::analyzeExternVariable(
    sun::ast::VariableCreationAST& varCreate) {
  if (!ctx_.isAtModuleLevel()) {
    logAndThrowError("Extern variables are only allowed at module scope",
                     varCreate.getLocation());
  }
  if (!varCreate.hasTypeAnnotation()) {
    logAndThrowError("Extern variable '" + varCreate.getName() +
                         "' requires an explicit type",
                     varCreate.getLocation());
  }
  if (varCreate.hasValue()) {
    logAndThrowError("Extern variable '" + varCreate.getName() +
                         "' cannot have an initializer",
                     varCreate.getLocation());
  }
  TypePtr type = ctx_.expressionFacts().get(varCreate);
  if (!type) {
    type = sema_.typeResolver().typeAnnotationToType(
        *varCreate.getTypeAnnotation());
    ctx_.expressionFacts().setExpressionType(varCreate, type);
  }
  if (!sun::semantic_analysis::c_abi::isValue(type)) {
    logAndThrowError("Extern variable '" + varCreate.getName() +
                         "' has type '" + type->toDisplayString() +
                         "', which has no C equivalent",
                     varCreate.getLocation());
  }
}

TypePtr DeclarationAnalyzer::analyzeVariableInitializer(
    sun::ast::VariableCreationAST& varCreate, const TypePtr& declaredType) {
  sema_.analyzeExpr(const_cast<ExprAST&>(*varCreate.getValue()), declaredType);
  TypePtr rhsType = ctx_.expressionFacts().get(*(varCreate.getValue()));

  if (varCreate.getValue()->getType() == ASTNodeType::UNSAFE_BLOCK &&
      sun::semantic_analysis::alwaysExits(ctx_.expressionFacts(),
                                          *varCreate.getValue())) {
    logAndThrowError(
        "Cannot bind '" + varCreate.getName() +
            "' to this unsafe block: it always leaves the function through a "
            "`return` or `throw`, so it never produces a value. Move the "
            "`return` out of the block.",
        varCreate.getLocation());
  }

  return rhsType;
}

bool DeclarationAnalyzer::checkVariableBorrow(
    const sun::ast::VariableCreationAST& varCreate, const TypePtr& declaredType,
    const TypePtr& rhsType) {
  if (declaredType && declaredType->isReference() && rhsType &&
      !rhsType->isReference()) {
    auto referenced =
        static_cast<sun::types::ReferenceType*>(declaredType.get())
            ->getReferencedType();
    if (referenced->isInterface() ? isAssignableTo(rhsType, declaredType)
                                  : isAssignableTo(rhsType, referenced)) {
      if (!isBorrowableLvalue(*varCreate.getValue())) {
        logAndThrowError("Cannot bind reference '" + varCreate.getName() +
                             "' to a temporary - a reference must bind a "
                             "variable, field, or array element",
                         varCreate.getLocation());
      }
      validateReferenceTarget(*varCreate.getValue(),
                              sun::types::isMutableRef(declaredType),
                              varCreate.getLocation());
      return true;
    }
  }
  return false;
}

TypePtr DeclarationAnalyzer::resolveVariableBinding(
    sun::ast::VariableCreationAST& varCreate, const TypePtr& declaredType,
    const TypePtr& rhsType) {
  const bool bindsBorrow =
      checkVariableBorrow(varCreate, declaredType, rhsType);
  if (!bindsBorrow) {
    sema_.expressions().checkMoveSource(*varCreate.getValue(),
                                        varCreate.getLocation());
  }

  if (!declaredType) {
    return rhsType;
  }
  if (!bindsBorrow &&
      !sema_.expressions().coerceAssignmentValue(
          const_cast<ExprAST&>(*varCreate.getValue()), declaredType)) {
    logAndThrowError("Cannot assign value of type '" +
                         rhsType->toDisplayString() + "' to variable '" +
                         varCreate.getName() + "' of type '" +
                         declaredType->toDisplayString() + "'",
                     varCreate.getLocation());
  }
  return declaredType;
}

void DeclarationAnalyzer::validateVariableStorageType(
    const sun::ast::VariableCreationAST& varCreate, const TypePtr& type) {
  if (type && sun::types::unwrapRef(type)->isVoid()) {
    logAndThrowError(
        varCreate.hasTypeAnnotation()
            ? "Variable '" + varCreate.getName() + "' cannot have type 'void'"
            : "Cannot infer a type for variable '" + varCreate.getName() +
                  "': the value assigned to it produces no result",
        varCreate.getLocation());
  }

  validateTypeParameter(type, varCreate);

  if (ctx_.isAtModuleLevel() && sun::types::typeIsFrameCarrying(type)) {
    logAndThrowError(
        "a module-level variable cannot have the frame-carrying type '" +
            type->toDisplayString() +
            "' - it can hold a lambda whose captured environment lives in a "
            "stack frame, and the global would outlive that frame",
        varCreate.getLocation());
  }
}

void DeclarationAnalyzer::validateReferenceTarget(
    const ExprAST& target, bool isMutable,
    const sun::support::SourceLocation& location) {
  sema_.expressions().validateBorrowTarget(target, location);
  if (isMutable) {
    sema_.expressions().requireMutablePlace(
        target, "take a mutable reference to", location);
  }
}

void DeclarationAnalyzer::analyzeReferenceCreation(
    sun::ast::ReferenceCreationAST& refCreate) {
  // Analyze the target expression
  sema_.analyzeExpr(const_cast<ExprAST&>(*refCreate.getTarget()));

  validateReferenceTarget(*refCreate.getTarget(), refCreate.isMutable(),
                          refCreate.getLocation());
  // Determine the type of the referenced expression. Rebinding through
  // another reference borrows the same referent, not the reference.
  TypePtr targetType = unwrapRef(
      requireResolvedType(ctx_.expressionFacts(), *refCreate.getTarget()));
  // Create reference type: ref(T) or const ref(T)
  TypePtr refType = requireInferredType(
      sun::semantic_analysis::type_analysis::TypeInferer::reference(
          targetType, refCreate.isMutable()),
      refCreate.getLocation(), "Cannot determine reference target type");
  // Declare the reference variable
  ctx_.currentScope().declareVariable(
      refCreate.getName(), refType, false, false,
      ctx_.declarationRegistry().getDeclarationId(refCreate));
  // Set the resolved type
  ctx_.expressionFacts().setExpressionType(refCreate, refType);
  sema_.builder().constructReference(refCreate, refType);
}

}  // namespace sun::semantic_analysis
