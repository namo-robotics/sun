// lexical_scope.h — Scope structures and symbol lookup types

#pragma once
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "ast.h"
#include "semantic_analysis/access_checker.h"
#include "semantic_analysis/call_analysis/callable_signature.h"
#include "semantic_analysis/capture.h"
#include "semantic_analysis/declarations/lifetime_use.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/module_path.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/visibility.h"
#include "types/types.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
struct ProgramInterface;
class TypeRegistry;
using sun::ast::FunctionAST;
using sun::support::SourceFileId;

/** An argument's preferred type and other types its value can adopt. */
struct FunctionArgumentType {
  sun::types::TypePtr preferred;
  std::vector<sun::types::TypePtr> alternatives;
};

/**
 * Information about a variable in the symbol table
 */
struct VariableInfo {
  sun::types::TypePtr type;
  bool isGlobal;         // Declared at module level (not inside a function)
  bool isFunctionParam;  // Is it a parameter vs let binding
  // Set when the name is a lambda/function capture rather than an ordinary
  // local, and says how it was taken. Empty for everything else.
  std::optional<sun::semantic_analysis::CaptureKind> captureKind;
  bool isConst = false;  // `const x`: the binding and its value never change
  sun::semantic_analysis::QualifiedName
      qualifiedName;  // Full qualified name (empty for locals)
  sun::semantic_analysis::Visibility visibility =
      sun::semantic_analysis::Visibility::Private;  // globals only
  bool isCExtern = false;  // Native code owns this global's storage
  sun::semantic_analysis::DeclarationId declarationId;
  bool isCatchBinding = false;
};

/**
 * A global that is used before its declaration has been analyzed: the node
 * that declares it, and the file or module scope its initializer belongs to.
 */
struct UnanalyzedGlobal {
  sun::ast::VariableCreationAST* node = nullptr;
  struct LexicalScope* scope = nullptr;

  /** True when there is a global to analyze. */
  explicit operator bool() const { return node != nullptr; }
};

/** Temporary values used while resolving or checking a callable.
 * Completed signatures live in declaration records; scopes never retain this
 * projection. For example, overload diagnostics read it for one candidate.
 */
struct CallableInputs {
  sun::types::TypePtr returnType;
  std::vector<sun::types::TypePtr> paramTypes;
  std::vector<sun::semantic_analysis::Capture> captures;
  sun::semantic_analysis::QualifiedName qualifiedName;  // Full qualified name
  bool canThrow = false;  // Whether this function can throw (declared with ,
                          // IError)
  // C-style trailing varargs (`extern function printf(fmt: ..., ...)`).
  // Calls may supply more arguments than paramTypes lists.
  bool isCVariadic = false;
  // Declared with `extern function` — calling it leaves Sun's checked world,
  // so call sites are gated on `unsafe`.
  bool isCExtern = false;
  sun::semantic_analysis::Visibility visibility =
      sun::semantic_analysis::Visibility::Private;
  sun::semantic_analysis::DeclarationId declarationId;
  bool isForwardDeclaration = false;
};

/** Name and exact-signature indexes containing only declaration identities.
 * For example, replacing a forward promise preserves its overload position.
 */
class FunctionLookupIndex {
  std::unordered_map<CallableSignature, DeclarationId, CallableSignatureHash>
      bySignature_;
  std::unordered_map<std::string, std::vector<DeclarationId>> byName_;

 public:
  /** Register an exact signature, preserving its position on replacement. */
  void setDeclaration(const CallableSignature& signature,
                      DeclarationId declaration) {
    auto [found, inserted] = bySignature_.emplace(signature, declaration);
    auto& named = byName_[signature.name];
    if (inserted) {
      named.push_back(declaration);
    } else if (found->second != declaration) {
      std::replace(named.begin(), named.end(), found->second, declaration);
      found->second = declaration;
    }
  }

  /** Return the declaration for an exact signature, or an absent local ID. */
  DeclarationId findDeclaration(const CallableSignature& signature) const {
    const auto found = bySignature_.find(signature);
    return found == bySignature_.end() ? DeclarationId{} : found->second;
  }

  /** Read overload identities in registration order. */
  const std::vector<DeclarationId>* getOverloads(
      const std::string& name) const {
    const auto found = byName_.find(name);
    return found == byName_.end() ? nullptr : &found->second;
  }
};

/**
 * Type of scope in the scope tree
 */
enum class ScopeType {
  Global,      // Top-level (program) scope
  Module,      // File-specific fragment of a logical module
  Class,       // Class definition scope
  Interface,   // Interface definition scope
  Function,    // Function or lambda body scope
  Block,       // Block scope (if, while, for, etc.)
  Parameters,  // Lexical bindings for type and lifetime parameters
  File         // Invisible source-file environment
};

/**
 * Path and target recorded from a using statement for metadata and lookup.
 */
struct UsingStatementInfo {
  std::string namespacePath;  // "std" or "std.nested"
  std::string target;         // "Vec" for specific, "*" for wildcard
  bool isWildcard;            // true if target == "*" (using std;)

  /** Records the selected scope path and the name selected from it. */
  UsingStatementInfo(std::string nsPath, std::string t)
      : namespacePath(std::move(nsPath)),
        target(std::move(t)),
        isWildcard(target == "*") {}
};

// Forward declaration for scope pointer in UsingBinding
struct LexicalScope;

/**
 * A resolved using statement referencing a symbol or all names in another scope
 */
struct UsingBinding {
  std::string localName;  // How the symbol is referred to locally ("Vec")
  LexicalScope* sourceScope;       // Scope containing the selected declaration
  std::string sourceName;          // Name in the source scope ("Vec")
  bool isWildcard;  // true for "using std;" (localName/sourceName unused)

  /** Creates a binding from a local name to its source declaration. */
  UsingBinding() : sourceScope(nullptr), isWildcard(false) {}

