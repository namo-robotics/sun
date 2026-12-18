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

/** Checks declarations and signatures and tracks global initializer
 * dependencies. */
class DeclarationAnalyzer {
 public:
  /** Borrows the session context and the cooperating analysis services. */
  DeclarationAnalyzer(SemanticContext &context, SemanticAnalyzer &analyzer)
      : ctx_(context), sema_(analyzer) {}

  /**
   * Extract function signature info (param types, captures, explicit return
   * type). Sets captures on the prototype and handles auto-ref conversion for
   * params. Does NOT register the function — caller is responsible for that.
   * Returns FunctionInfo with returnType set if explicit, nullptr if needs
   * inference. Interface return types describe owned values.
   */
  FunctionInfo getFunctionInfo(sun::ast::FunctionAST &func);

  /** The same for a lambda: parameter types, captures, and return type. */
  FunctionInfo getLambdaInfo(sun::ast::LambdaAST &lambda);

  /**
   * Apply FunctionInfo to a prototype (sets captures, param types, return
   * type).
   */
  void applyFunctionInfoToProto(sun::ast::PrototypeAST &proto,
                                const FunctionInfo &info);

  /**
   * Validate that a type parameter exists when the type is a
   * TypeParameterType. Throws an error with source location if the type
   * parameter is not found.
   */
  void validateTypeParameter(const sun::types::TypePtr &type,
                             const sun::ast::ExprAST &node);

  /**
   * Reject any lifetime name the annotation uses (recursively, through
   * element, parameter, return and argument positions) that is neither an
   * active declared name nor the builtin 'this where 'this is legal.
   */
  void checkAnnotationLifetimes(const sun::ast::TypeAnnotation &annot,
                                const sun::support::Position &location);

  /**
   * Validate a signature's lifetime declarations (no duplicates, no
   * collision with the enclosing class's names) and every lifetime name
   * its parameter and return annotations use.
   */
  void checkSignatureLifetimes(const sun::ast::PrototypeAST &proto,
                               const sun::support::Position &location);

  /**
   * Resolves declarations and checks types in this function definition,
   * recording the results on its syntax nodes.
   */
  void analyzeFunctionDefinition(sun::ast::FunctionAST &func);

  /**
   * Resolves declarations and checks types in this module definition, recording
   * the results on its syntax nodes.
   */
  void analyzeModuleDefinition(sun::ast::ModuleAST &nsDecl);

  /**
   * Resolves declarations and checks types in this moon scope, recording the
   * results on its syntax nodes.
   */
  void analyzeMoonScope(sun::ast::ExprAST &expr);

  /**
   * Resolves declarations and checks types in this declare type, recording the
   * results on its syntax nodes.
   */
  void analyzeDeclareType(sun::ast::DeclareTypeAST &declareExpr);

  /**
   * Bindings and assignments (analysis_statements.cpp)
   */
  void analyzeVariableCreation(sun::ast::VariableCreationAST &varCreate);

  /**
   * Analyzes a variable declaration that is not tracked as a pending global:
   * resolves its type, checks its initializer and declares it in the current
   * scope.
   */
  void analyzeVariableDeclaration(sun::ast::VariableCreationAST &varCreate);

  /**
   * Analyzes a file-scope or module-scope variable once, whether the walk
   * over the program reached it or an earlier use asked for it first.
   * `scope` is the file or module scope that declares it. Reports a cycle
   * when the variable's own initializer leads back to it.
   */
  void analyzeGlobal(sun::ast::VariableCreationAST &global,
                     SemanticScope &scope);

  /**
   * Reports a cycle when `global` is already being analyzed further up the
   * stack, meaning its initializer leads back to itself. The error lists
   * each global along the cycle, for example `A -> B -> A`.
   */
  void verifyGlobalVarIsNotRepeated(
      const sun::ast::VariableCreationAST &global) const;

  /**
   * Globals may be used before the line that declares them. If `name` refers
   * to a global that has not been analyzed yet, analyzes its declaration now,
   * in the scope it was declared in, so the lookup that follows finds it.
   */
  void ensureGlobalAnalyzed(const std::string &name);

  /** The same, for a global named through its module: `module.name`. */
  void ensureModuleGlobalAnalyzed(const std::string &modulePath,
                                  const std::string &name);

  /**
   * Reports whether the declaration table tracks this node as a global of
   * the current scope. A second declaration of a name is not tracked, and is
   * reported as a duplicate when it is declared.
   */
  bool isTrackedGlobal(const sun::ast::VariableCreationAST &varCreate);

