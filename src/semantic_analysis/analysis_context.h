/** @file Owns private worker facts and navigates shared program environments.
 * AnalysisSession retains shared contracts. Explicit preparation access
 * remains serial until publication is synchronized.
 */

#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "semantic_analysis/access_checker.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/analysis_session.h"
#include "semantic_analysis/type_registry.h"
#include "support/source_location.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
using sun::support::SourceFileId;

/** Identifies the active frontend operation and restricts body analysis.
 * For example, CollectDeclarations must not enter callable bodies.
 * These phases do not imply immutable contract publication.
 */
enum class SemanticAnalysisPhase {
  OutsideProgramAnalysis,
  ImportMoonLibraries,
  RegisterDeclarations,
  BindUsingStatements,
  MergePartialClasses,
  CollectDeclarations,
  EvaluateConstants,
  AnalyzeBodies,
  CheckLibraryAssertions,
  FinishAnalysis
};

/**
 * Owns one worker's checking facts, lexical position, and lookup operations.
 * For example, two workers share a AnalysisSession but enter different module
 * fragments without changing each other's facts or current scope. AccessContext
 * supplies lookup services; visibility follows each lookup's lexical origin.
 */
class AnalysisContext : public AccessContext {
 public:
  /** Track nested declaration collection independently of specialization jobs.
   */
  class CollectDeclarationsGuard {
    AnalysisContext &context_;

   public:
    /** Enter declaration collection for this context. */
    explicit CollectDeclarationsGuard(AnalysisContext &context)
        : context_(context) {
      ++context_.collectDeclarationsDepth_;
    }

    /** Restore collection depth on success or failure. */
    ~CollectDeclarationsGuard() { --context_.collectDeclarationsDepth_; }

    /** Keep each collection interval owned by one guard. */
    CollectDeclarationsGuard(const CollectDeclarationsGuard &) = delete;
    /** Prevent duplicate collection interval ownership. */
    CollectDeclarationsGuard &operator=(const CollectDeclarationsGuard &) =
        delete;
  };

  /** Restore source context after declaration analysis or specialization. */
  struct SourceFileGuard {
    AnalysisContext &ctx;
    SourceFileId saved;
    LexicalScope *savedScope;

    /** Select a prepared file environment; leave the context intact on failure.
     */
    SourceFileGuard(AnalysisContext &c, SourceFileId id)
        : ctx(c), saved(c.sourceFileId_), savedScope(c.currentScope_) {
      if (id) {
        ctx.selectSourceFile(id);
        ctx.sourceFileId_ = id;
      }
    }

    /** Restore the lexical entry point and its source file. */
    ~SourceFileGuard() {
      ctx.sourceFileId_ = saved;
      ctx.currentScope_ = savedScope;
    }

    /** Changes the active source file and saves the previous source context. */
    SourceFileGuard(const SourceFileGuard &) = delete;
    /** Disallows assignment so ownership and object identity cannot be
     * duplicated. */
    SourceFileGuard &operator=(const SourceFileGuard &) = delete;
  };

  // ---- Scope and location guards -----------------------------------------

  /**
   * Make `target` the current scope for the enclosed block (restored on
   * exit, including by exception). Generic instantiation uses it to analyze
   * a template's body in the scope the template was declared in.
   */
  struct ScopeSwitchGuard {
    AnalysisContext &ctx;
    LexicalScope *saved;

    /** Temporarily switches semantic lookup to another scope. */
    ScopeSwitchGuard(AnalysisContext &c, LexicalScope *target)
        : ctx(c), saved(c.currentScope_) {
      if (target) {
        ctx.enterScope(*target);
      }
    }

    /** Restores the semantic scope active before the guard was created. */
    ~ScopeSwitchGuard() { ctx.currentScope_ = saved; }

    /** Temporarily switches semantic lookup to another scope. */
    ScopeSwitchGuard(const ScopeSwitchGuard &) = delete;
    /** Disallows assignment so ownership and object identity cannot be
     * duplicated. */
    ScopeSwitchGuard &operator=(const ScopeSwitchGuard &) = delete;
  };

  /** Resolve a declaration in its registered scope and source file.
   * For example, specializing an imported template retains its private using
   * statements. Both contexts are restored when the guard leaves scope,
   * including on failure.
   */
  class DeclarationScopeGuard {
    ScopeSwitchGuard scope_;
    SourceFileGuard file_;

