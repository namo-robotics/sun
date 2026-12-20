/** Checks class definitions within the semantic session. */
#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/class_definition_ast.h"
#include "ast/member_assignment_ast.h"
#include "ast/prototype_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/class_analysis/class_analyzer.h"
#include "semantic_analysis/class_analysis/field_initialization.h"
#include "semantic_analysis/declaration_analysis/declaration_rules.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_scope.h"
#include "support/error.h"
#include "types/class_type.h"
#include "types/type.h"
#include "types/type_factory.h"

using sun::ast::PrototypeAST;
using sun::support::logAndThrowError;
using sun::types::TypePtr;
using sun::types::Types;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
void ClassAnalyzer::mergeSourcePartialClass(
    sun::ast::ClassDefinitionAST& extension) {
  if (!extension.isPartial() || extension.isPrecompiled()) {
    return;
  }
  if (mergedSourceExtensions_.contains(&extension)) {
    return;
  }

  // Find the primary class definition through its registered type.
  const auto classType = ctx_.lookupClass(extension.getName());
  if (!classType) {
    return;
  }
  const auto classDeclarationId = classType->getDeclarationId();
  const auto definitionEntry = ctx_.classDefinitions.find(classDeclarationId);
  if (definitionEntry == ctx_.classDefinitions.end()) {
    return;
  }

  const auto& primaryDefinition = definitionEntry->second;
  auto& primaryClass = *primaryDefinition.node;

  // Imported and cross-module extensions use their existing merge path.
  if (primaryClass.isPrecompiled()) {
    return;
  }
  if (primaryDefinition.scope != ctx_.scope()) {
    return;
  }

  if (classType->isException()) {
    logAndThrowError("Partial classes cannot extend exception declarations",
                     extension.getLocation());
  }

  appendExtensionMethods(primaryClass, extension);
  ctx_.expressionFacts().setTarget(extension, classDeclarationId);
  mergedSourceExtensions_.insert(&extension);
}

void ClassAnalyzer::prepareClassContract(
    sun::ast::ClassDefinitionAST& classDef,
    const std::shared_ptr<sun::types::ClassType>& classType) {
  const auto id = classType->getDeclarationId();
  if (preparedClassContracts_.contains(id)) {
    return;
  }
  SemanticContext::SourceFileGuard file(ctx_, classDef.getSourceFileId());
  SemanticContext::LocationGuard location(ctx_, classDef.getLocation());
  SemanticContext::ScopeSwitchGuard scope(ctx_, ctx_.scope());
  const auto previousClass = ctx_.getCurrentClass();
  ctx_.setCurrentClass(classType);
  auto restoreClass =
      llvm::make_scope_exit([&] { ctx_.setCurrentClass(previousClass); });
  ctx_.enterClassScope(ctx_.expressionFacts().name(classDef));
  SemanticContext::LifetimeScopeGuard lifetimes(ctx_);
  for (const auto& lifetime : classDef.getLifetimeParameters()) {
    ctx_.declareLifetime(lifetime.name);
  }
  sema_.interfaces().validateInterfaceImplementation(classDef, classType);
  sema_.builder().constructClassDefinition(classType, &classDef);
  sema_.builder().completeClassContracts(id);
  preparedClassContracts_.insert(id);
}

