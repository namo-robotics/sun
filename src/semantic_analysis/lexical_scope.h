// lexical_scope.h — Scope structures and symbol lookup types

#pragma once
#include <map>
#include <memory>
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
struct SemanticAnalysisState;
using sun::ast::ClassDefinitionAST;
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
  bool isMoved = false;  // Has ownership been transferred (move semantics)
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
  Import,      // Import scope (wraps an imported .sun file's declarations)
  Class,       // Class definition scope
  Interface,   // Interface definition scope
  Function,    // Function or lambda body scope
  Block,       // Block scope (if, while, for, etc.)
  Parameters,  // Lexical bindings for type and lifetime parameters
  File         // Invisible source-file or partial-declaration environment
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

// Forward declarations for SymbolMatch
struct GenericClassInfo;
struct GenericInterfaceInfo;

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
  const GenericClassInfo* genericClassInfo = nullptr;
  const GenericInterfaceInfo* genericInterfaceInfo = nullptr;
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

/**
 * Information about a generic class definition (template)
 */
struct GenericClassInfo {
  const ClassDefinitionAST* AST;                        // Original AST node
  std::vector<sun::ast::TypeParameter> typeParameters;  // <T, U: Trait>
  sun::semantic_analysis::QualifiedName
      qualifiedName;  // Captured at registration
  DeclarationId declarationId;
};

/**
 * Information about a generic interface definition (template)
 */
struct GenericInterfaceInfo {
  const sun::ast::InterfaceDefinitionAST* AST;          // Original AST node
  std::vector<sun::ast::TypeParameter> typeParameters;  // <T, U: Trait>
  sun::semantic_analysis::QualifiedName
      qualifiedName;  // Captured at registration
  DeclarationId declarationId;
};

/**
 * Information about a generic enum definition (template)
 */
struct GenericEnumInfo {
  const sun::ast::EnumDefinitionAST* AST;               // Original AST node
  std::vector<sun::ast::TypeParameter> typeParameters;  // <T, U: Trait>
  sun::semantic_analysis::QualifiedName
      qualifiedName;  // Captured at registration
  DeclarationId declarationId;
};

// Forward declarations
struct GlobalScope;
struct ModuleScope;
struct ImportScope;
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
 * imports from their lexical origin. For example, a retained function scope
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

/** Frontend nominal views keyed by declaration local ID.
 * For example, class views retain their checked types. These tables
 * belong either to one lexical scope or to the registry's module storage, never
 * to both.
 */
struct DeclarationBindings {
  std::map<DeclarationId, std::shared_ptr<sun::types::ClassType>> classes;
  std::map<DeclarationId, GenericClassInfo> genericClasses;
  std::map<DeclarationId, std::shared_ptr<sun::types::InterfaceType>>
      interfaces;
  std::map<DeclarationId, GenericInterfaceInfo> genericInterfaces;
  std::map<DeclarationId, std::shared_ptr<sun::types::EnumType>> enums;
  std::map<DeclarationId, GenericEnumInfo> genericEnums;
};

/** Names owned exclusively by one lexical environment.
 * For example, a function's parameters, local aliases, and lifetime names stay
 * in its scope. Shared module member names use registry-owned bindings.
 */
struct LexicalScopeBindings {
  FunctionLookupIndex functions;
  std::map<std::string, VariableInfo> variables;
  DeclarationBindings declarations;
  /** Module fragments declared in this lexical environment. */
  std::map<std::string, std::shared_ptr<LexicalScope>> modules;
  std::map<std::string, DeclarationId> genericFunctions;
  std::map<std::string, DeclarationId> nominalDeclarations;
  std::map<std::string, DeclarationId> aliasDeclarations;
  std::map<std::string, sun::types::TypePtr> typeParameters;
  std::map<std::string, LifetimeUse> lifetimeParameters;
};

/** Registry-owned frontend views shared by a module's lexical fragments.
 * These tables support the remaining frontend lookup paths; canonical name
 * bindings remain in the registry's module-name index. They contain no lexical
 * names, imports, or children and are excluded from published units.
 */
struct ModuleFrontendBindings {
  /** Prepared variable views keyed by local ID; names live in the registry. */
  std::map<DeclarationId, VariableInfo> variables;
  DeclarationBindings declarations;
  /** All fragments must agree on their module's declared visibility. */
  std::optional<Visibility> visibility;
};

/** A lexical environment with name lookup and retained child scopes.
 * Module fragments borrow shared registry tables; local scopes own their
 * tables. Parent links and imports always belong to this lexical environment.
 */