   public:
    /** Enter the defining context; missing scope registration is an error.
     * @param context Analysis context owning the declaration's frontend inputs.
     * @param declaration Reserved declaration identity.
     */
    DeclarationScopeGuard(AnalysisContext &context, DeclarationId declaration);
  };

  /**
   * Record the expression being analyzed for the enclosed block, so an access
   * denial raised deep inside a lookup can still point at source.
   */
  struct LocationGuard {
    AnalysisContext &ctx;

    /** Changes the diagnostic source position and saves the previous position.
     */
    LocationGuard(AnalysisContext &c, const sun::support::SourceLocation &loc)
        : ctx(c) {
      ctx.locationStack_.push_back(&loc);
    }

    /** Restores the source position used for subsequent diagnostics. */
    ~LocationGuard() { ctx.locationStack_.pop_back(); }

    /** Changes the diagnostic source position and saves the previous position.
     */
    LocationGuard(const LocationGuard &) = delete;
    /** Disallows assignment so ownership and object identity cannot be
     * duplicated. */
    LocationGuard &operator=(const LocationGuard &) = delete;
  };

 private:
  friend class SemanticAnalyzer;

  /** Keep shared storage alive until all private facts have been destroyed. */
  std::shared_ptr<AnalysisSession> analysisSession_;
  sun::support::SourceFileId sourceFileId_ = 0;
  size_t collectDeclarationsDepth_ = 0;
  ExpressionFacts expressionFacts_;
  LexicalScope *currentScope_ = nullptr;
  std::shared_ptr<sun::types::ClassType> currentClass_;
  std::vector<const sun::support::SourceLocation *> locationStack_;
  int moonScopeDepth_ = 0;
  SemanticAnalysisPhase phase_ = SemanticAnalysisPhase::OutsideProgramAnalysis;
  /** Completed prerequisite bodies whose operations belong to this worker. */
  std::set<const ast::FunctionAST *> prerequisiteBodies_;
  /** Active prerequisite requests used to reject dependency cycles. */
  std::set<const ast::FunctionAST *> prerequisiteBodiesInProgress_;

 public:
  /** Return the scope to enter for a file, preparing it when needed.
   * For example, return App's fragment in b.sun without leaving App in a.sun.
   * Namespace scopes may prepare another file or module fragment; local scopes
   * can only reuse their current file. This does not enter the returned scope.
   * @param file Source-file local ID; zero keeps the current scope.
   * @return Existing or newly prepared scope for an explicit scope switch.
   */
  LexicalScope &prepareScopeForFile(SourceFileId file);

  /** Whether type declarations are being collected before body analysis. */
  bool isCollectingDeclarations() const {
    return collectDeclarationsDepth_ != 0;
  }

  /** Start in the session's default file environment with builtin functions. */
  explicit AnalysisContext(std::shared_ptr<AnalysisSession> analysisSession);

  /** Keep checking facts and scope positions owned by exactly one worker. */
  AnalysisContext(const AnalysisContext &) = delete;
  /** Prevent replacing a worker's state through another worker's aliases. */
  AnalysisContext &operator=(const AnalysisContext &) = delete;

  // ---- Shared state ------------------------------------------------------

  /** Frontend nominal types owned by the analysis session. */
  const std::shared_ptr<sun::semantic_analysis::TypeRegistry> &types() const {
    return analysisSession().types;
  }

  /** Read prepared contracts and lookup data shared by all analyzers. */
  const AnalysisSession &analysisSession() const { return *analysisSession_; }

  /** Validate and close initial registration before ordinary body checking.
   * For example, every analyzer sharing this session loses preparation access
   * together. Completed prerequisite facts and operations remain owned here.
   * @return Session with initial registration closed.
   */
  const AnalysisSession &finishDeclarationPreparation();

  /** Reserve identities for generated syntax without reopening source setup.
   * @param expression Generated declaration or subtree to register.
   * @param owner Enclosing declaration local ID, if any.
   * @param origin Original syntax providing generated identity provenance.
   */
  void registerGeneratedDeclarations(const ast::ExprAST &expression,
                                     DeclarationId owner,
                                     const ast::ExprAST *origin);