  /** Creates a binding from a local name to its source declaration. */
  UsingBinding(std::string local, LexicalScope* src, std::string srcName)
      : localName(std::move(local)),
        sourceScope(src),
        sourceName(std::move(srcName)),
        isWildcard(false) {}

  /** Creates a using binding that exposes names from the supplied scope. */
  static UsingBinding wildcard(LexicalScope* src) {
    UsingBinding b;
    b.sourceScope = src;
    b.isWildcard = true;
    return b;
  }
};

// -------------------------------------------------------------------
// Unified Symbol Lookup System
// Library scopes ($hash$) are transparent - symbols are found through them
// Ambiguity (same name in multiple libraries) causes a compilation error
// -------------------------------------------------------------------

/**
 * Kind of symbol found during lookup
 */
enum class SymbolKind {
  None,
  Module,
  Class,
  GenericClass,
  Interface,
  GenericInterface,
  Enum,
  Function,
  GenericFunction,
  Variable
};

/**
 * Result of a symbol lookup - contains the symbol and where it was found
 */
struct SymbolMatch {
  SymbolKind kind = SymbolKind::None;
  std::string name;        // The source symbol name
  std::string modulePath;  // Full dot-separated path including library hashes
  std::string
      libraryHash;  // The library scope hash (empty if not from library)

  // Type information (one of these will be set based on kind)
  std::shared_ptr<sun::types::ClassType> classType;
  std::shared_ptr<sun::types::InterfaceType> interfaceType;
  std::shared_ptr<sun::types::EnumType> enumType;
  DeclarationId genericClass;
  DeclarationId genericInterface;
  DeclarationId genericFunction;
  DeclarationId function;
  const VariableInfo* variableInfo = nullptr;

  /** Reports whether this object contains no entries. */
  bool empty() const { return kind == SymbolKind::None; }

  /** Reports whether this lookup result refers to a declaration. */
  explicit operator bool() const { return kind != SymbolKind::None; }

  /**
   * Display name for error messages, with library hash segments left out.
   */
  std::string display() const {
    std::string displayPath = displayModulePath(modulePath);
    if (displayPath.empty()) {
      return name;
    }
    return displayPath + "." + name;
  }
};

// Forward declarations
struct GlobalScope;
struct ModuleScope;
struct FunctionScope;
struct ClassScope;
struct InterfaceScope;
struct BlockScope;
struct ParameterScope;

/** A type name's binding before its contract is resolved.
 * For example, a pending class exposes its identity and source annotations.
 * Syntax is absent for bound type parameters, resolved aliases, and
 * declarations without retained source. The definition scope and syntax are
 * borrowed.
 */
struct TypeDeclarationLookup {
  DeclarationId declaration;
  DeclarationKind kind;
  const sun::ast::ExprAST* syntax;
  LexicalScope* definitionScope;
};

/**
 * ===================================================================
 * Access control hooks for symbol lookup
 *
 * Lookups filter out symbols the asking code may not see (see
 * src/semantic_analysis/visibility.h). Each caller supplies its AccessContext
 * for callable contracts and diagnostics. Scope lookups derive visibility and
 * using bindings from their lexical origin. For example, a retained function
 * scope
 * keeps its definition environment when another analyzer reads it.
 * ===================================================================
 */
struct AccessContext {
  /** Destroys this object and releases its owned members. */
  virtual ~AccessContext() = default;
  /** Declaration ownership for this analysis session. */
  virtual const sun::semantic_analysis::DeclarationRegistry&
  declarationRegistry() const = 0;

  /** Read borrowed syntax from the analysis context for a registered
   * declaration. */
  virtual const sun::ast::ExprAST* getDeclarationSyntax(
      DeclarationId id) const = 0;

  /** Read a callable contract for lookup without retaining a signature copy. */
  virtual CallableInputs readCallable(DeclarationId id) const = 0;

  /** Reports why the current scope cannot access the supplied declaration. */
  [[noreturn]] virtual void denyAccess(
      const sun::semantic_analysis::ItemRef& item) const = 0;
};

/** Names owned exclusively by one lexical environment.
 * For example, a function's value parameters and local aliases stay in its
 * scope. Type and lifetime names live in ParameterScope; shared module member
 * names use registry-owned bindings.
 */
struct LexicalScopeBindings {
  FunctionLookupIndex functions;
  std::map<std::string, VariableInfo> variables;
  std::map<std::string, DeclarationId> genericFunctions;
  std::map<std::string, DeclarationId> nominalDeclarations;
  std::map<std::string, DeclarationId> aliasDeclarations;
};

/** Variable lookup information and visibility shared by a module's fragments.
 * Variables are keyed by declaration local ID; source-name bindings live in
 * the registry's separate module-name index. This analysis-only metadata is
 * excluded from published units, and mutations go through registry APIs.
 */
struct ModuleLookupMetadata {
  /** Variable lookup information keyed by declaration local ID. */
  std::map<DeclarationId, VariableInfo> variables;
  /** All fragments must agree on their module's declared visibility. */
  std::optional<Visibility> visibility;
};

/** A lexical environment with name lookup and retained child scopes.
 * Module fragments borrow shared registry tables; local scopes own their
 * tables. Parent links and using bindings always belong to this lexical
 * environment.
 */
struct LexicalScope : public std::enable_shared_from_this<LexicalScope> {
  // ===== Identification (for persistent scopes) =====
  bool isEmbeddedDependency = false;
  // Skip this bundle in transparent lookup.
  std::string scopeName;
  // Display name (module name, source file, etc.)
  std::vector<std::string> scopePath;
  // Scope path segments for qualified names

  bool catchesExceptions = false;
  bool activeExceptionHandler = false;
  // ===== Transient state (all scopes) =====
  std::map<std::string, sun::types::TypePtr> narrowedTypes;
  // Parent scope pointer (tree structure)
  LexicalScope* parent = nullptr;
  // True if this scope was loaded from an external .moon file
  bool isExternal = false;
  // ===== Try/unsafe block tracking (used on any scope) =====
  int unsafeBlockDepth = 0;
  bool inUnsafeContext = false;