void ClassAnalyzer::analyzeClassDefinition(
    sun::ast::ClassDefinitionAST& classDef) {
  const std::string& baseName = classDef.getName();

  // Partial classes: add methods to the primary class.
  if (classDef.isPartial()) {
    analyzePartialClass(classDef, classDef);
    return;
  }

  const QualifiedName& qualifiedClass = ctx_.expressionFacts().name(classDef);

  validateClassDeclaration(classDef);

  if (registerClassTemplate(classDef)) {
    return;
  }

  const auto classType = registerClassShape(classDef);
  mergePendingExtensions(classDef);
  prepareClassContract(classDef, classType);

  // Save old class context and set new one
  auto savedClass = ctx_.getCurrentClass();
  ctx_.setCurrentClass(classType);

  // Enter a Class scope to contain all method scopes in the tree
  ctx_.enterClassScope(qualifiedClass);

  // The class's lifetime names are usable in every member signature
  {
    SemanticContext::LifetimeScopeGuard lifetimes(ctx_);
    for (const auto& lp : classDef.getLifetimeParameters()) {
      ctx_.declareLifetime(lp.name);
    }

    declareClassMethods(classDef, classType);
    analyzeClassMethods(classDef, classType);
    checkClassConstructors(classDef, classType);
  }
  ctx_.exitScope();  // Class scope

  // Restore old class context
  ctx_.setCurrentClass(savedClass);

  // Track symbol for redefinition detection
  ctx_.declarations().noteDeclared(baseName, ctx_.scope());

  // Store primary AST for partial class merging (if a partial appears
  // later)
  ctx_.currentScope().declareClassDefinition(baseName, classDef);

  // Set resolved type to the class type so codegen can get the qualified
  // name
  ctx_.expressionFacts().set(classDef, classType);
  sema_.builder().constructClassDefinition(classType);
  sema_.builder().completeClassContracts(classType->getDeclarationId());
}

bool ClassAnalyzer::registerClassTemplate(
    sun::ast::ClassDefinitionAST& classDef) {
  const auto& baseName = classDef.getName();
  const auto& qualifiedClass = ctx_.expressionFacts().name(classDef);
  // Register in generic class table if this is a generic class or has
  // generic methods (needed for instantiateGenericMethod to find the def)
  if (classDef.isGeneric() || classDef.hasGenericMethods()) {
    GenericClassInfo genericInfo;
    genericInfo.declarationId =
        ctx_.declarationRegistry().getDeclarationId(classDef);
    genericInfo.AST = &classDef;
    genericInfo.typeParameters = classDef.getTypeParameters();
    genericInfo.definitionScope = ctx_.scope()->shared_from_this();
    genericInfo.qualifiedName = qualifiedClass;
    ctx_.currentScope().declareGenericClass(baseName, genericInfo);

    // Generic class templates are not analyzed further until instantiated
    if (classDef.isGeneric()) {
      ctx_.expressionFacts().set(classDef, Types::Void());
      return true;
    }
  }

  return false;
}

std::shared_ptr<sun::types::ClassType> ClassAnalyzer::registerClassShape(
    sun::ast::ClassDefinitionAST& classDef) {
  const auto& baseName = classDef.getName();
  const auto& qualifiedClass = ctx_.expressionFacts().name(classDef);
  // Create the class type with the qualified name
  auto classType = ctx_.types()->getClass(
      ctx_.declarationRegistry().getDeclarationId(classDef), qualifiedClass);

  // Record language-level storage constraints before analyzing class members.
  classType->setException(classDef.isException());
  classType->setPacked(classDef.isPacked());
  classType->setAlignment(classDef.getAlignment());
  classType->setVisibility(classDef.getVisibility());
  classType->setLifetimeParams(
      sun::ast::lifetimeParameterNames(classDef.getLifetimeParameters()));

  // Register the class BEFORE processing fields to allow self-referential
  // types (e.g., var next: raw_ptr<Node> inside class Node)
  ctx_.currentScope().declareClass(baseName, classType);

  // Fields and method signatures are normally registered by the
  // declaration pre-pass (registerClassShape); classes analyzed outside a
  // pre-passed block register them here.
  bool shapeRegistered = ctx_.declarations().hasClassShape(
      ctx_.declarationRegistry().getDeclarationId(classDef));
  if (!shapeRegistered) {
    sema_.declarations().registerClassShape(classDef, qualifiedClass,
                                            classType);
  }

  // Inherit interface fields BEFORE analyzing methods
  // This adds interface fields to the class, which methods may access
  sema_.interfaces().inheritInterfaceFields(classDef, classType);

  return classType;
}