struct LexicalScope : public std::enable_shared_from_this<LexicalScope> {
  /** Owned lexical names, constructed before the lookup references below. */
  LexicalScopeBindings bindings;
  // ===== Identification (for persistent scopes) =====
  bool isEmbeddedDependency = false;
  // Skip this bundle in transparent lookup.
  std::string scopeName;
  // Display name (module name, source file, etc.)
  std::vector<std::string> scopePath;
  // Scope path segments for qualified names

  std::map<std::string, std::shared_ptr<LexicalScope>>& childModules;
  bool catchesExceptions = false;
  bool activeExceptionHandler = false;
  // ===== Transient state (all scopes) =====
  std::map<std::string, sun::types::TypePtr>& typeParameters;
  /** Lifetime names bound in this lexical scope, including a member receiver.
   */
  std::map<std::string, LifetimeUse>& lifetimeParameters;

  std::map<std::string, sun::types::TypePtr> narrowedTypes;
  std::vector<UsingStatementInfo> usingStatements;
  std::vector<UsingBinding> usingBindings;
  // Parent scope pointer (tree structure)
  LexicalScope* parent = nullptr;
  // Non-module child scopes (for scope tree traversal)
  std::vector<std::shared_ptr<LexicalScope>> children;
  // True if this scope was loaded from an external .moon file
  bool isExternal = false;
  // ===== Try/unsafe block tracking (used on any scope) =====
  int unsafeBlockDepth = 0;
  bool inUnsafeContext = false;

 private:
  /** Borrowed nominal views; source names are resolved before reading them. */
  DeclarationBindings& nominalViews_;
  /** Non-owning indexes on the root; lexical parents own the fragments. */
  std::map<std::string, LexicalScope*> namedModuleFragments_;
  std::map<DeclarationId, std::map<SourceFileId, LexicalScope*>>
      moduleFragments_;
  /** Retained file environments and partial-member counterparts by file local
   * ID. */
  std::map<SourceFileId, std::shared_ptr<LexicalScope>> fileScopes_;
  /** Borrowed session registry; its owner must outlive this scope tree. */
  DeclarationRegistry& declarations_;

 public:
  /** Create a lexical environment borrowing its session registry.
   * For example, module fragments borrow shared declaration views while their
   * lexical bindings stay in the scope.
   * @param declarations Registry that must outlive the scope tree.
   * @param moduleBindings Borrowed module views, or null for lexical names.
   */
  explicit LexicalScope(DeclarationRegistry& declarations,
                        ModuleFrontendBindings* moduleBindings = nullptr);

  /** Preserve scope identity and references to its owned lexical bindings. */
  LexicalScope(const LexicalScope&) = delete;
  /** Scopes cannot replace their identity or owned lexical environment. */
  LexicalScope& operator=(const LexicalScope&) = delete;