 private:
  /** Names owned by this lexical environment. */
  LexicalScopeBindings bindings;
  std::vector<UsingStatementInfo> usingStatements_;
  std::vector<UsingBinding> usingBindings_;
  bool lookupBindingsFrozen_ = false;

  /** Protects child attachment and snapshots, not the contents of a child. */
  mutable std::mutex childrenMutex_;
  /** Session-owned children, each constructed by one analysis task. */
  std::vector<std::shared_ptr<LexicalScope>> children_;
  std::map<std::string, std::shared_ptr<LexicalScope>> childModules_;

  /** Borrowed session registry; its owner must outlive this scope tree. */
  DeclarationRegistry& declarations_;
  /** Borrowed canonical type views; the registry outlives this scope tree. */
  const TypeRegistry& types_;

 public:
  /** Create a lexical environment borrowing its session registry.
   * For example, module fragments borrow shared declaration views while their
   * lexical bindings stay in the scope.
   * @param declarations Registry that must outlive the scope tree.
   * @param types Canonical type registry that must outlive the scope tree.
   */
  explicit LexicalScope(DeclarationRegistry& declarations,
                        const TypeRegistry& types);

  /** Preserve scope identity and its owned lexical bindings. */
  LexicalScope(const LexicalScope&) = delete;
  /** Scopes cannot replace their identity or owned lexical environment. */
  LexicalScope& operator=(const LexicalScope&) = delete;

  /** Read using bindings prepared in this scope without permitting mutation. */
  const std::vector<UsingBinding>& getUsingBindings() const {
    return usingBindings_;
  }

  /** Record a using statement for metadata, allowing an identical existing
   * entry.
   * @param statement Using statement to retain; a new entry fails after freezing.
   */
  void addUsingStatement(const UsingStatementInfo& statement);

  /** Record a resolved using binding, allowing an identical existing entry.
   * @param binding Using binding to retain; a new entry fails after freezing.
   */
  void addUsingBinding(const UsingBinding& binding);

  /** Reject new using statements/bindings, file scopes, module fragments,
   * and module metadata preparation in this scope and retained descendants.
   * For example, the session preparation boundary freezes its retained scopes.
   * Use ProgramInterface::finishDeclarationPreparation() for that boundary;
   * this method freezes only a scope subtree, not registry registration data.
   * Existing entries remain reusable. New non-module children remain mutable
   * until frozen, but cannot add modules beneath a frozen root. The session
   * also rejects new file-index entries once its root is frozen.
   * Type and lifetime parameters, nominal and alias names, function names,
   * and variable bindings are also guarded.
   * Requires exclusive access; does not publish contents to other tasks.
   */
  void freezeLookupBindings();

  /** Whether preparation may no longer change this scope's lookup bindings. */
  bool areLookupBindingsFrozen() const { return lookupBindingsFrozen_; }

  /** Attach a task's new scope to the session tree with synchronized retention.
   * For example, two tasks can attach distinct specialization scopes beneath
   * the same template definition scope. The caller has exclusive write access
   * to the child during attachment and construction. This operation
   * does not publish the child's completed bindings or semantic contracts.
   * @param child Unattached non-module scope whose parent is set on success.
   */
  void retainChild(std::shared_ptr<LexicalScope> child);

  /** Snapshot retained child identities while other tasks may attach scopes.
   * The returned vector owns references, not copies of mutable scope contents.
   * Reading child bindings requires completion or exclusive task access;
   * debug traversal of their contents runs only after workers join.
   * @return Children in attachment order, which is not a stable worker order.
   */
  std::vector<std::shared_ptr<LexicalScope>> getChildrenSnapshot() const;

  /** Read module fragments established before body workers start.
   * Named module and file preparation must not overlap worker lookup.
   */
  const std::map<std::string, std::shared_ptr<LexicalScope>>&
  getDeclaredModuleChildren() const {
    return childModules_;
  }

  /** Read a prepared module fragment or alias without creating scopes.
   * Aliases select the canonical fragment for this source file.
   * @param name Module name in this lexical environment.
   * @return Retained fragment; throws if it has not been prepared here.
   */
  ModuleScope& getModuleScope(const std::string& name) const;

  /** Find direct module children through shared identities and retained
   * fragments.
   * @return Visible module fragments, preferring this source file when
   * available. The returned map does not change lexical ownership.
   */
  std::map<std::string, std::shared_ptr<LexicalScope>> getModuleChildren()
      const;

  /** Read the source-file local ID retained by the nearest fragment. */
  SourceFileId getSourceFileId() const;

  /** Find the module containing this scope, retaining the lookup's origin. */
  DeclarationId getEnclosingModuleId() const;

  /** Find a lifetime binding in this scope or its lexical parents.
   * For example, a lambda can use a lifetime declared by its enclosing method.
   * @param name Lifetime name without the leading apostrophe.
   * @return Selected binding, or no value when the name is not in scope.
   */
  std::optional<LifetimeUse> findLifetime(const std::string& name) const;

  /** Find a type parameter through this scope's lexical ancestors.
   * For example, a method body inherits its class specialization's T binding.
   * @param name Type parameter name to find.
   * @return Bound type, or null when no parameter environment binds the name.
   */
  sun::types::TypePtr findTypeParameter(const std::string& name) const;

