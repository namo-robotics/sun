/** Provides focused checking services for one semantic analysis session. */
#pragma once
#include <deque>
#include <exception>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "semantic_analysis/semantic_context.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
class SemanticAnalyzer;

/** Collects declarations before analyzing their definitions and initializers.
 * For example, collection makes a later function's signature available to an
 * earlier body. Type registration must precede collection; collection preserves
 * its phase guard so specializations defer bodies until signatures are ready.
 */
class DeclarationAnalyzer {
 public:
  /** Borrows the session context and the cooperating analysis services. */
  DeclarationAnalyzer(SemanticContext &context, SemanticAnalyzer &analyzer)
      : ctx_(context), sema_(analyzer) {}

  /** Bind imports throughout the module tree before resolving declarations.
   * For example, a child module can use a parent's file-local import.
   * @param block Registered module syntax; imported bundle wrappers are
   * skipped.
   */
  void bindImports(sun::ast::BlockExprAST &block);

  /** Merge partial-class methods into their primary definitions throughout
   * modules. For example, a partial Item's methods join Item before signatures
   * resolve. Imports must already be bound so target lookup uses the
   * definition's context.
   * @param block Registered module syntax; imported bundle wrappers are
   * skipped.
   */
  void mergePartialClasses(sun::ast::BlockExprAST &block);

  /** Collect imported contracts after imports are bound and partial classes
   * merged. */
  void collectDeclarations(
      const std::vector<sun::ast::MoonScopeAST *> &imports);

  /**
   * Resolve class shapes and concrete function signatures before checking
   * bodies. The caller must register types, bind imports, and merge partial
   * classes first. This allows forward references between declarations at the
   * same scope level. Imported bundle wrappers are skipped; import preparation
   * invokes this same operation directly on their contents.
   */
  void collectDeclarations(sun::ast::BlockExprAST &block);

  /** Complete pending contracts after all immediately available signatures.
   * Required constants may request prerequisite bodies through the analyzer.
   */
  void resolvePendingDeclarations();

  /** Finish a pending declaration in its definition scope, diagnosing cycles.
   * Failed declaration resolution rethrows its original exception without
   * retrying work.
   * @param declaration Source declaration whose contract is needed now.
   */
  void resolvePendingDeclaration(const sun::ast::ExprAST &declaration);

  /** Complete visible pending overload signatures before prerequisite lookup.
   * @param name Lexical or module-qualified callable name; normal lookup still
   * checks visibility, overload selection, and ambiguity after preparation.
   */
  void requireFunctionSignatures(const std::string &name);

  /** Count queued or resolving contracts, excluding completed and failed work.
   */
  size_t pendingDeclarationCount() const;

  /**
   * Extract function signature info (param types, captures, explicit return
   * type). Sets captures on the prototype and handles auto-ref conversion for
   * params. Does NOT register the function — caller is responsible for that.
   * Returns FunctionInfo with returnType set if explicit, nullptr if needs
   * inference. Interface return types describe owned values.
   * Requires a definition scope recorded during declaration preparation;
   * never selects a defining scope from the requesting context.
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
                                const sun::support::SourceLocation &location);

  /**
   * Validate a signature's lifetime declarations (no duplicates, no
   * collision with the enclosing class's names) and every lifetime name
   * its parameter and return annotations use.
   */
  void checkSignatureLifetimes(const sun::ast::PrototypeAST &proto,
                               const sun::support::SourceLocation &location);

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

  /** Resolve the nearest lexical alias in its definition scope.
   * For example, a signature may use an alias written later in the module.
   * Recursive alias dependencies report a cycle without entering any bodies.
   * @param name Unqualified alias name, using the existing lexical lookup
   * rules.
   * @return Resolved target type, or null when no alias is visible.
   */
  sun::types::TypePtr resolveTypeAlias(const std::string &name);

  /**
   * Analyze a source variable, resolving pending global dependencies first.
   */
  void analyzeVariableCreation(sun::ast::VariableCreationAST &varCreate);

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
   * Resolves declarations and checks types in this reference creation,
   * recording the results on its syntax nodes.
   */
  void analyzeReferenceCreation(sun::ast::ReferenceCreationAST &refCreate);

  /** Checks declaration nodes and returns false for other syntax. */
  bool tryAnalyzeDeclaration(sun::ast::ExprAST &expr);

  /** Resolve a declaration's contract after its required constants are ready.
   * For example, a function declaration registers its resolved signature.
   * The caller supplies the definition scope and manages declaration state.
   * Classes must already have their type, name, and storage properties
   * registered. Imported class conformance remains part of definition analysis.
   * @param declaration Registered syntax whose contract is resolved by kind.
   */
  void resolveDeclarationContract(sun::ast::ExprAST &declaration);

  /** Resolve one available contract, or queue it until its constants are ready.
   * For example, an array return type can wait for a named dimension.
   * Failures mark the declaration failed and are retained for later requests.
   * @param declaration Registered syntax in its definition scope.
   */
  void tryResolveDeclarationContract(sun::ast::ExprAST &declaration);