  /** Register the retained definition environment of a new declaration. */
  void registerDeclarationDefinitionScope(DeclarationId id,
                                          LexicalScope *scope);
  /** Associate generated syntax with its reserved declaration local ID. */
  void bindDeclarationSyntax(DeclarationId id, const ast::ExprAST *syntax);
  /** Retain a specialization's freshly constructed parameter environment. */
  void bindDeclarationParameterScope(DeclarationId id, ParameterScope &scope);
  /** Prepare lifetime bindings in a declaration's retained environment. */
  ParameterScope *prepareDeclarationParameterScope(DeclarationId id);
  /** Supply fixed parameter types, preserving already prepared signatures. */
  void setCallableParamTypes(DeclarationId id,
                             std::vector<sun::types::TypePtr> types);
  /** Supply a result type, preserving an already prepared signature. */
  void setCallableReturnType(DeclarationId id, sun::types::TypePtr type);
  /** Supply resolved parameter-pack elements for a specialization. */
  void setCallableVariadicTypes(DeclarationId id,
                                std::vector<sun::types::TypePtr> types);
  /** Supply captures, preserving an already prepared closure contract. */
  void setCallableCaptures(DeclarationId id,
                           const std::vector<Capture> &captures);
  /** Discard unfinished inputs after the canonical callable is published. */
  void completeCallablePreparation(DeclarationId id);

  /** Read completion shared across checking tasks. */
  bool isSourceExtensionMerged(const ast::ClassDefinitionAST *extension) const {
    return analysisSession_->isSourceExtensionMerged(extension);
  }

  /** Retain completion for subsequent checking tasks. */
  void markSourceExtensionMerged(const ast::ClassDefinitionAST *extension) {
    analysisSession_->markSourceExtensionMerged(extension);
  }

  /** Read completion shared across checking tasks. */
  bool isClassContractPrepared(DeclarationId id) const {
    return analysisSession_->isClassContractPrepared(id);
  }

  /** Retain completion for subsequent checking tasks. */
  void markClassContractPrepared(DeclarationId id) {
    analysisSession_->markClassContractPrepared(id);
  }

  /** Read completion shared across checking tasks. */
  bool isInterfaceShapePrepared(DeclarationId id) const {
    return analysisSession_->isInterfaceShapePrepared(id);
  }

  /** Retain completion for subsequent checking tasks. */
  void markInterfaceShapePrepared(DeclarationId id) {
    analysisSession_->markInterfaceShapePrepared(id);
  }

  /** Return whether this is the first request to check this interface body. */
  bool markInterfaceBodyAnalyzed(DeclarationId id) {
    return analysisSession_->markInterfaceBodyAnalyzed(id);
  }

  /** Read an explicit global annotation retained during collection. */
  sun::types::TypePtr getPreparedGlobalType(
      const ast::VariableCreationAST &syntax) const {
    return analysisSession_->getPreparedGlobalType(syntax);
  }

  /** Retain an explicit global annotation for later tasks. */
  void retainPreparedGlobalType(const ast::VariableCreationAST &syntax,
                                sun::types::TypePtr type) {
    analysisSession_->retainPreparedGlobalType(syntax, std::move(type));
  }

  /** Retain the first native signature for shared compatibility checks. */
  std::pair<const NativeFunctionSignature &, bool> retainNativeFunction(
      const std::string &symbol, NativeFunctionSignature signature) {
    return analysisSession_->retainNativeFunction(symbol, std::move(signature));
  }

  /** Whether another checking task already populated this nominal contract. */
  bool isNominalContractPrepared(DeclarationId id) const {
    return analysisSession_->isNominalContractPrepared(id);
  }

  /** Retain nominal preparation progress across checking task lifetimes. */
  bool markNominalContractPrepared(DeclarationId id) {
    return analysisSession_->markNominalContractPrepared(id);
  }
  /** Start resolving a new class shape, or reuse its completed shape. */
  bool beginClassShapePreparation(DeclarationId id);
  /** Mark the class's fields and explicit method signatures ready. */
  void completeClassShapePreparation(DeclarationId id);
  /** Retain a class-shape failure for subsequent requests. */
  void failClassShapePreparation(DeclarationId id);
  /** Retain a resolved alias without replacing a previously prepared target. */
  void cacheTypeDeclaration(DeclarationId id, sun::types::TypePtr type);
  /** Publish a completed constant or startup decision without replacing it. */
  const constants::GlobalInitRecord &cacheGlobalInitializer(
      const ast::ExprAST &global, constants::GlobalInitRecord record);