void ClassAnalyzer::validateClassDeclaration(
    const sun::ast::ClassDefinitionAST& classDef) {
  const auto& baseName = classDef.getName();
  // Forbid redefinition of a class in the same scope
  if (ctx_.declarations().isDeclared(baseName, ctx_.scope())) {
    logAndThrowError("Redefinition of class '" + baseName + "'",
                     classDef.getLocation());
  }

  // Validate class name
  validateNotReserved(classDef.getName(), "Class name", classDef.getLocation());

  // Validate field names and reject duplicates. Names alone are compared, so
  // this runs before the generic early-return below: a template's field types
  // have no meaning until a specialization substitutes them, but a repeated
  // name is wrong at the declaration either way.
  validateFieldNames(classDef.getFields(), "Field name",
                     "class '" + baseName + "'");

  // Validate method names
  for (const auto& methodDecl : classDef.getMethods()) {
    const std::string& methodName = methodDecl.function->getProto().getName();
    validateNotReserved(methodName, "Method name",
                        methodDecl.function->getLocation());
  }

  // Lifetime declarations must be distinct, and every lifetime a field
  // names must be the builtin 'this or declared on the class
  rejectDuplicateLifetimes(classDef.getLifetimeParameters(),
                           " on class '" + baseName + "'");
  {
    SemanticContext::LifetimeScopeGuard lifetimes(ctx_, true);
    for (const auto& lp : classDef.getLifetimeParameters()) {
      ctx_.declareLifetime(lp.name);
    }
    for (const auto& field : classDef.getFields()) {
      sema_.declarations().checkAnnotationLifetimes(field.type, field.location);
    }
  }
}

void ClassAnalyzer::mergePendingExtensions(
    sun::ast::ClassDefinitionAST& classDef) {
  const auto& className = classDef.getName();
  const auto* extensions = ctx_.declarations().pendingExtensions(className);
  if (!extensions) {
    return;
  }
  for (auto* extension : *extensions) {
    appendExtensionMethods(classDef, *extension);
  }
  ctx_.declarations().clearPendingExtensions(className);
}

void ClassAnalyzer::appendExtensionMethods(
    sun::ast::ClassDefinitionAST& primary,
    sun::ast::ClassDefinitionAST& extension) {
  for (const auto& method : extension.getMethods()) {
    const auto& methodName = method.function->getProto().getName();
    for (const auto& existing : primary.getMethods()) {
      if (existing.function->getProto().getName() == methodName) {
        logAndThrowError("Method '" + methodName +
                             "' already defined in class '" +
                             primary.getName() + "'",
                         method.function->getLocation());
      }
    }
  }
  for (auto& method : extension.getMutableMethods()) {
    primary.getMutableMethods().push_back(std::move(method));
  }
  extension.getMutableMethods().clear();
}

void ClassAnalyzer::declareClassMethods(
    sun::ast::ClassDefinitionAST& classDef,
    const std::shared_ptr<sun::types::ClassType>& classType) {
  for (const auto& methodDecl : classDef.getMethods()) {
    const PrototypeAST& proto = methodDecl.function->getProto();
    std::string methodNameForScope = proto.getName();
    std::vector<TypePtr> methodParamTypes;
    methodParamTypes.push_back(classType);  // this parameter
    for (const auto& pt :
         ctx_.state().prototypes.get(proto).getResolvedParamTypes()) {
      methodParamTypes.push_back(pt);
    }
    TypePtr returnType =
        ctx_.state().prototypes.get(proto).hasResolvedReturnType()
            ? ctx_.state().prototypes.get(proto).getResolvedReturnType()
            : Types::Void();
    FunctionInfo methodInfo{returnType, methodParamTypes, {}};
    methodInfo.declarationId =
        ctx_.declarationRegistry().getDeclarationId(proto);
    ctx_.currentScope().declareFunction(methodNameForScope, methodInfo,
                                        ctx_.currentLocation());
  }
}