  /** Reserve a nominal name, allowing later passes to reuse the same local ID.
   * For example, class shape preparation reuses the class registered earlier;
   * a different class or enum with that name is a redefinition.
   * @param name Source name within this scope.
   * @param declaration Canonical declaration local ID.
   * @param kind Name used in diagnostics, such as class or interface.
   * @param location Location of the declaration being registered.
   */
  void registerTypeDeclaration(
      const std::string& name, DeclarationId declaration,
      const std::string& kind,
      std::optional<sun::support::SourceLocation> location = std::nullopt);
  /** Destroys this object and releases its owned members. */
  virtual ~LexicalScope() = default;
  /**
   * Get the scope type (virtual - each subclass returns its type)
   */
  virtual ScopeType getType() const = 0;
  // ===== Declaration registration =====
  /** Create or reuse this file's module fragment without entering it.
   * Creation requires mutable file and module indexes here and at the tree
   * root.
   * @param name Source name, including an imported module's alias.
   * @param declaration Existing module local ID, or absent to intern its name.
   * @return The retained lexical module fragment.
   */
  ModuleScope& declareModule(const std::string& name,
                             DeclarationId declaration = {});
  /** Record module metadata and validate visibility during preparation.
   * Requires mutable file and module indexes, even for an existing fragment.
   */
  ModuleScope& declareModule(const sun::ast::ModuleAST& module,
                             const QualifiedName& name,
                             DeclarationId declarationId);
  /** Bind a source alias before resolving its target.
   * For example, a forward alias is found while its target is still pending.
   * Module names use the registry; lexical names stay in this scope. Repeated
   * binding of one declaration is allowed; another alias of that name fails.
   * @param name Source alias name.
   * @param declaration Alias declaration local ID in this session.
   * @param location Location used for duplicate-name diagnostics.
   */
  void registerTypeAliasDeclaration(
      const std::string& name, DeclarationId declaration,
      std::optional<sun::support::SourceLocation> location = std::nullopt);

  /** Find an alias declared directly in this scope, without resolving it.
   * For example, module fragments sharing a module local ID find one binding.
   * @param name Source alias name.
   * @return Alias declaration local ID, or absent when no binding exists.
   */
  DeclarationId findTypeAliasDeclaration(const std::string& name) const;
  /** Register a function prototype (key = name + param types for overloads). */
  void declareFunction(
      const AccessContext& context, const std::string& name,
      DeclarationId declaration,
      std::optional<sun::support::SourceLocation> loc = std::nullopt);
  /** Read concrete overloads in this environment in registration order.
   * For example, reopened fragments read the same registry bindings.
   * @param name Source name to select without following using bindings or
   * parents.
   * @return Independent list of concrete callable declaration local IDs.
   */
  std::vector<DeclarationId> findFunctions(const std::string& name) const;
  /** Select an exact signature without visibility checks or parent traversal.
   * @param context Services for reading prepared callable contracts.
   * @param signature Source name and exact parameter types.
   * @return Matching declaration local ID, or absent when no match exists.
   */
  DeclarationId findFunction(const AccessContext& context,
                             const CallableSignature& signature) const;
  /** Bind a source template or generic intrinsic in this environment.
   * For example, reopened module fragments reuse the same template local ID;
   * a different template with the same name is rejected. Module bindings live
   * in the registry, while lexical bindings stay in the scope.
   * @param name Source name used for lookup.
   * @param declaration Function declaration local ID to mark as a template.
   * @param location Optional source location for collision diagnostics.
   */
  void declareGenericFunction(
      const std::string& name, DeclarationId declaration,
      std::optional<sun::support::SourceLocation> location = std::nullopt);
  /** Find a generic callable in this environment without parent traversal.
   * For example, two module fragments select the same registered template.
   * @param name Source name to select.
   * @return Template declaration local ID, or an absent local ID. Visibility
   * is checked by the caller using the lexical lookup origin.
   */
  DeclarationId findGenericFunction(const std::string& name) const;
  /** Set access and storage metadata on a prepared module or root variable.
   * Requires a scope with registry-owned module bindings.
   * Identical metadata is reusable; changes fail after lookup bindings freeze.
   * For example, bare and qualified reads of app.value share its visibility.
   * @param qualifiedName Qualified source name of the prepared variable.
   * @param visibility Access rule for the module variable.
   * @param isCExtern Whether native code owns the storage.
   * @param declarationId Local ID that must match the prepared binding.
   */
  void setModuleVariableMetadata(const QualifiedName& qualifiedName,
                                 Visibility visibility, bool isCExtern,
                                 DeclarationId declarationId);
  /** Record a variable here, checking reserved names and global shadowing.
   * For example, a mutable local uses false for both isParam and isConst.
   * A name already declared in this scope is rejected; nested scopes can
   * shadow local variables. New bindings fail after lookup bindings freeze.
   * @param context Requesting analysis context supplying declarations and
   * diagnostics.
   * @param name Unqualified variable name used for lookup in this scope.
   * @param type Sun type of the variable.
   * @param isParam Whether the variable is a function parameter rather than
   * an ordinary variable. Defaults to false.
   * @param isConst Whether the binding is read-only. Defaults to false.
   * @param declarationId Existing local ID in the declaration registry, used
   * to retain declaration identity, locate diagnostics, and distinguish a
   * global's own registration from shadowing. An absent local ID is allowed
   * only for lexical bindings; this method does not allocate one.
   * @param captureKind Capture mode, or absent for an ordinary variable.
   * @param isCatchBinding Whether the binding names a caught exception.
   */
  void declareVariable(
      const AccessContext& context, const std::string& name,
      sun::types::TypePtr type, bool isParam = false, bool isConst = false,
      sun::semantic_analysis::DeclarationId declarationId = {},
      std::optional<CaptureKind> captureKind = std::nullopt,
      bool isCatchBinding = false);
  /** Register an imported binding using the same name and shadowing checks.
   * For example, collecting and later visiting one library global is a no-op
   * on the second registration. Another declaration with that name is rejected.
   * @param context Requesting analysis context supplying declarations and
   * diagnostics.
   * @param name Unqualified variable name used for lookup in this scope.
   * @param info Resolved metadata with a nonempty local declaration ID.
   */
  void declareImportedVariable(const AccessContext& context,
                               const std::string& name, VariableInfo info);
  /** Find a prepared variable here without traversal or access checks.
   * Module names select registry local IDs; lexical names select local
   * bindings.
   * @param name Source name to select.
   * @return Borrowed frontend view, or null when no variable is prepared.
   */
  const VariableInfo* findVariable(const std::string& name) const;
  /** Copy this scope's prepared variable views for diagnostic scope dumps. */
  std::map<std::string, VariableInfo> getVariables() const;