  /** Request and finish generated work through the session's serial service. */
  GenericSpecializer &specializer() { return analysisSession_->specializer; }

  /** Access session-owned names during declaration preparation. */
  DeclarationNames &declarationNames() {
    return analysisSession_->declarationNames;
  }

  /** Read prepared source and generated declaration names. */
  const DeclarationNames &declarationNames() const {
    return analysisSession().declarationNames;
  }

  /** Access checking decisions owned by this analysis context. */
  ExpressionFacts &expressionFacts() { return expressionFacts_; }

  /** Read inferred types without modifying syntax or analysis state. */
  const ExpressionFacts &expressionFacts() const { return expressionFacts_; }

  /** Access the current lexical environment, including its file-local using
   * bindings.
   */
  LexicalScope &currentScope() { return *currentScope_; }

  /** Inspect the current lexical environment. */
  const LexicalScope &currentScope() const { return *currentScope_; }

  /** Look up a variable from the retained lexical origin with use-site
   * diagnostics. */
  const VariableInfo *lookupVariable(const std::string &name);

  /** The global scope, for debugging and visualization. */
  LexicalScope &rootScope() { return *analysisSession().rootScope; }

  /** Returns the outermost scope containing the analyzed program. */
  const LexicalScope &rootScope() const { return *analysisSession().rootScope; }

  /** Set the class whose body is being analyzed, so `this` resolves to it. */
  void setCurrentClass(std::shared_ptr<sun::types::ClassType> classType);
  /** The class whose body is being analyzed, or null outside one. */
  std::shared_ptr<sun::types::ClassType> getCurrentClass() const;
  // ---- Scope navigation --------------------------------------------------

  /** Create a child of the current scope and enter it.
   * For example, the default creates a block scope for local declarations.
   * @param type Kind of child scope; file and module scopes use preparation
   * APIs.
   */
  void createAndEnterScope(ScopeType type = ScopeType::Block);

  /** Make an existing scope current; the global scope requires a prepared
   * active-file environment. Failure leaves the context intact.
   */
  void enterScope(LexicalScope &scope);

  /** Create and enter an environment for type and lifetime parameters.
   * For example, a specialization binds T to i32 beneath its definition scope.
   * @param params Type parameter names to bind.
   * @param args Types corresponding to those names.
   * @return Retained parameter scope, now current in this context.
   */
  ParameterScope &enterTypeParamScope(
      const std::vector<std::string> &params,
      const std::vector<sun::types::TypePtr> &args);
  /** Enter a prepared module fragment; fail without changing scopes if absent.
   */
  void enterModuleScope(const std::string &moduleName);
  /** Enter a module fragment, creating it if absent during registration. */
  void enterOrCreateModuleScope(const std::string &moduleName);
  /** Enter a class scope with qualified name for proper scope path. */
  void enterClassScope(const sun::semantic_analysis::QualifiedName &className);
  /** Enter an interface scope with qualified name for proper scope path. */
  void enterInterfaceScope(
      const sun::semantic_analysis::QualifiedName &interfaceName);
  /**
   * Enter a function scope with the function's signature for nested function
   * qualified names. The signature should be "funcName(paramType1,paramType2)".
   * funcName is the qualified name of the function.
   * Generic specializations may contain typed match arms absent from their
   * result type.
   */
  void enterFunctionScope(const std::string &funcSig,
                          const sun::semantic_analysis::QualifiedName &funcName,
                          bool canThrow = false,
                          sun::types::TypePtr returnType = nullptr,
                          bool isGenericSpecialization = false);
  /**
   * Make the parent scope current again. The scope itself stays in the tree
   * for debugging and visualization.
   */
  void exitScope();

  /** True when not inside any function scope (i.e. at module/global level). */
  bool isAtModuleLevel() const { return currentScope().isAtModuleLevel(); }

  /** Nearest enclosing function scope, or nullptr at module/global level. */
  FunctionScope *currentFunctionScope() const {
    for (auto *s = currentScope_; s != nullptr; s = s->parent) {
      if (s->getType() == ScopeType::Function) {
        return static_cast<FunctionScope *>(s);
      }
    }
    return nullptr;
  }