  /**
   * Registers an analyzed module variable under the module's qualified
   * names, so `module.name` finds it.
   */
  void registerModuleVariable(sun::ast::VariableCreationAST &varCreate);

  /**
   * Resolves declarations and checks types in this reference creation,
   * recording the results on its syntax nodes.
   */
  void analyzeReferenceCreation(sun::ast::ReferenceCreationAST &refCreate);

  /** Checks declaration nodes and returns false for other syntax. */
  bool tryAnalyzeDeclaration(sun::ast::ExprAST &expr);

 private:
  SemanticContext &ctx_;
  SemanticAnalyzer &sema_;
  std::vector<const sun::ast::VariableCreationAST *> globalsInProgress_;

  /** Check an extern variable's scope, annotation and C representation.
   * For example, an extern i32 has an explicit type and no initializer.
   * @param variable Declaration whose resolved type is retained for later use.
   */
  void analyzeExternVariable(sun::ast::VariableCreationAST &variable);

  /** Analyze an initializer using the annotation as its expected type.
   * For example, an array literal uses the declared element type.
   * @param variable Declaration supplying the initializer and diagnostic
   * context.
   * @param declaredType Expected type, or absent when the type is inferred.
   * @return Initializer type; an unsafe block that always exits is rejected.
   */
  sun::types::TypePtr analyzeVariableInitializer(
      sun::ast::VariableCreationAST &variable,
      const sun::types::TypePtr &declaredType);

  /** Check whether a variable borrows its initializer's existing storage.
   * For example, binding a value to ref T borrows a compatible place.
   * An initializer that already returns a reference uses normal assignability.
   * @param variable Declaration supplying the initializer and diagnostic
   * context.
   * @param declaredType Annotated type, or absent for inference.
   * @param initializerType Resolved initializer type.
   * @return Whether this binding takes a borrow; invalid borrow targets throw.
   */
  bool checkVariableBorrow(const sun::ast::VariableCreationAST &variable,
                           const sun::types::TypePtr &declaredType,
                           const sun::types::TypePtr &initializerType);

  /** Resolve a binding after checking borrowing, moving and assignability.
   * For example, an integer literal may be coerced to the annotated type.
   * @param variable Declaration supplying the initializer and diagnostic
   * context.
   * @param declaredType Annotated type, or absent for inference.
   * @param initializerType Resolved initializer type before literal coercion.
   * @return Validated declared type, or the inferred initializer type.
   */
  sun::types::TypePtr resolveVariableBinding(
      sun::ast::VariableCreationAST &variable,
      const sun::types::TypePtr &declaredType,
      const sun::types::TypePtr &initializerType);

  /** Reject types that cannot be stored in the variable's scope.
   * For example, a global cannot retain a lambda's stack environment.
   * @param variable Declaration supplying scope-sensitive diagnostic context.
   * @param type Selected variable type, checked for void and type parameters
   * too.
   */
  void validateVariableStorageType(
      const sun::ast::VariableCreationAST &variable,
      const sun::types::TypePtr &type);

  /** Check a borrow target and require mutable storage for mutable references.
   * For example, both a ref binding and a reference declaration use this check.
   * @param target Analyzed expression whose storage will be borrowed.
   * @param isMutable Whether the reference permits mutation.
   * @param location Source location used for diagnostics.
   */
  void validateReferenceTarget(const sun::ast::ExprAST &target, bool isMutable,
                               const sun::support::Position &location);

  /**
   * Validate parameter names and resolve their types from prototype.
   * Throws if any parameter name is reserved; applies auto-ref conversion.
   * Returns the resolved param types and sets them on the prototype.
   *
   * allowByValueObjects exempts C externs from REQUIRE_REF_FOR_COMPOUND_PARAMS
   * when that policy is enabled: passing a struct by value is what the C ABI
   * specifies, so it is the callee's signature rather than a Sun choice.
   */
  std::vector<sun::types::TypePtr> validateAndResolveParamTypes(
      sun::ast::PrototypeAST &proto,
      std::optional<sun::support::Position> loc = std::nullopt,
      bool allowByValueObjects = false);

  /**
   * The variables a lambda captures, marking the ones its `[ref x]` list asks
   * to capture by reference.
   */
  std::vector<sun::semantic_analysis::Capture> buildCaptures(
      const sun::ast::LambdaAST &lambda);
};
}  // namespace sun::semantic_analysis