void ClassAnalyzer::analyzeClassMethods(
    sun::ast::ClassDefinitionAST& classDef,
    const std::shared_ptr<sun::types::ClassType>& classType) {
  for (const auto& methodDecl : classDef.getMethods()) {
    SemanticContext::SourceFileGuard file(
        ctx_, methodDecl.function->getSourceFileId());
    const auto& proto = methodDecl.function->getProto();
    auto* member = classType->getMethodForArgs(
        proto.getName(),
        ctx_.state().prototypes.get(proto).getResolvedParamTypes());
    if (member && member->defaultImplementation) {
      auto module = ctx_.state()
                        .declarationRegistry
                        .getDeclarationRecord(member->defaultImplementation)
                        .module;
      auto* scope = module ? ctx_.lookupModuleScope(module) : &ctx_.rootScope();
      SemanticContext::ScopeSwitchGuard definitionScope(ctx_, scope);
      std::vector<std::string> names;
      std::vector<TypePtr> arguments;
      for (const auto& [name, argument] :
           ctx_.state().prototypes.get(proto).getTypeBindings()) {
        names.push_back(name);
        arguments.push_back(argument);
      }
      if (proto.isGeneric()) {
        if (!names.empty()) {
          ctx_.enterTypeParamScope(names, arguments);
        }
        auto info = sema_.declarations().getFunctionInfo(*methodDecl.function);
        sema_.declarations().applyFunctionInfoToProto(
            const_cast<PrototypeAST&>(proto), info);
        sema_.builder().beginFunctionDeclarationConstruction(
            *methodDecl.function, info);
        sema_.analyzeTemplateBody(*methodDecl.function);
      } else {
        sema_.bodies().analyzeMethodWithBindings(*methodDecl.function,
                                                 classType, names, arguments);
      }
    } else if (ctx_.state().prototypes.isTemplate(proto)) {
      sema_.analyzeTemplateBody(*methodDecl.function);
    } else {
      sema_.builder().beginFunctionConstruction(*methodDecl.function);
      sema_.bodies().analyzeFunction(*methodDecl.function);
      sema_.builder().finishFunctionConstruction(*methodDecl.function);
    }
  }
}

void ClassAnalyzer::checkClassConstructors(
    const sun::ast::ClassDefinitionAST& classDef,
    const std::shared_ptr<sun::types::ClassType>& classType) {
  // Check constructors after every method body is analyzed. The
  // walk follows constructor calls into helper bodies, and what it finds
  // there (a bound method reference, say) is only marked once the helper has
  // been analyzed. A precompiled class carries signatures without bodies; its
  // constructors were checked when the bundle was built.
  if (!classDef.isPrecompiled()) {
    for (const auto& methodDecl : classDef.getMethods()) {
      if (!methodDecl.isConstructor) {
        continue;
      }
      sun::semantic_analysis::checkFieldInitialization(
          ctx_.expressionFacts(), ctx_.state().prototypes, *methodDecl.function,
          *classType, classDef.getMethods(),
          [&](const sun::ast::MemberAssignmentAST& assignment,
              bool startsLife) {
            sema_.builder().constructFieldInitialization(assignment,
                                                         startsLife);
          });
    }
  }
}