  /**
   * Return type of the nearest enclosing function scope (null outside
   * functions or when unresolved); used for return-position inference.
   */
  sun::types::TypePtr currentFunctionReturnType() const;
  // ---- Names and module paths -------------------------------------------

  /**
   * Get the current scope path as a vector of segments.
   * e.g., inside "module A { module B { } }", returns {"A", "B"}.
   */
  std::vector<std::string> getCurrentScopePath() const;
  /**
   * True when the name refers to a module, so `x.y` can be read as a
   * qualified name rather than a member access on a value.
   */
  bool isModuleName(const std::string &name) const;
  /**
   * Traverse retained module fragments to find a module by dot-separated
   * path (e.g., "std" or "std.collections"). Returns nullptr if not found.
   */
  LexicalScope *lookupModuleScope(const std::string &dotPath) const;
  /**
   * Get the full module path including library scope hashes.
   * e.g., "b" -> "$hash$.b" if b is inside a library scope.
   */
  std::string getFullModulePath(const std::string &visiblePath) const;
  /**
   * Find a symbol in a specific module path (dot-separated, user-visible),
   * traversing library scopes transparently: findSymbolInModule("b",
   * "get_version") finds b.get_version even if b is inside a library scope
   * like $hash$.b. Optional filterKind restricts to a specific symbol type
   * (None = any). Optional argTypes selects the matching overload when the
   * symbol is a function; without it the first registered overload is
   * returned. Throws when the same name is found in several libraries.
   */
  SymbolMatch findSymbolInModule(
      const std::string &modulePath, const std::string &name,
      SymbolKind filterKind = SymbolKind::None,
      const std::vector<sun::types::TypePtr> *argTypes = nullptr) const;
  /**
   * Resolve a bare name against the `using` statements in scope, giving the
   * qualified name it refers to (the name itself when nothing matches).
   */
  sun::semantic_analysis::QualifiedName resolveNameWithUsings(
      const std::string &name) const;
  /** Record the path and target of a using statement. */
  void addUsingStatement(const UsingStatementInfo &statement);
  /** Add a scope-based using binding. */
  void addUsingBinding(const UsingBinding &binding);
  /** Get all active using statements (from all enclosing scopes). */
  std::vector<UsingStatementInfo> getActiveUsingStatements() const;
  // ---- Unsafe context ---------------------------------------------------

  /** Check if we're currently inside an unsafe block. */
  bool isInUnsafeBlock() const;
  /** Enter an unsafe block (increments the unsafe depth counter). */
  void enterUnsafeBlock();
  /** Leave an unsafe block (decrements the unsafe depth counter). */
  void exitUnsafeBlock();

  /**
   * Are we analyzing the stubs a moon import carries? A stub keeps only its
   * signature — the body is stripped to an empty block — so checks about what
   * a body does (such as returning on every path) do not apply there.
   */
  bool isInMoonScope() const { return moonScopeDepth_ > 0; }

  /** Enter a moon import's stub scope. */
  void enterMoonScope() { ++moonScopeDepth_; }

  /** Leave a moon import's stub scope. */
  void exitMoonScope() {
    if (moonScopeDepth_ > 0) {
      --moonScopeDepth_;
    }
  }

  // ---- Variables ---------------------------------------------------------

  /**
   * Resolve a caller-relative module path and literal variable name.
   * An empty path performs lexical lookup. The result retains the selected
   * declaration local ID; callers need not resolve its name again.
   */
  const VariableInfo *lookupQualifiedVariable(
      const QualifiedName &qualifiedName);
  /**
   * Narrow a variable's type for the rest of the current scope, after an
   * `_is<T>` guard proved it holds a T.
   */
  void narrowVariable(const std::string &varName,
                      sun::types::TypePtr narrowedType);
  /**
   * The narrowed type in effect for a variable, or its original type when no
   * guard applies. The more specific of the two wins (class over interface).
   */
  sun::types::TypePtr getNarrowedType(const std::string &varName,
                                      sun::types::TypePtr originalType) const;
  // ---- Functions ---------------------------------------------------------

