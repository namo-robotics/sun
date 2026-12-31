/** Interface contract preparation, default-body analysis, and conformance. */
#pragma once

#include <memory>
#include <set>
#include <string>
#include <vector>

#include "semantic_analysis/declaration_id.h"
#include "types/types.h"

/** Defines declarations and expressions checked by interface analysis. */
namespace sun::ast {
class ClassDefinitionAST;
class InterfaceDefinitionAST;
class MemberAccessAST;
}  // namespace sun::ast

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
class AnalysisContext;
class SemanticAnalyzer;
class GenericSpecializer;

/** Resolves written types within the semantic session. */
namespace type_analysis {
class TypeResolver;
}

/** Owns interface preparation state and checks contracts and implementations.
 */
class InterfaceAnalyzer {
  /** A selected method and the requirement expressed in its generic binders.
   * For example, an interface's T is rebound to an implementation's U.
   * The method is null when no implementation or inherited default matches.
   */
  struct InterfaceMethodMatch {
    const sun::types::ClassMethod *method = nullptr;
    sun::types::TypePtr requiredReturnType;
    std::vector<sun::types::TypePtr> requiredParamTypes;
  };

  AnalysisContext &ctx_;
  SemanticAnalyzer &sema_;
  GenericSpecializer &specializer_;
  type_analysis::TypeResolver &resolver_;
  // Preparation resolves interface shapes and class interface claims; class
  // fields, method conformance, and bodies are checked separately.
  std::set<DeclarationId> preparedTypes_;
  std::set<DeclarationId> preparingTypes_;
  std::set<DeclarationId> analyzedInterfaceBodies_;
  std::set<DeclarationId> resolvingInterfaceParents_;

 public:
  /** Borrows the context and analysis helpers for this compilation. */
  InterfaceAnalyzer(AnalysisContext &ctx, SemanticAnalyzer &sema,
                    GenericSpecializer &specializer,
                    type_analysis::TypeResolver &resolver)
      : ctx_(ctx),
        sema_(sema),
        specializer_(specializer),
        resolver_(resolver) {}

  /**
   * Resolves declarations and checks types in this interface definition,
   * recording the results on its syntax nodes.
   */
  void analyzeInterfaceDefinition(
      sun::ast::InterfaceDefinitionAST &interfaceDef);
  /** Resolves an interface's complete inherited shape without checking bodies.
   */
  void ensureInterfaceShape(DeclarationId declaration);
  /** Complete an interface whose required constants have been resolved.
   * @param declaration Local ID of the registered interface definition.
   */
  void completeInterfaceShape(DeclarationId declaration);
  /**
   * Records a registered class's interface claims before constraint checking.
   * Field inheritance and method conformance remain part of class analysis.
   */
  void ensureClassInterfaces(DeclarationId declaration);
  /** Combines inherited members and validates matching child declarations. */
  void mergeInterfaceParent(sun::types::InterfaceType &interfaceType,
                            const sun::ast::InterfaceDefinitionAST &definition);
  /**
   * Copy the fields an implemented interface declares onto the class. Must run
   * before its methods are analyzed, since they may read those fields.
   */
  void inheritInterfaceFields(const sun::ast::ClassDefinitionAST &classDef,
                              std::shared_ptr<sun::types::ClassType> classType);
  /** Resolve interface claims, validate implementations, and inherit defaults.
   * For example, an omitted method can inherit its interface's default body.
   * @param classDef Source declaration receiving any generated default methods.
   * @param classType Class whose contracts and dispatch bindings are completed.
   */
  void validateInterfaceImplementation(
      const sun::ast::ClassDefinitionAST &classDef,
      std::shared_ptr<sun::types::ClassType> classType);
  /** Resolves an implemented interface with its owning class as error context.
   */
  std::shared_ptr<sun::types::InterfaceType> resolveImplementedInterface(
      const sun::ast::ClassDefinitionAST &owner,
      const sun::ast::ImplementedInterfaceAST &reference);
  /** Resolve the receiver member and enforce access rules. */
  sun::types::TypePtr resolveInterfaceMemberType(
      const sun::ast::MemberAccessAST &expr,
      const sun::types::TypePtr &objectType, const std::string &memberName);