  /** Returns the enclosing variable scope, stopping at a library bundle. */
  LexicalScope* lookupParent() const;

  /** Report whether this scope is outside every function body. */
  bool isAtModuleLevel() const {
    for (auto* scope = this; scope; scope = scope->parent) {
      if (scope->getType() == ScopeType::Function) {
        return false;
      }
    }
    return true;
  }

  /** Reports whether an enclosing try can intercept a throw in this function.
   */
  bool hasExceptionHandler(bool activeCatch = false) const {
    for (auto* scope = this; scope; scope = scope->parent) {
      if (scope->getType() == ScopeType::Function) {
        break;
      }
      if (activeCatch ? scope->activeExceptionHandler
                      : scope->catchesExceptions) {
        return true;
      }
    }
    return false;
  }

  /** Whether this scope has a prepared nominal, variable, or callable binding.
   */
  bool hasSymbol(const std::string& name) const;
  /**
   * Like hasSymbol, but only counts symbols the filter admits (private ones
   * are recorded on the filter as denied candidates).
   */
  bool hasAccessibleSymbol(const std::string& name,
                           class AccessFilter& filter) const;
  /** Find a prepared class in this scope without checking visibility. */
  std::shared_ptr<sun::types::ClassType> findClass(
      const std::string& name) const;
  /** Select a class template local ID in this scope without checking
   * visibility. */
  DeclarationId findGenericClass(const std::string& name) const;
  /** Find a prepared interface in this scope without checking visibility. */
  std::shared_ptr<sun::types::InterfaceType> findInterface(
      const std::string& name) const;
  /** Select an interface template local ID without checking visibility. */
  DeclarationId findGenericInterface(const std::string& name) const;
  /** Find a prepared enum in this scope without checking visibility. */
  std::shared_ptr<sun::types::EnumType> findEnum(const std::string& name) const;
  /** Select an enum template local ID in this scope without checking
   * visibility. */
  DeclarationId findGenericEnum(const std::string& name) const;
  /** Appends the visible overloads matching the requested function name. */
  void collectFunctions(const std::string& name,
                        std::vector<DeclarationId>& results) const;
  // ===== Scope-chain lookup methods =====
  // These traverse the parent chain and using bindings to find symbols.
  // The explicit context supplies the
  // requesting module, source file, diagnostics, and callable contracts;
  // scopes never retain it.

  /** Find a type binding without preparing its contract or constructing a type.
   * For example, `buffers.Buffer` can identify a class with pending fields.
   * Searches lexical scopes, transparent imports, and file-local bindings;
   * aliases and type parameters stop lookup at their defining scope.
   * @param context Requesting analysis context supplying visibility and file
   * using bindings.
   * @param name Unqualified or module-qualified source name.
   * @param analysis Owning frontend state containing syntax and defining
   * scopes.
   * @return The nearest accessible binding, or no binding if none exists.
   */
  std::optional<TypeDeclarationLookup> lookupTypeDeclaration(
      const AccessContext& context, const std::string& name,
      const ProgramInterface& analysis);
  /**
   * Lookup a class by name in the scope chain
   */
  std::shared_ptr<sun::types::ClassType> lookupClass(
      const AccessContext& context, const std::string& name) const;
  /**
   * Lookup a generic class by name in the scope chain
   */
  DeclarationId lookupGenericClass(const AccessContext& context,
                                   const std::string& name) const;
  /**
   * Lookup an interface by name in the scope chain
   */
  std::shared_ptr<sun::types::InterfaceType> lookupInterface(
      const AccessContext& context, const std::string& name) const;
  /**
   * Lookup a generic interface by name in the scope chain
   */
  DeclarationId lookupGenericInterface(const AccessContext& context,
                                       const std::string& name) const;
  /**
   * Lookup an enum by name in the scope chain
   */
  std::shared_ptr<sun::types::EnumType> lookupEnum(
      const AccessContext& context, const std::string& name) const;
  /**
   * Lookup a generic enum by name in the scope chain
   */
  DeclarationId lookupGenericEnum(const AccessContext& context,
                                  const std::string& name) const;
  /** Look up a variable from this lexical environment, preserving its origin.
   * For example, B's lookup of A.secret checks visibility from B.
   * @param name Unqualified or module-qualified source name.
   * @param location Use-site location for an access-denied diagnostic.
   * @return Accessible binding, or null if absent. Private-only matches throw.
   */
  const VariableInfo* lookupVariable(
      const std::string& name,
      std::optional<sun::support::SourceLocation> location = std::nullopt);
  /** Resolve a structured variable name from this lexical environment.
   * For example, {"L"}, "value" resolves L using the caller's module aliases.
   * @param name Caller-relative module path and literal base name. An empty
   * path performs lexical lookup. The base name must not contain dots.
   * @param location Use-site location for an access-denied diagnostic.
   * @return Accessible binding carrying the selected declaration local ID,
   * or null if absent. Private-only matches throw.
   */
  const VariableInfo* lookupQualifiedVariable(
      const QualifiedName& name,
      std::optional<sun::support::SourceLocation> location = std::nullopt);
  /**
   * The not-yet-analyzed global that `name` refers to from this scope, and
   * the scope that declares it. Empty when the name already resolves to a
   * variable or to no global at all. Searches the same scopes lookupVariable
   * does, nearest first, using the owning analysis state to find source
   * globals.
   */
  UnanalyzedGlobal findUnanalyzedGlobal(const std::string& name,
                                        const ProgramInterface& analysis,
                                        const ExpressionFacts& expressionFacts);
  /**
   * Lookup a generic function by name in the scope chain
   */
  DeclarationId lookupGenericFunction(const AccessContext& context,
                                      const std::string& name) const;
  /**
   * Get all function overloads with the given name
   */
  std::vector<DeclarationId> getAllFunctions(const AccessContext& context,
                                             const std::string& name) const;
  /** Select an overload by types, then by supplied alternative types. */
  std::optional<DeclarationId> lookupFunction(
      const AccessContext& context, const std::string& name,
      const std::vector<FunctionArgumentType>& argTypes,
      std::optional<sun::support::SourceLocation> loc = std::nullopt) const;
  /**
   * Select an overload from this scope's own function table. Record
   * inaccessible candidates on the filter. Setting matchAlternatives enables
   * the fallback pass, which lookupFunction runs only after ordinary lookup
   * finds no match.
   */
  std::optional<DeclarationId> lookupFunctionLocal(
      const AccessContext& context, const std::string& name,
      const std::vector<FunctionArgumentType>& argTypes,
      class AccessFilter* filter = nullptr, bool matchAlternatives = false,
      std::optional<sun::support::SourceLocation> loc = std::nullopt) const;
  /**
   * Lookup module scope by dot-separated path
   */
  LexicalScope* lookupModuleScope(const std::string& dotPath) const;
  /** Find distinct logical modules matching a path through lexical and imported
   * scopes. For example, A.B also includes A when resolving inherited members.
   * @param dotPath Module path, optionally pinned to a bundle hash.
   * @return One fragment per matching module local ID, in lookup order.
   */
  std::vector<LexicalScope*> collectModuleScopes(
      const std::string& dotPath) const;

