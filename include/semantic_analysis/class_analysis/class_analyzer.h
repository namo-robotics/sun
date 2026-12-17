/** Provides focused checking services for one semantic analysis session. */
#pragma once
#include <optional>
#include <set>
#include <string>
#include <vector>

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

  /** Checks a class definition, its members, and its method bodies. */
  void analyzeClassDefinition(sun::ast::ClassDefinitionAST &classDef);

  /**
   * Analyze a partial class definition. Partial classes add methods to an
   * existing primary class. If the primary has been analyzed, merges now;
   * otherwise stashes for later merging.
   */
  void analyzePartialClass(sun::ast::ClassDefinitionAST &classDef,
                           sun::ast::ExprAST &expr);

 private:
  /** Retain class templates needed by later class or method specialization.
   * For example, a concrete class with generic methods still registers its
   * source.
   * @param classDef Definition supplying type parameters and definition scope.
   * @return True when a generic class is fully handled without checking its
   * body.
   */
  bool registerClassTemplate(sun::ast::ClassDefinitionAST &classDef);
  /** Register a class before resolving its members and inherited interface
   * fields. For example, a Node field can refer to Node while its shape is
   * being prepared.
   * @param classDef Definition supplying storage properties and member syntax.
   * @return Registered class type with its available field and method shape.
   */
  std::shared_ptr<sun::types::ClassType> registerClassShape(
      sun::ast::ClassDefinitionAST &classDef);

  /** Check class names, duplicate members and declared field lifetimes.
   * For example, duplicate fields are rejected even in an uninstantiated
   * template.
   * @param classDef Source definition to validate in the current scope. */
  void validateClassDeclaration(const sun::ast::ClassDefinitionAST &classDef);
  /** Merge pending extensions in order, rejecting duplicate method names.
   * For example, a second extension cannot redeclare a previously merged
   * method.
   * @param classDef Primary definition receiving the extension methods. */
  void mergeClassExtensions(sun::ast::ClassDefinitionAST &classDef);
  /** Make all registered method signatures visible inside the class scope.
   * For example, an earlier method can call a method declared later.
   * @param classDef Definition supplying method names and prototype facts.
   * @param classType Receiver type prepended to each method signature. */
  void declareClassMethods(
      sun::ast::ClassDefinitionAST &classDef,
      const std::shared_ptr<sun::types::ClassType> &classType);
  /** Prepare every method declaration before any body can call another method.
   */
  void prepareClassMethods(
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

  SemanticContext &ctx_;
  SemanticAnalyzer &sema_;
};
}  // namespace sun::semantic_analysis