 private:
  /** Rethrow a declaration's original resolution failure, if one was recorded.
   * @param declaration Registered identity whose prior failure is checked.
   */
  void rethrowDeclarationFailure(DeclarationId declaration) const;

  /** A named array dimension evaluated in the annotation's definition context.
   */
  struct ConstantDependency {
    const sun::ast::ArrayDimension *dimension;
    SemanticScope *scope;
    sun::support::SourceFileId sourceFile;
  };

  /** Find unresolved constants without queuing work or changing declaration state.
   * For example, an array dimension can refer to a named constant.
   * @param declaration Registered syntax in its definition scope.
   * @return Unresolved constants and their lookup contexts; empty for imports.
   */
  std::vector<ConstantDependency> getConstantDependencies(
      const sun::ast::ExprAST &declaration);

  /** Check whether a source global needs initializer analysis to infer its type.
   * @param declaration Registered syntax whose type inference is inspected.
   * @return Whether type inference must wait until after declaration collection.
   */
  bool requiresDeferredTypeInference(const sun::ast::ExprAST &declaration) const;

  /** Queue a declaration whose unresolved prerequisites have been collected.
   * For example, a global needing type inference is queued with no constants.
   * Repeated requests preserve the original queued work and its order.
   * @param declaration Registered syntax in its definition scope.
   * @param dependencies Unresolved constants retained by the queued task.
   */
  void deferDeclaration(sun::ast::ExprAST &declaration,
                        std::vector<ConstantDependency> dependencies);

  /** Deferred work and its definition scope, retained until resolution ends.
   */
  struct PendingDeclaration {
    sun::ast::ExprAST *syntax;
    SemanticScope *scope;
    std::vector<ConstantDependency> constants;
  };

  /** Source-order queue consumed by the drain; completed dependencies are skipped.
   */
  std::deque<DeclarationId> pendingDeclarationQueue_;
  /** Queued or resolving tasks keyed by registered declaration identity. */
  std::map<DeclarationId, PendingDeclaration> pendingDeclarations_;
  /** Original contract failures, shared by immediate and deferred requests. */
  std::map<DeclarationId, std::exception_ptr> declarationFailures_;
  /** Dependency chain used to report actual contract cycles. */
  std::vector<const sun::ast::ExprAST *> resolvingDeclarations_;

  /** Enter a scope binding a template's parameters for dependency lookup.
   * For example, Box<T>'s field annotations find its parameter T before an
   * outer class named T. The context's scope tree owns the new scope while
   * deferred dimensions borrow it. The caller restores the enclosing scope.
   * @param declaration Registered source identity owning the parameter binders.
   * @param parameters Written parameters to bind to their semantic types.
   * An empty parameter list leaves the current scope unchanged.
   */
  void enterDependencyParameterScope(
      const sun::ast::SourceDeclaration &declaration,
      const std::vector<sun::ast::TypeParameter> &parameters);

  /** Collect value dependencies from annotations, aliases, and generic shapes.
   * For example, `array<i32, count>` needs the value of `count` before its type
   * can be resolved. If that dimension is unresolved, record it with its scope
   * and source file for later evaluation; do not evaluate it here. Follow
   * nested annotations and referenced definitions to find such dimensions there
   * too, using each definition's own lookup context.
   *
   * @param annotation Type whose compile-time dependencies are inspected.
   * @param visitedDeclarations Alias or template syntax already inspected on
   * this traversal.
   * @param dependencies Destination for dimensions and their definition scopes.
   */
  void collectConstantDependencies(
      const sun::ast::TypeAnnotation &annotation,
      std::set<const sun::ast::ExprAST *> &visitedDeclarations,
      std::vector<ConstantDependency> &dependencies);

  /** Find unresolved array dimensions needed to resolve a declaration.
   * For example, `function values() array<i32, count> { return missing; }`
   * needs `count` to resolve its return type. Inspect the return annotation and
   * record the unresolved dimension without checking the body. For classes and
   * interfaces, also inspect fields, method signatures, and inherited
   * contracts.
   *
   * @param declaration Source syntax in its definition scope.
   * @param visitedDeclarations Definitions already inspected in this dependency
   * traversal.
   * @param dependencies Destination for borrowed dimensions and their scopes.
   */
  void collectConstantDependencies(
      const sun::ast::ExprAST &declaration,
      std::set<const sun::ast::ExprAST *> &visitedDeclarations,
      std::vector<ConstantDependency> &dependencies);

  /** Inspect a function signature without checking its body.
   * For example, a return type `array<i32, count>` records its unresolved count.
   * The caller handles template filtering and declaration visitation.
   * @param function Function whose parameter and return annotations are inspected.
   * @param visitedDeclarations Definitions already inspected in this traversal.
   * @param dependencies Destination for unresolved dimensions and their scopes.
   */
  void collectConstantDependencies(
      const sun::ast::FunctionAST &function,
      std::set<const sun::ast::ExprAST *> &visitedDeclarations,
      std::vector<ConstantDependency> &dependencies);