  /**
   * Get all active using statements from all enclosing scopes
   */
  std::vector<UsingStatementInfo> getActiveUsingStatements() const;
  /**
   * Resolve a name considering using statements and module scopes
   */
  sun::semantic_analysis::QualifiedName resolveNameWithUsings(
      const AccessContext& context, const std::string& name) const;
  /**
   * Lookup a namespaced function (module-qualified)
   */
  DeclarationId lookupQualifiedFunction(const AccessContext& context,
                                        const std::string& qualifiedName) const;
  /**
   * Check if a name refers to a module
   */
  bool isModuleName(const std::string& name) const;
  /**
   * Get the current scope path as a vector of segments
   */
  std::vector<std::string> getCurrentScopePath() const;
  /**
   * ===== Downcasting helpers =====
   */
  FunctionScope* asFunction();
  /** Accesses this scope as a function scope when its kind matches. */
  const FunctionScope* asFunction() const;
  /** Accesses this scope as a class scope when its kind matches. */
  ClassScope* asClass();
  /** Accesses this scope as a class scope when its kind matches. */
  const ClassScope* asClass() const;
  /** Accesses this scope as a interface scope when its kind matches. */
  InterfaceScope* asInterface();
  /** Accesses this scope as a interface scope when its kind matches. */
  const InterfaceScope* asInterface() const;
  /** Access this scope's parameter environment when its kind matches. */
  ParameterScope* asParameters();
  /** Read this scope's parameter environment when its kind matches. */
  const ParameterScope* asParameters() const;
  /** Accesses this scope as a block scope when its kind matches. */
  BlockScope* asBlock();
  /** Accesses this scope as a block scope when its kind matches. */
  const BlockScope* asBlock() const;

 private:
  /** Reject a lexical name write after preparation has frozen this scope.
   * Callers reuse identical bindings before requesting a write.
   * @param name Source name being added or replaced.
   * @param location Optional declaration location for the diagnostic.
   */
  void requireMutableLexicalName(
      const std::string& name,
      std::optional<sun::support::SourceLocation> location) const;

  /** Borrow session indexes through this scope's retained lexical root. */
  ProgramInterface& getProgramInterfaceForPreparation() const;

  /** Register a binding after reserved-name, duplicate, and shadowing checks.
   * @param context Requesting context supplying declaration locations.
   * @param name Source name to bind.
   * @param info Prepared metadata with a local ID for module bindings.
   */
  void registerVariableBinding(const AccessContext& context,
                               const std::string& name, VariableInfo info);

  /** Select this scope's module binding owner, or no value for lexical scopes.
   * An engaged result with an absent local ID denotes the source root.
   */
  std::optional<DeclarationId> getModuleBindingOwner() const;

  /** Find a nominal binding in the registry or this lexical scope.
   * For example, an unprepared class is discoverable before its type exists.
   * @param name Source name within this scope.
   * @return Nominal declaration local ID, or absent when no binding exists.
   */
  DeclarationId findNominalDeclaration(const std::string& name) const;
};

/** Retains source-file identity without introducing a namespace or access
 * boundary. The session indexes these children of the root scope.
 * Module fragments beneath them own file-local using bindings; partial-member
 * class and parameter environments are separate lexical scopes.
 */
struct FileScope : LexicalScope {
  /** Source file local ID retained independently of an active analyzer. */
  SourceFileId sourceFileId;

  /** Borrow the registry and retain the file's identity.
   * @param declarations Session registry that outlives the scope.
   * @param types Canonical type registry that outlives the scope.
   * @param file Source file local ID.
   */
  FileScope(DeclarationRegistry& declarations, const TypeRegistry& types,
            SourceFileId file)
      : LexicalScope(declarations, types), sourceFileId(file) {}

  /** Report this environment's invisible lexical scope category. */
  ScopeType getType() const override { return ScopeType::File; }
};

/**
 * ===================================================================
 * GlobalScope - Top-level program scope
 * ===================================================================
 */
struct GlobalScope : LexicalScope {
 private:
  friend struct LexicalScope;
  /** Borrowed session owning this tree and its scope indexes. */
  ProgramInterface& programInterface;

 public:
  /** Construct the session root, borrowing its registries and scope indexes. */
  explicit GlobalScope(ProgramInterface& programInterface);

  /** Returns the lexical scope category used for scope-specific lookup. */
  ScopeType getType() const override { return ScopeType::Global; }
};