 private:
  /** Resolve interface claims, omitting ancestors covered by a child claim.
   * For example, implementing both Parent and Child selects Child's defaults.
   * @param classDef Class supplying the written interface claims.
   * @return Selected interfaces in source order.
   */
  std::vector<std::shared_ptr<sun::types::InterfaceType>>
  collectImplementedInterfaces(const sun::ast::ClassDefinitionAST &classDef);

  /** Match, bind, and validate methods, creating defaults where needed.
   * For example, a missing method can use the interface's default body.
   * @param classDef Source declaration and destination for generated defaults.
   * @param classType Class whose methods and dispatch bindings are updated.
   * @param interfaceType Interface whose complete method contract is checked.
   */
  void validateInterfaceMethods(const sun::ast::ClassDefinitionAST &classDef,
                                sun::types::ClassType &classType,
                                const sun::types::InterfaceType &interfaceType);

  /** Select a source implementation or a previously inherited default.
   * For example, generic overloads are matched using their own type binders.
   * @param classDef Source methods supplying candidate generic parameters.
   * @param classType Prepared class methods to search.
   * @param interfaceMethod Required method signature.
   * @return Selected method and substituted requirement types.
   */
  InterfaceMethodMatch findInterfaceMethodImplementation(
      const sun::ast::ClassDefinitionAST &classDef,
      const sun::types::ClassType &classType,
      const sun::types::InterfaceMethod &interfaceMethod);

  /** Check return compatibility and restrict covariant methods to static calls.
   * For example, a concrete iterator return can satisfy an interface return.
   * @param classDef Source used for diagnostics.
   * @param classType Class whose dynamic interface conversions may be
   * restricted.
   * @param interfaceType Interface requiring the method.
   * @param interfaceMethod Original method and its inherited declarations.
   * @param match Selected method and substituted return requirement.
   */
  void validateInterfaceMethodReturnType(
      const sun::ast::ClassDefinitionAST &classDef,
      sun::types::ClassType &classType,
      const sun::types::InterfaceType &interfaceType,
      const sun::types::InterfaceMethod &interfaceMethod,
      const InterfaceMethodMatch &match);

  /** Add a default method's declaration, body inputs, and lookup bindings.
   * For example, a class without value() inherits the interface's
   * implementation.
   * @param classDef Source declaration receiving generated method syntax.
   * @param classType Class receiving the default method contract.
   * @param interfaceMethod Interface default to inherit.
   */
  void addInterfaceDefaultMethod(
      const sun::ast::ClassDefinitionAST &classDef,
      sun::types::ClassType &classType,
      const sun::types::InterfaceMethod &interfaceMethod);

  /** Retain default syntax and its definition environment for later checking.
   * For example, a default keeps its interface's using bindings on a concrete
   * receiver. Imported concrete defaults need no local clone.
   * @param classDef Class syntax receiving the cloned method when needed.
   * @param classType Class owning the generated declaration.
   * @param interfaceMethod Original default declaration and signature.
   * @param method Generated method whose construction inputs are prepared.
   */
  void prepareInterfaceDefaultBody(
      const sun::ast::ClassDefinitionAST &classDef,
      const sun::types::ClassType &classType,
      const sun::types::InterfaceMethod &interfaceMethod,
      const sun::types::ClassMethod &method);

  /** Create the receiver shape used to check interface default method bodies.
   * For example, this exposes interface fields and method contracts to this.
   * @param interfaceDef Source definition supplying the generated identity.
   * @param interfaceType Resolved field and method contracts to expose.
   * @return Synthetic class type used only while analyzing the default bodies.
   */
  std::shared_ptr<sun::types::ClassType> createInterfaceReceiver(
      const sun::ast::InterfaceDefinitionAST &interfaceDef,
      const std::shared_ptr<sun::types::InterfaceType> &interfaceType);
  /** Resolves the local members and inherited contract of an interface. */
  void prepareInterfaceShape(sun::ast::InterfaceDefinitionAST &interfaceDef);
};

}  // namespace sun::semantic_analysis