  /** Inspect enum payload annotations, including those of a requested template.
   * For example, `Data(array<T, count>)` records its unresolved count before
   * payload validation. The caller handles template filtering and visitation.
   * @param enumeration Enum whose payload annotations are inspected.
   * @param visitedDeclarations Definitions already inspected in this traversal.
   * @param dependencies Destination for unresolved dimensions and their scopes.
   */
  void collectConstantDependencies(
      const sun::ast::EnumDefinitionAST &enumeration,
      std::set<const sun::ast::ExprAST *> &visitedDeclarations,
      std::vector<ConstantDependency> &dependencies);

  /** Inspect a declaration using its original lookup context, then restore it.
   * For example, an alias containing `array<i32, count>` looks up count where
   * the alias was defined, even when referenced from another module.
   * @param declaration Declaration whose annotations are inspected.
   * @param definitionScope Borrowed scope in which the declaration was defined.
   * @param visitedDeclarations Definitions already inspected in this traversal.
   * @param dependencies Destination for unresolved dimensions and their scopes.
   */
  void collectConstantDependenciesInDefinitionScope(
      const sun::ast::ExprAST &declaration, SemanticScope *definitionScope,
      std::set<const sun::ast::ExprAST *> &visitedDeclarations,
      std::vector<ConstantDependency> &dependencies);

  /** Resolve available contracts and record declarations waiting for constants.
   * Imports must be bound and partial classes merged before this traversal.
   * @param block Registered source or imported declarations.
   */
  void collectDeclarationContracts(sun::ast::BlockExprAST &block);

  /** Resolve and cache a declare statement without constructing its body.
   * @param declaration Syntax visited in its definition scope.
   * @return Resolved target type; repeated visits reuse the same result.
   */
  sun::types::TypePtr prepareTypeDeclaration(
      sun::ast::DeclareTypeAST &declaration);

  /** Register an explicitly typed source global without visiting its
   * initializer.
   * @param variable Global syntax in its definition scope.
   */
  void collectSourceVariable(sun::ast::VariableCreationAST &variable);

  /** Checked alias targets, separate from expression completion facts. */
  std::map<const sun::ast::DeclareTypeAST *, sun::types::TypePtr>
      preparedTypeDeclarations_;
  /** Active alias dependency chain used to diagnose cycles. */
  std::vector<const sun::ast::DeclareTypeAST *> typeDeclarationsInProgress_;
  /** Explicit global types whose names are bound before initializer analysis.
   */
  std::map<const sun::ast::VariableCreationAST *, sun::types::TypePtr>
      preparedGlobalTypes_;
  /** Register one named function's signature in the current scope. */
  void collectFunctionSignature(sun::ast::FunctionAST &func);

  /**
   * Register a module-level variable imported from a .moon bundle. The stub
   * carries a type annotation and a content-hash-scoped qualified name, but
   * no initializer — the storage is in the bundle.
   */
  void registerImportedVariable(sun::ast::VariableCreationAST &varCreate);

  /** Register one C extern global before any function body is analyzed. */
  void collectExternVariable(sun::ast::VariableCreationAST &varCreate);

  /** Bind a `using` declaration in the current scope (idempotent). */
  void registerUsing(sun::ast::UsingAST &usingDecl);

  /**
   * Resolve a source variable's type, check its initializer, and declare its
   * binding. Used for both locals and tracked global definitions.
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
   * Reports whether the declaration registry tracks this node as a global of
   * the current scope. A second declaration of a name is not tracked, and is
   * reported as a duplicate when it is declared.
   */
  bool isTrackedGlobal(const sun::ast::VariableCreationAST &varCreate);

  /**
   * Registers an analyzed module variable under the module's qualified
   * names, so `module.name` finds it.
   */
  void registerModuleVariable(sun::ast::VariableCreationAST &varCreate);

  /** Owns a native declaration's resolved signature and diagnostic origin. */
  struct NativeFunctionSignature {
    sun::types::TypePtr type;
    std::string name;
    sun::support::SourceLocation location;
    bool variadic;
  };

  /** Reject incompatible native call signatures across source and imports.
   * Differences confined to ordinary pointer contracts produce a warning. */
  void registerNativeFunction(const sun::ast::PrototypeAST &proto,
                              const std::vector<sun::types::TypePtr> &params,
                              sun::types::TypePtr returnType);

  // Shared by source and imported declarations for this analysis session.
  std::map<std::string, NativeFunctionSignature> nativeFunctions_;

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
                               const sun::support::SourceLocation &location);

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
      std::optional<sun::support::SourceLocation> loc = std::nullopt,
      bool allowByValueObjects = false);

  /**
   * The variables a lambda captures, marking the ones its `[ref x]` list asks
   * to capture by reference.
   */
  std::vector<sun::semantic_analysis::Capture> buildCaptures(
      const sun::ast::LambdaAST &lambda);
};
}  // namespace sun::semantic_analysis