/**
 * ===================================================================
 * ModuleScope - File-specific lexical fragment of a logical module
 * ===================================================================
 */
struct ModuleScope : LexicalScope {
  /** Construct this scope with its session registry. */
  ModuleScope(DeclarationRegistry& declarations, const TypeRegistry& types,
              DeclarationId module, SourceFileId file = 0);

  /** Source file containing this module fragment. */
  SourceFileId sourceFileId;

  const sun::semantic_analysis::DeclarationId declarationId;
  // Source spelling; the declaration record identifies the parent module.
  sun::semantic_analysis::QualifiedName qualifiedName;
  /** Visibility shared by every fragment, including those created before
   * binding. */
  const std::optional<Visibility>& declaredVisibility;

  /** Returns the lexical scope category used for scope-specific lookup. */
  ScopeType getType() const override { return ScopeType::Module; }
};

/**
 * ===================================================================
 * FunctionScope - Function or lambda body scope
 * ===================================================================
 */
struct FunctionScope : LexicalScope {
  /** Construct this scope with its session registry. */
  using LexicalScope::LexicalScope;

  std::string functionSignature;
  // e.g., "outer(i32)"
  sun::semantic_analysis::QualifiedName functionName;
  bool functionCanThrow = false;
  /** Allows typed match arms to be absent from a generic specialization. */
  bool isGenericSpecialization = false;
  sun::types::TypePtr functionReturnType;
  // for return-position type inference

  /** Elements available to a specialized function's pack expansion.
   * For example, `args...` expands to the parameter local IDs in order;
   * element labels do not participate in lexical lookup.
   */
  struct VariadicPack {
    std::string name;
    std::vector<sun::types::TypePtr> types;
    std::vector<DeclarationId> parameters;
  };

  /** Present even for an empty pack; elements are not lexical bindings. */
  std::optional<VariadicPack> variadicPack;

  /** Returns the lexical scope category used for scope-specific lookup. */
  ScopeType getType() const override { return ScopeType::Function; }
};

/**
 * ===================================================================
 * ClassScope - Class definition scope (for method analysis)
 * ===================================================================
 */
struct ClassScope : LexicalScope {
  /** Construct this scope with its session registry. */
  using LexicalScope::LexicalScope;

  std::string classBaseName;

  /** Returns the lexical scope category used for scope-specific lookup. */
  ScopeType getType() const override {
    return ScopeType::Class;
  }  // Display name (e.g., "Vec")
};

/**
 * ===================================================================
 * InterfaceScope - Interface definition scope
 * ===================================================================
 */
struct InterfaceScope : LexicalScope {
  /** Construct this scope with its session registry. */
  using LexicalScope::LexicalScope;

  std::string interfaceBaseName;

  /** Returns the lexical scope category used for scope-specific lookup. */
  ScopeType getType() const override {
    return ScopeType::Interface;
  }  // Display name (e.g., "IShape")
};

/**
 * ===================================================================
 * BlockScope - Block scope (if, while, for, etc.)
 * ===================================================================
 */
struct BlockScope : LexicalScope {
  /** Construct this scope with its session registry. */
  using LexicalScope::LexicalScope;

  /** Returns the lexical scope category used for scope-specific lookup. */
  ScopeType getType() const override { return ScopeType::Block; }
};

/** Holds lexical bindings for type and lifetime parameters.
 * For example, a declaration's lifetime parameters remain visible in its body.
 */
struct ParameterScope : LexicalScope {
 private:
  std::map<std::string, sun::types::TypePtr> typeParameters_;
  std::map<std::string, LifetimeUse> lifetimeParameters_;

 public:
  /** Construct this scope with its session registry. */
  using LexicalScope::LexicalScope;

  /** Read this scope's type parameter bindings without permitting mutation. */
  const std::map<std::string, sun::types::TypePtr>& getTypeParameters() const {
    return typeParameters_;
  }
  /** Read this scope's lifetime bindings without permitting mutation. */
  const std::map<std::string, LifetimeUse>& getLifetimeParameters() const {
    return lifetimeParameters_;
  }
  /** Bind a concrete type parameter, erasing caller-relative lifetime names.
   * For example, a specialization binds T to i32 before freezing its scope.
   * An identical binding is reusable after freezing; other writes fail.
   * @param name Parameter name in this environment.
   * @param type Concrete type to bind.
   */
  void declareTypeParameter(const std::string& name, sun::types::TypePtr type);
  /** Bind a lifetime parameter or receiver in this environment.
   * For example, a method binds this to its receiver lifetime.
   * An identical binding is reusable after freezing; other writes fail.
   * @param name Lifetime name without the leading apostrophe.
   * @param lifetime Resolved lifetime kind and parameter local ID.
   */
  void declareLifetimeParameter(const std::string& name, LifetimeUse lifetime);
  /** Bind type parameter names to concrete types in the current scope. */
  void declareTypeParameters(const std::vector<std::string>& params,
                             const std::vector<sun::types::TypePtr>& args);

  /** Returns the lexical scope category used for scope-specific lookup. */
  ScopeType getType() const override { return ScopeType::Parameters; }
};

// ===================================================================
// Inline downcasting implementations
// ===================================================================
inline FunctionScope* LexicalScope::asFunction() {
  if (getType() == ScopeType::Function) {
    return static_cast<FunctionScope*>(this);
  }
  return nullptr;
}

inline const FunctionScope* LexicalScope::asFunction() const {
  if (getType() == ScopeType::Function) {
    return static_cast<const FunctionScope*>(this);
  }
  return nullptr;
}

inline ClassScope* LexicalScope::asClass() {
  if (getType() == ScopeType::Class) {
    return static_cast<ClassScope*>(this);
  }
  return nullptr;
}

inline const ClassScope* LexicalScope::asClass() const {
  if (getType() == ScopeType::Class) {
    return static_cast<const ClassScope*>(this);
  }
  return nullptr;
}