  /** Select the lexical environment for a source file.
   * Modules select a peer fragment beneath that file's enclosing fragment.
   * Partial members retain class and parameter environments under the selected
   * file's namespace fragment. Other scopes retain an invisible file child.
   * @param file Source file local ID, including zero for synthetic source.
   * @return Existing or newly retained file scope.
   */
  LexicalScope& getFileScope(SourceFileId file);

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
  std::optional<LifetimeUse> findLifetime(const std::string& name) const {
    for (auto* scope = this; scope; scope = scope->parent) {
      const auto found = scope->lifetimeParameters.find(name);
      if (found != scope->lifetimeParameters.end()) {
        return found->second;
      }
    }
    return std::nullopt;
  }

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
   * @param name Source name, including an imported module's alias.
   * @param declaration Existing module local ID, or absent to intern its name.
   * @return The retained lexical module fragment.
   */
  ModuleScope& declareModule(const std::string& name,
                             DeclarationId declaration = {});
  /** Record a module declaration and validate visibility on reopening. */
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
   * @param name Source name to select without following imports or parents.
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
  /** Set module access and storage metadata on a prepared variable.
   * For example, bare and qualified reads of app.value share its visibility.
   * @param qualifiedName Qualified source name of the prepared variable.
   * @param visibility Access rule for the module variable.
   * @param isCExtern Whether native code owns the storage.
   * @param declarationId Local ID that must match the prepared binding.
   */
  void setModuleVariableMetadata(const QualifiedName& qualifiedName,
                                 Visibility visibility, bool isCExtern,
                                 DeclarationId declarationId);
  /**
   * Record a class in the current scope. A repeated registration of the same
   * name is ignored, which is what a diamond import produces.
   */
  void declareClass(
      const std::string& name, std::shared_ptr<sun::types::ClassType> classType,
      std::optional<sun::support::SourceLocation> loc = std::nullopt);
  /**
   * Record a generic class template in the current scope, along with the
   * scope it was declared in, so its bodies resolve names as written there.
   */
  void declareGenericClass(
      const std::string& name, const GenericClassInfo& info,
      std::optional<sun::support::SourceLocation> loc = std::nullopt);
  /**
   * Record an interface in the current scope. A repeated registration of the
   * same name is ignored, which is what a diamond import produces.
   */
  void declareInterface(
      const std::string& name,
      std::shared_ptr<sun::types::InterfaceType> interfaceType,
      std::optional<sun::support::SourceLocation> loc = std::nullopt);
  /** Record a generic interface template in the current scope. */
  void declareGenericInterface(
      const std::string& name, const GenericInterfaceInfo& info,
      std::optional<sun::support::SourceLocation> loc = std::nullopt);
  /** Record an enum in the current scope. */
  void declareEnum(const std::string& name,
                   std::shared_ptr<sun::types::EnumType> enumType);
  /**
   * Record a generic enum template in the current scope, along with the scope
   * it was declared in.
   */
  void declareGenericEnum(const std::string& name, GenericEnumInfo info);
  /** Bind type parameter names to concrete types in the current scope. */
  void declareTypeParameters(const std::vector<std::string>& params,
                             const std::vector<sun::types::TypePtr>& args);
  /** Record a variable here, checking reserved names and global shadowing.
   * For example, a mutable local uses false for both isParam and isConst.
   * A name already declared in this scope is rejected; nested scopes can
   * shadow local variables.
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
   */
  void declareVariable(
      const AccessContext& context, const std::string& name,
      sun::types::TypePtr type, bool isParam = false, bool isConst = false,
      sun::semantic_analysis::DeclarationId declarationId = {});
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
  /** Borrow a mutable prepared variable view from this scope. */
  VariableInfo* findVariable(const std::string& name);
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
  /** Find a prepared generic class in this scope without checking visibility.
   */
  const GenericClassInfo* findGenericClass(const std::string& name) const;
  /** Read a retained class template by its declaration local ID. */
  const GenericClassInfo* findGenericClass(DeclarationId declaration) const;
  /** Find a prepared interface in this scope without checking visibility. */
  std::shared_ptr<sun::types::InterfaceType> findInterface(
      const std::string& name) const;
  /** Find a prepared generic interface in this scope without checking
   * visibility. */
  const GenericInterfaceInfo* findGenericInterface(
      const std::string& name) const;
  /** Read a retained interface template by its declaration local ID. */
  const GenericInterfaceInfo* findGenericInterface(
      DeclarationId declaration) const;
  /** Find a prepared enum in this scope without checking visibility. */
  std::shared_ptr<sun::types::EnumType> findEnum(const std::string& name) const;
  /** Find a prepared generic enum in this scope without checking visibility. */
  const GenericEnumInfo* findGenericEnum(const std::string& name) const;
  /** Read a retained enum template by its declaration local ID. */
  const GenericEnumInfo* findGenericEnum(DeclarationId declaration) const;
  /** Appends the visible overloads matching the requested function name. */
  void collectFunctions(const std::string& name,
                        std::vector<DeclarationId>& results) const;
  // ===== Scope-chain lookup methods =====
  // These traverse the parent chain, import scopes,
  // and using bindings to find symbols. The explicit context supplies the
  // requesting module, source file, diagnostics, and callable contracts;
  // scopes never retain it.

