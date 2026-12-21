/** Provides focused checking services for one semantic analysis session. */
#pragma once
#include <memory>
#include <set>

#include "semantic_analysis/semantic_context.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
class SemanticAnalyzer;

/** Checks class definitions, partial classes, and packed layout restrictions.
 */
class ClassAnalyzer {
 public:
  /** Borrows the session context and the cooperating analysis services. */
  ClassAnalyzer(SemanticContext &context, SemanticAnalyzer &analyzer)
      : ctx_(context), sema_(analyzer) {}

  /** Resolve a registered concrete class's fields, signatures, and conformance.
   * For example, an inherited default method becomes callable before body
   * checks. Required constants must be resolved and the definition scope
   * active. Imported classes resolve their shape here; conformance is checked
   * later during definition analysis. Repeated requests reuse completed work.
   * @param classDef Concrete definition whose type and storage properties are
   * registered.
   */
  void resolveClassContract(sun::ast::ClassDefinitionAST &classDef);

  /** Merge a same-module source partial class into its primary definition.
   * For example:
   *
   * ```sun
   * interface Answer { method value() i32; }
   * class Item implements Answer {}
   * partial class Item { method value() i32 { return 42; } }
   * ```
   *
   * Moves value() into Item before collecting its signatures, so conformance
   * checking sees the required method. Its body is checked later. The two class
   * declarations may be in different files, but must be in the same module.
   * Imported targets and partial classes in other modules are rejected.
   * @param extension Partial definition in its declaration scope.
   */
  void mergeSourcePartialClass(sun::ast::ClassDefinitionAST &extension);

  /** Checks a class definition, its members, and its method bodies. */
  void analyzeClassDefinition(sun::ast::ClassDefinitionAST &classDef);

 private:
  /** Register a concrete class's fields and method signatures without bodies.
   * For example, later bodies can call methods declared after their caller.
   * @param classDef Definition supplying member annotations and signatures.
   * @param classType Registered class type receiving the resolved shape.
   */
  void registerClassShape(
      sun::ast::ClassDefinitionAST &classDef,
      const std::shared_ptr<sun::types::ClassType> &classType);

  /** Complete interface conformance and inherited signatures without bodies.
   * For example, an interface default becomes callable before the class's
   * methods are analyzed. Repeated requests reuse the prepared contract.
   * @param classDef Concrete definition whose fields and signatures are ready.
   * @param classType Registered receiver type for those signatures.
   */
  void completeClassContract(
      sun::ast::ClassDefinitionAST &classDef,
      const std::shared_ptr<sun::types::ClassType> &classType);

  /** Check unmerged local partial methods, or reuse the module-level merge.
   * @param classDef Partial declaration in its definition scope.
   */
  void analyzePartialClass(sun::ast::ClassDefinitionAST &classDef);

  /** Resolve a partial's primary source definition and check its ownership.
   * For example, a nested module cannot extend its parent's class. Unknown,
   * imported and exception targets are rejected.
   * @param extension Partial declaration in its definition scope.
   * @return Primary source class or generic template in the same module.
   */
  sun::ast::ClassDefinitionAST &resolvePartialClassTarget(
      const sun::ast::ClassDefinitionAST &extension);

  /** Retain class templates needed by later class or method specialization.
   * For example, a concrete class with generic methods still registers its
   * source. The caller decides whether concrete class analysis continues.
   * @param classDef Generic class or class with generic methods, registered in
   * its definition scope.
   */
  void registerClassTemplate(sun::ast::ClassDefinitionAST &classDef);
  /** Register a class's type and storage properties before resolving members.
   * For example, binding Node first lets its fields refer to Node itself.
   * @param classDef Definition supplying storage properties and member syntax.
   * @return Registered class type; member contracts are resolved separately.
   */
  std::shared_ptr<sun::types::ClassType> registerClassType(
      sun::ast::ClassDefinitionAST &classDef);

  /** Check class names, duplicate members and declared field lifetimes.
   * For example, duplicate fields are rejected even in an uninstantiated
   * template.
   * @param classDef Source definition to validate in the current scope. */
  void validateClassDeclaration(const sun::ast::ClassDefinitionAST &classDef);
  /** Move extension methods into the primary definition, rejecting name
   * clashes. For example, an extension cannot replace a method already in the
   * primary. The extension is empty after a successful merge.
   * @param primary Definition receiving the methods.
   * @param extension Partial definition giving up ownership of its methods.
   */
  static void appendExtensionMethods(sun::ast::ClassDefinitionAST &primary,
                                     sun::ast::ClassDefinitionAST &extension);
  /** Make all registered method signatures visible inside the class scope.
   * For example, an earlier method can call a method declared later.
   * @param classDef Definition supplying method names and prototype facts.
   * @param classType Receiver type prepended to each method signature. */
  void declareClassMethods(
      sun::ast::ClassDefinitionAST &classDef,
      const std::shared_ptr<sun::types::ClassType> &classType);
  /** Check source, inherited default and template bodies in their definition
   * scopes. */
  void analyzeClassMethods(
      sun::ast::ClassDefinitionAST &classDef,
      const std::shared_ptr<sun::types::ClassType> &classType);
  /** Check constructor initialization after helper method bodies are available.
   */
  void checkClassConstructors(
      const sun::ast::ClassDefinitionAST &classDef,
      const std::shared_ptr<sun::types::ClassType> &classType);

  /** Extensions whose methods were moved to their primary source definition. */
  std::set<const sun::ast::ClassDefinitionAST *> mergedSourceExtensions_;

  /** Classes whose conformance and inherited method contracts are complete. */
  std::set<DeclarationId> preparedClassContracts_;

  SemanticContext &ctx_;
  SemanticAnalyzer &sema_;
};
}  // namespace sun::semantic_analysis