inline InterfaceScope* LexicalScope::asInterface() {
  if (getType() == ScopeType::Interface) {
    return static_cast<InterfaceScope*>(this);
  }
  return nullptr;
}

inline const InterfaceScope* LexicalScope::asInterface() const {
  if (getType() == ScopeType::Interface) {
    return static_cast<const InterfaceScope*>(this);
  }
  return nullptr;
}

inline ParameterScope* LexicalScope::asParameters() {
  return getType() == ScopeType::Parameters
             ? static_cast<ParameterScope*>(this)
             : nullptr;
}

inline const ParameterScope* LexicalScope::asParameters() const {
  return getType() == ScopeType::Parameters
             ? static_cast<const ParameterScope*>(this)
             : nullptr;
}

inline BlockScope* LexicalScope::asBlock() {
  if (getType() == ScopeType::Block) {
    return static_cast<BlockScope*>(this);
  }
  return nullptr;
}

inline const BlockScope* LexicalScope::asBlock() const {
  if (getType() == ScopeType::Block) {
    return static_cast<const BlockScope*>(this);
  }
  return nullptr;
}

/**
 * Reports whether a scope name is a library's bundle hash (`$hash$`) rather
 * than a module the program can name.
 */
inline bool isLibraryScope(const std::string& name) {
  return isLibraryHashSegment(name);
}

/**
 * -------------------------------------------------------------------
 * accessItem — describe a lookup result for the access predicate
 * -------------------------------------------------------------------
 * Visibility comes from the record (or its AST for generic templates); the
 * declaration ID selects the owning module from the declaration table.
 */
inline sun::semantic_analysis::ItemRef accessItem(
    const std::shared_ptr<sun::types::ClassType>& c) {
  return {"class", c->getDisplayName(), "", c->getVisibility(),
          c->getDeclarationId()};
}

/** Wraps a declaration in the common representation used for visibility checks.
 */
inline sun::semantic_analysis::ItemRef accessItem(
    const std::shared_ptr<sun::types::InterfaceType>& i) {
  return {"interface", i->getBaseName(), "", i->getVisibility(),
          i->getDeclarationId()};
}

/** Wraps a declaration in the common representation used for visibility checks.
 */
inline sun::semantic_analysis::ItemRef accessItem(
    const std::shared_ptr<sun::types::EnumType>& e) {
  return {"enum", e->getBaseName(), "", e->getVisibility(),
          e->getDeclarationId()};
}

/** Wraps a declaration in the common representation used for visibility checks.
 */
inline sun::semantic_analysis::ItemRef accessItem(const CallableInputs& f) {
  return {"function", f.qualifiedName.baseName, "", f.visibility,
          f.declarationId};
}

/** Wraps a declaration in the common representation used for visibility checks.
 */
inline sun::semantic_analysis::ItemRef accessItem(const CallableInputs* f) {
  return accessItem(*f);
}

/** Wraps a declaration in the common representation used for visibility checks.
 */
inline sun::semantic_analysis::ItemRef accessItem(const VariableInfo* v) {
  return {"variable", v->qualifiedName.baseName, "", v->visibility,
          v->declarationId};
}

/** Wraps a declaration in the common representation used for visibility checks.
 */
inline sun::semantic_analysis::ItemRef accessItem(const ModuleScope& m) {
  return {"module", m.qualifiedName.baseName, "",
          m.declaredVisibility.value_or(Visibility::Private), m.declarationId};
}

/**
 * -------------------------------------------------------------------
 * AccessFilter — admits lookup results the asking module may see and
 * remembers the first private one it skipped, so a lookup that finds only
 * private candidates reports "is private to ..." instead of "unknown".
 * -------------------------------------------------------------------
 */
class AccessFilter {
  const AccessContext& context_;
  sun::semantic_analysis::DeclarationId from_;
  std::optional<sun::semantic_analysis::ItemRef> denied_;

 public:
  /** Creates a filter retaining the lexical origin throughout lookup.
   * For example, probing an imported module must not grant its private access.
   * @param context Analysis services for callable reads and diagnostics.
   * @param origin Lexical scope where lookup began.
   */
  AccessFilter(const AccessContext& context, const LexicalScope& origin)
      : context_(context), from_(origin.getEnclosingModuleId()) {}

  /** Accepts a declaration only if the current scope may access it. */
  bool admitItem(sun::semantic_analysis::ItemRef item) {
    if (sun::semantic_analysis::isAccessible(from_, item,
                                             context_.declarationRegistry())) {
      return true;
    }
    if (!denied_) {
      denied_ = std::move(item);
    }
    return false;
  }

  /** Filter a selected declaration using its retained source visibility. */
  bool admit(DeclarationId declaration) {
    const auto& record =
        context_.declarationRegistry().getDeclarationRecord(declaration);
    const auto* syntax = context_.getDeclarationSyntax(declaration);
    Visibility visibility = Visibility::Private;
    const char* kind = "function";
    if (const auto* function = dynamic_cast<const FunctionAST*>(syntax)) {
      visibility = function->getVisibility();
    } else if (const auto* type =
                   dynamic_cast<const sun::ast::ClassDefinitionAST*>(syntax)) {
      kind = "class";
      visibility = type->getVisibility();
    } else if (const auto* type =
                   dynamic_cast<const sun::ast::InterfaceDefinitionAST*>(
                       syntax)) {
      kind = "interface";
      visibility = type->getVisibility();
    } else if (const auto* type =
                   dynamic_cast<const sun::ast::EnumDefinitionAST*>(syntax)) {
      kind = "enum";
      visibility = type->getVisibility();
    }
    return admitItem({kind, record.name, "", visibility, declaration});
  }

  /** Filters a lookup result according to the current scope's access rights. */
  template <typename T>
  bool admit(const T& result) {
    return admitItem(accessItem(result));
  }

  /**
   * Throws the recorded denial, if any.
   */
  void finish() const {
    if (denied_) {
      context_.denyAccess(*denied_);
    }
  }
};

}  // namespace sun::semantic_analysis