  /** Find a type binding without preparing its contract or constructing a type.
   * For example, `buffers.Buffer` can identify a class with pending fields.
   * Searches lexical scopes, transparent imports, and file-local bindings;
   * aliases and type parameters stop lookup at their defining scope.
   * @param context Requesting analysis context supplying visibility and file
   * imports.
   * @param name Unqualified or module-qualified source name.
   * @param analysis Owning frontend state containing syntax and defining
   * scopes.
   * @return The nearest accessible binding, or no binding if none exists.
   */
  std::optional<TypeDeclarationLookup> lookupTypeDeclaration(
      const AccessContext& context, const std::string& name,
      const SemanticAnalysisState& analysis);
  /**
   * Lookup a class by name in the scope chain
   */
  std::shared_ptr<sun::types::ClassType> lookupClass(
      const AccessContext& context, const std::string& name) const;
  /**
   * Lookup a generic class by name in the scope chain
   */
  const GenericClassInfo* lookupGenericClass(const AccessContext& context,
                                             const std::string& name) const;
  /**
   * Lookup an interface by name in the scope chain
   */
  std::shared_ptr<sun::types::InterfaceType> lookupInterface(
      const AccessContext& context, const std::string& name) const;
  /**
   * Lookup a generic interface by name in the scope chain
   */
  const GenericInterfaceInfo* lookupGenericInterface(
      const AccessContext& context, const std::string& name) const;
  /**
   * Lookup an enum by name in the scope chain
   */
  std::shared_ptr<sun::types::EnumType> lookupEnum(
      const AccessContext& context, const std::string& name) const;
  /**
   * Lookup a generic enum by name in the scope chain
   */
  const GenericEnumInfo* lookupGenericEnum(const AccessContext& context,
                                           const std::string& name) const;
  /** Look up a variable from this lexical environment, preserving its origin.
   * For example, B's lookup of A.secret checks visibility from B.
   * @param name Unqualified or module-qualified source name.
   * @param location Use-site location for an access-denied diagnostic.
   * @return Accessible binding, or null if absent. Private-only matches throw.
   */
  VariableInfo* lookupVariable(
      const std::string& name,
      std::optional<sun::support::SourceLocation> location = std::nullopt);
  /**
   * The not-yet-analyzed global that `name` refers to from this scope, and
   * the scope that declares it. Empty when the name already resolves to a
   * variable or to no global at all. Searches the same scopes lookupVariable
   * does, nearest first, using the owning analysis state to find source
   * globals.
   */
  UnanalyzedGlobal findUnanalyzedGlobal(const std::string& name,
                                        const SemanticAnalysisState& analysis,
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

  /** Find a retained module fragment without creating a lexical environment.
   * @param module Module declaration local ID.
   * @param file Preferred source file local ID.
   * @return A fragment from that file, another retained fragment, or null.
   */
  LexicalScope* findModuleFragment(DeclarationId module,
                                   SourceFileId file) const;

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
  /** Accesses this scope as a block scope when its kind matches. */
  BlockScope* asBlock();
  /** Accesses this scope as a block scope when its kind matches. */
  const BlockScope* asBlock() const;

 private:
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
 * boundary. Namespace fragments own file-local imports. Member fragments
 * preserve the source file of partial declarations and inherit their class's
 * lexical bindings.
 */
struct FileScope : LexicalScope {
  /** Source file local ID retained independently of an active analyzer. */
  SourceFileId sourceFileId;

  /** Borrow the registry and retain the file's identity.
   * @param declarations Session registry that outlives the scope.
   * @param file Source file local ID.
   * @param moduleBindings Borrowed source-root views, or null for a lexical
   * file.
   */
  FileScope(DeclarationRegistry& declarations, SourceFileId file,
            ModuleFrontendBindings* moduleBindings = nullptr)
      : LexicalScope(declarations, moduleBindings), sourceFileId(file) {}

  /** Report this environment's invisible lexical scope category. */
  ScopeType getType() const override { return ScopeType::File; }
};

/**
 * ===================================================================
 * GlobalScope - Top-level program scope
 * ===================================================================
 */
struct GlobalScope : LexicalScope {
  /** Construct this scope with its session registry. */
  explicit GlobalScope(DeclarationRegistry& declarations);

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
  ModuleScope(DeclarationRegistry& declarations, DeclarationId module,
              SourceFileId file = 0);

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
 * ImportScope - Wraps an imported file's declarations
 * ===================================================================
 */
struct ImportScope : LexicalScope {
  /** Construct this scope with its session registry. */
  using LexicalScope::LexicalScope;

  /** Returns the lexical scope category used for scope-specific lookup. */
  ScopeType getType() const override { return ScopeType::Import; }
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

  // Variadic parameter pack for this function, when it is a specialized
  // variadic body. Holds the pack's name (e.g. "args") and the resolved type of
  // each expanded element. Used to expand `args...` into concrete, typed
  // argument nodes during call analysis.
  std::optional<std::pair<std::string, std::vector<sun::types::TypePtr>>>
      variadicParam;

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
  /** Construct this scope with its session registry. */
  using LexicalScope::LexicalScope;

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
inline sun::semantic_analysis::ItemRef accessItem(const GenericClassInfo* g) {
  return {"class", g->qualifiedName.baseName, "",
          g->AST ? g->AST->getVisibility()
                 : sun::semantic_analysis::Visibility::Private,
          g->declarationId};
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
    const GenericInterfaceInfo* g) {
  return {"interface", g->qualifiedName.baseName, "",
          g->AST ? g->AST->getVisibility()
                 : sun::semantic_analysis::Visibility::Private,
          g->declarationId};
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
inline sun::semantic_analysis::ItemRef accessItem(const GenericEnumInfo* g) {
  return {"enum", g->qualifiedName.baseName, "",
          g->AST ? g->AST->getVisibility()
                 : sun::semantic_analysis::Visibility::Private,
          g->declarationId};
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

  /** Filter a callable identity using its registered source declaration. */
  bool admit(DeclarationId declaration) {
    const auto& record =
        context_.declarationRegistry().getDeclarationRecord(declaration);
    const auto* function = dynamic_cast<const FunctionAST*>(
        context_.getDeclarationSyntax(declaration));
    return admitItem(
        {"function", record.name, "",
         function ? function->getVisibility() : Visibility::Private,
         declaration});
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