  /**
   * Select an overload by preferred argument types, then by their alternatives.
   * Returns nullopt when no overload matches.
   */
  std::optional<DeclarationId> lookupFunction(
      const std::string &name,
      const std::vector<FunctionArgumentType> &argTypes,
      std::optional<sun::support::SourceLocation> loc = std::nullopt) const;
  /** Every overload declared under the given name. */
  std::vector<DeclarationId> getAllFunctions(const std::string &name) const;
  /** Find a function by its dotted name (`a.b.f`); undotted names never match.
   */
  DeclarationId lookupQualifiedFunction(const std::string &qualifiedName) const;
  /**
   * Look up a generic function by name. Tries the direct name first, then
   * falls back to enclosing function prefix + name (for nested generic
   * functions).
   */
  DeclarationId lookupGenericFunction(const std::string &name) const;
  // ---- Types: classes, interfaces, enums and their templates -------------

  /** Find a class by name in the scope chain (null when there is none). */
  std::shared_ptr<sun::types::ClassType> lookupClass(
      const std::string &name) const;
  /** Find a generic class template by name in the scope chain. */
  DeclarationId lookupGenericClass(const std::string &name) const;
  /** Return the selected local ID when its record describes this template
   * kind. */
  DeclarationId lookupGenericClass(
      sun::semantic_analysis::DeclarationId id) const;
  /**
   * Find an interface by name in the scope chain, falling back to the builtin
   * interfaces (IError).
   */
  std::shared_ptr<sun::types::InterfaceType> lookupInterface(
      const std::string &name) const;
  /** Find a generic interface template by name in the scope chain. */
  DeclarationId lookupGenericInterface(const std::string &name) const;
  /** Return the selected local ID when its record describes this template
   * kind. */
  DeclarationId lookupGenericInterface(
      sun::semantic_analysis::DeclarationId id) const;
  /** Find an enum by name in the scope chain (null when there is none). */
  std::shared_ptr<sun::types::EnumType> lookupEnum(
      const std::string &name) const;
  /** Find a generic enum template by name in the scope chain. */
  DeclarationId lookupGenericEnum(const std::string &name) const;
  /** Return the selected local ID when its record describes this template
   * kind. */
  DeclarationId lookupGenericEnum(
      sun::semantic_analysis::DeclarationId id) const;
  /** Retrieve a module already selected by its declaration identity. */
  LexicalScope *lookupModuleScope(
      sun::semantic_analysis::DeclarationId id) const;
  /** Require the original nominal declaration, without source-name fallback. */
  sun::semantic_analysis::DeclarationId requireDeclaration(
      const sun::semantic_analysis::PersistentDeclarationId &key,
      const std::string &exporter = "",
      std::optional<sun::types::Type::Kind> expectedKind = std::nullopt,
      const std::string &displayName = "") const;
  // ---- Type parameters and aliases ---------------------------------------

  /** The type a type parameter is bound to, searching outwards (null if none).
   */
  sun::types::TypePtr findTypeParameter(const std::string &name) const;
  /** Read a prepared `declare` alias target, searching lexical parents.
   * Returns null if the nearest alias is unprepared or no alias is bound.
   */
  sun::types::TypePtr findTypeAlias(const std::string &name) const;

  /** The file whose using statements are visible during the current operation.
   */
  SourceFileId currentSourceFileId() const { return sourceFileId_; }

  /** The innermost location a LocationGuard recorded, if any. */
  std::optional<sun::support::SourceLocation> currentLocation() const;
  /** Register a variable binding and retain its original declaration scope.
   * For example, a catch binding records its handler scope, while capturing an
   * existing variable does not change the scope where that variable was
   * defined.
   * @param name Name introduced in the current scope.
   * @param type Resolved binding type.
   * @param isParam Whether the binding is a function parameter.
   * @param isConst Whether assignment to the binding is prohibited.
   * @param declarationId Reserved identity, or absent for a synthetic binding.
   * @param captureKind Capture mode, or absent for an ordinary variable.
   * @param isCatchBinding Whether the binding names a caught exception.
   */
  void declareVariable(const std::string &name, sun::types::TypePtr type,
                       bool isParam = false, bool isConst = false,
                       DeclarationId declarationId = {},
                       std::optional<CaptureKind> captureKind = std::nullopt,
                       bool isCatchBinding = false);
  /** Read a callable's current contract for scope lookup. */
  CallableInputs readCallable(DeclarationId id) const override;