void ClassAnalyzer::analyzePartialClass(sun::ast::ClassDefinitionAST& classDef,
                                        ExprAST& expr) {
  const std::string& baseName = classDef.getName();
  if (mergedSourceExtensions_.contains(&classDef)) {
    ctx_.expressionFacts().set(expr, Types::Void());
    return;
  }

  auto existingClass = ctx_.lookupClass(baseName);
  if (existingClass) {
    if (existingClass->isException()) {
      logAndThrowError("Partial classes cannot extend exception declarations",
                       classDef.getLocation());
    }
    ctx_.expressionFacts().setTarget(classDef,
                                     existingClass->getDeclarationId());
    // Primary already analyzed — validate and merge methods now
    for (const auto& extMethod : classDef.getMethods()) {
      const std::string& methodName = extMethod.function->getProto().getName();
      if (existingClass->getMethod(methodName)) {
        logAndThrowError("Method '" + methodName +
                             "' already defined in class '" + baseName + "'",
                         extMethod.function->getLocation());
      }
    }

    // Register and analyze extension methods on the existing class
    auto savedClass = ctx_.getCurrentClass();
    ctx_.setCurrentClass(existingClass);

    // Enter a Class scope to contain extension method scopes
    ctx_.enterClassScope(existingClass->getQualifiedName());

    // Register all extension methods first
    for (const auto& methodDecl : classDef.getMethods()) {
      FunctionInfo methodInfo =
          sema_.declarations().getFunctionInfo(*methodDecl.function);
      PrototypeAST& proto =
          const_cast<PrototypeAST&>(methodDecl.function->getProto());

      // Apply computed info to prototype
      sema_.declarations().applyFunctionInfoToProto(proto, methodInfo);

      auto& method = existingClass->addMethod(
          proto.getName(), methodInfo.returnType, methodInfo.paramTypes,
          methodDecl.isConstructor, proto.getTypeParameterNames(),
          proto.canThrow());
      method.declarationId = ctx_.declarationRegistry().getDeclarationId(proto);
      if (proto.getName() == "deinit") {
        existingClass->setDeinitializer(method.declarationId);
      }
      method.visibility = methodVisibility(*methodDecl.function);
      method.isConst = methodDecl.isConst;
      method.isUnsafe = methodDecl.function->getProto().isUnsafeMethod();
      sema_.builder().beginFunctionDeclarationConstruction(*methodDecl.function,
                                                           methodInfo);
      std::string methodNameForScope = proto.getName();
      std::vector<TypePtr> methodParamTypes;
      methodParamTypes.push_back(existingClass);
      for (const auto& pt : methodInfo.paramTypes) {
        methodParamTypes.push_back(pt);
      }
      methodInfo.paramTypes = std::move(methodParamTypes);
      ctx_.currentScope().declareFunction(methodNameForScope, methodInfo,
                                          ctx_.currentLocation());
    }

    // Analyze extension method bodies
    for (const auto& methodDecl : classDef.getMethods()) {
      if (ctx_.state().prototypes.isTemplate(methodDecl.function->getProto())) {
        sema_.analyzeTemplateBody(*methodDecl.function);
      } else {
        sema_.builder().beginFunctionConstruction(*methodDecl.function);
        sema_.bodies().analyzeFunction(*methodDecl.function);
        sema_.builder().finishFunctionConstruction(*methodDecl.function);
      }
    }
    // The parser rejects constructors in a partial class, so this is only a
    // backstop — and like the primary path it runs after every body is
    // analyzed, since the walk follows calls into them
    if (!classDef.isPrecompiled()) {
      for (const auto& methodDecl : classDef.getMethods()) {
        if (!methodDecl.isConstructor) {
          continue;
        }
        sun::semantic_analysis::checkFieldInitialization(
            ctx_.expressionFacts(), ctx_.state().prototypes,
            *methodDecl.function, *existingClass, classDef.getMethods());
      }
    }

    ctx_.exitScope();  // Class scope

    // Merge methods into primary AST so codegen generates them
    for (auto* s = ctx_.scope(); s != nullptr; s = s->parent) {
      auto it = std::find_if(
          s->classDefinitions.begin(), s->classDefinitions.end(),
          [&](const auto& entry) {
            return ctx_.declarationRegistry().getDeclarationId(*entry.second) ==
                   ctx_.expressionFacts().target(classDef);
          });
      if (it != s->classDefinitions.end()) {
        for (auto& extMethod : classDef.getMutableMethods()) {
          it->second->getMutableMethods().push_back(std::move(extMethod));
        }
        break;
      }
    }

    sema_.builder().constructClassDefinition(existingClass);
    sema_.builder().completeClassContracts(existingClass->getDeclarationId());
    ctx_.setCurrentClass(savedClass);
  } else {
    // Primary not yet seen — stash for merging when primary is analyzed
    ctx_.declarations().deferExtension(baseName, &classDef);
  }
  ctx_.expressionFacts().set(expr, Types::Void());
}

}  // namespace sun::semantic_analysis