  /** Read source syntax through its owning frontend state. */
  const sun::ast::ExprAST *getDeclarationSyntax(
      DeclarationId id) const override {
    return analysisSession().getDeclarationSyntax(id);
  }

  // ---- Access control ----------------------------------------------------
  //
  // Module-level items are filtered inside the scope lookups (AccessFilter in
  // lexical_scope.h) via the AccessContext this class implements; class and
  // interface members are checked where they are resolved on the type.
  // "Which module is asking" is always the nearest Module scope on the stack:
  // generic bodies are analyzed inside their definition scope (see
  // ScopeSwitchGuard), so no override is needed.

  /** The module asking for access: the nearest module scope on the stack. */
  sun::semantic_analysis::DeclarationId currentModuleId() const;

  /** Access declaration bindings while resolving source and generated syntax.
   */
  sun::semantic_analysis::DeclarationRegistry &declarationRegistry() {
    return analysisSession_->declarationRegistry;
  }

  /** Read the declaration table used for lookup and access checking. */
  const sun::semantic_analysis::DeclarationRegistry &declarationRegistry()
      const override {
    return analysisSession().declarationRegistry;
  }

  /** Report that `item` is not reachable from here, pointing at source. */
  [[noreturn]] void denyAccess(
      const sun::semantic_analysis::ItemRef &item) const override;

  /** Throw at `loc` unless `item` is reachable from the current module. */
  void requireAccessible(const sun::semantic_analysis::ItemRef &item,
                         const sun::support::SourceLocation &loc) const {
    sun::semantic_analysis::requireAccessible(currentModuleId(), item, loc,
                                              declarationRegistry());
  }

  /** The same, pointing at the innermost recorded location. */
  void requireAccessible(const sun::semantic_analysis::ItemRef &item) const {
    if (!isAccessible(item)) {
      denyAccess(item);
    }
  }

  /** True when `item` is reachable from the current module. */
  bool isAccessible(const sun::semantic_analysis::ItemRef &item) const {
    return sun::semantic_analysis::isAccessible(currentModuleId(), item,
                                                declarationRegistry());
  }

  /**
   * A class field by name: nullptr when it does not exist; throws when it
   * exists but is not accessible from here.
   */
  const sun::types::ClassField *accessibleField(
      const sun::types::ClassType &cls, const std::string &name,
      const sun::support::SourceLocation &loc) const;
  /** The same for a class method, taking the first overload of that name. */
  const sun::types::ClassMethod *accessibleMethod(
      const sun::types::ClassType &cls, const std::string &name,
      const sun::support::SourceLocation &loc) const;
  /** The same, picking the overload that matches the argument types. */
  const sun::types::ClassMethod *accessibleMethodForArgs(
      const sun::types::ClassType &cls, const std::string &name,
      const std::vector<sun::types::TypePtr> &argTypes,
      const sun::support::SourceLocation &loc) const;
  /** An interface field by name, with the same access rules as a class's. */
  const sun::types::InterfaceField *accessibleField(
      const sun::types::InterfaceType &iface, const std::string &name,
      const sun::support::SourceLocation &loc) const;
  /** An interface method by name, with the same access rules as a class's. */
  const sun::types::InterfaceMethod *accessibleMethod(
      const sun::types::InterfaceType &iface, const std::string &name,
      const sun::support::SourceLocation &loc) const;
  /**
   * A module named by user code (`a.b`, `using a.b;`, `b.f()`): every
   * module on its path must be visible from here.
   */
  void requireModuleAccessible(const LexicalScope &moduleScope,
                               const sun::support::SourceLocation &loc) const;

 private:
  /** Access initial registration before the shared preparation boundary.
   * For example, source passes register modules before body checking starts.
   * Throws after any analyzer finishes preparation of this shared interface.
   * Late construction must use the individual state operations.
   */
  AnalysisSession &prepareAnalysisSession();

  /** Select an existing namespace fragment without preparing its environment.
   */
  void selectSourceFile(SourceFileId file);

  /** Register missing builtin declarations and bindings in the shared root. */
  void registerBuiltinFunctions();
};

}  // namespace sun::semantic_analysis
