/** @file Owns session registries, construction inputs, and instantiated syntax.
 */
#pragma once

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "ast/ast_fwd.h"
#include "semantic_analysis/callable_analysis_state.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_names.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/specialization/generic_specializer.h"
#include "semantic_analysis/type_registry.h"

/** Resolves source syntax into owned semantic records. */
namespace sun::semantic_analysis {
struct CallableInputs;
struct LexicalScope;
struct GlobalScope;
struct FileScope;
struct ModuleScope;
struct ParameterScope;

/** One source fragment belonging directly to a logical module.
 * For example, reopened App declarations in two files retain separate bodies
 * and file environments while sharing App's module local ID. Syntax is borrowed
 * from the driver's retained program tree.
 */
struct SourceModuleFragment {
  const ast::BlockExprAST* body = nullptr;
  const ast::ExprAST* boundary = nullptr;
  sun::support::SourceFileId sourceFile = 0;
};

/** Frontend progress for a class's fields and explicit method signatures.
 * Ready describes the shape only; conformance and bodies may still be pending.
 * This state belongs to frontend construction data, not a published record. */
enum class ClassShapePreparationState { Unprepared, Preparing, Ready, Failed };

/** Frontend work retained while constructing a class declaration.
 * For example, Preparing detects an unexpected second preparation request
 * before the first finishes. This data is allocated only when class preparation
 * starts.
 */
struct ClassConstructionData {
  /** Progress resolving fields and explicit method signatures. */
  ClassShapePreparationState shapeState =
      ClassShapePreparationState::Unprepared;
};

/** Inputs borrowed while resolving a declaration in its owning context.
 * For example, a method in Box<i32> retains the scope that binds T to i32.
 * The session retains these scopes through deferred signature and body work.
 */
struct DeclarationConstructionData {
  /** Borrowed syntax, absent for declarations without an individual node. */
  const ast::ExprAST* syntax = nullptr;
  /** Compiler-owned prototype for an intrinsic without an expression node. */
  const ast::PrototypeAST* intrinsicPrototype = nullptr;
  /** Lexical context registered before declaration resolution begins. */
  LexicalScope* definitionScope = nullptr;
  /** Original environment before selecting a partial member's source file. */
  LexicalScope* definitionScopeOrigin = nullptr;
  /** Retained declaration parameter scope, owned by the lexical scope tree. */
  ParameterScope* parameterScope = nullptr;
};

/** Owns contracts and definition environments shared by a program's analyzers.
 * For example, two module workers read the same callable signature and cached
 * constant while keeping their checking facts in separate AnalysisContext
 * objects. AnalysisContext exposes a const view for reads and individual services
 * for late construction. Whole-interface preparation access is private to the
 * initial pipeline. Registration inputs, nominal frontend views,
 * and late specialization publication still require serial access; this
 * ownership split does not yet make the frontend safe for concurrent workers.
 */
struct ProgramInterface {
  /** Preserve file-list startup order without merging the source syntax. */
  bool groupModuleInitializers = false;
  /** Common frontend inputs keyed by reserved declaration identity. */
  std::unordered_map<DeclarationId, DeclarationConstructionData> declarations;
  /** Prepared declare targets keyed by declaration local ID, including unnamed
   * requests. Frontend types stay outside published declaration records.
   */
  std::unordered_map<DeclarationId, sun::types::TypePtr>
      preparedTypeDeclarations;
  /** Class preparation work, allocated only when a shape is requested. */
  std::unordered_map<DeclarationId, ClassConstructionData> classConstruction;
  // Who is declared: the identity of every declaration in the program.
  // Declared before `types`, which is built on top of it.
  DeclarationRegistry declarationRegistry;
  /** Prepared declaration names retained independently of body facts. */
  DeclarationNames declarationNames;
  /** Unfinished callable inputs, erased when canonical contracts are ready. */
  std::unordered_map<DeclarationId, CallableAnalysisState> pendingCallables;
  // What types exist: declared classes, interfaces and enums, and the
  // specializations of generic ones. Shared, because a nominal type can
  // outlive the code that looked it up.
  std::shared_ptr<TypeRegistry> types =
      std::make_shared<TypeRegistry>(declarationRegistry);
  /** Owns retained file, module, parameter, and body scopes for this session.
   * Contexts borrow these environments; their destruction does not invalidate
   * declaration construction inputs. Scope construction remains serial.
   */
  std::unique_ptr<GlobalScope> rootScope;
  /** Owns specialization identities, generated syntax, and deferred bodies. */
  GenericSpecializer specializer{declarationRegistry};

 private:
  friend class SemanticAnalyzer;
  /** Logical source modules in first-occurrence order, including global scope.
   */
  std::vector<DeclarationId> sourceModuleIds_;
  /** Direct source fragments; nested modules have their own entries. */
  std::map<DeclarationId, std::vector<SourceModuleFragment>> sourceModules_;
  /** Completed decisions exposed only through const access; references remain
   * valid when the cache grows. Publication still requires serial access. */
  std::unordered_map<DeclarationId, constants::GlobalInitRecord>
      globalInitializers_;
  /** Borrowed file scopes indexed by source-file local ID; the root owns them.
   */
  std::map<sun::support::SourceFileId, FileScope*> fileScopes_;
  /** Borrowed fragments; lexical parents retain their storage. */
  std::map<DeclarationId, std::map<sun::support::SourceFileId, ModuleScope*>>
      moduleFragments_;
  /** Qualified paths used for explicit artifact-qualified module lookup. */
  std::map<std::string, ModuleScope*> namedModuleFragments_;

 public:
  /** Return the existing absent-local-ID convention for global declarations. */
  static DeclarationId getGlobalModuleId() { return {}; }

  /** Read source module local IDs in deterministic first-occurrence order.
   * Global scope is first, even when empty. Reopened fragments share an entry;
   * nested modules and the bundle being built have separate entries. Imported
   * bundles are excluded. Available after initial preparation finishes.
   */
  const std::vector<DeclarationId>& getSourceModuleIds() const;

  /** Read the direct fragments of one prepared source module.
   * @param module Source module local ID, including getGlobalModuleId().
   * @return Retained fragments in source order; unknown or imported IDs fail.
   */
  const std::vector<SourceModuleFragment>& getSourceModuleFragments(
      DeclarationId module) const;
  /** Read a completed initialization decision without requiring body facts.
   * For example, another module can reuse a constant prepared by this session.
   * @param global Syntax of the registered global declaration.
   * @return Session-owned decision, or null before evaluation completes.
   */
  const constants::GlobalInitRecord* getGlobalInitializer(
      const ast::ExprAST& global) const;

  /** Retain a completed decision for reuse by every context in this session.
   * For example, clearing the producer's expression facts preserves this value.
   * Requires serial access until registry publication is synchronized.
   * @param global Syntax of the registered global declaration.
   * @param record Completed compile-time value or startup decision.
   * @return Canonical decision; an existing decision is never replaced.
   */
  const constants::GlobalInitRecord& cacheGlobalInitializer(
      const ast::ExprAST& global, constants::GlobalInitRecord record);

  /** Finish shared declaration and scope preparation before checking bodies.
   * For example, module names and template parameter bindings become read-only,
   * while a new specialization can still construct its own registration data.
   * Rejects unresolved or failed prerequisites before freezing anything.
   * Repeated calls do nothing; they do not freeze newly constructed scopes or
   * declarations. Requires exclusive access and does not yet synchronize worker
   * publication.
   */
  void finishDeclarationPreparation();

  /** Whether initial declaration and lookup preparation has finished.
   * This reports the existing registration boundary, not a second freeze state.
   */
  bool isDeclarationPreparationFinished() const {
    return declarationRegistry.isRegistrationFrozen();
  }

  /** Prepare a file beneath the session root before body analysis.
   * For example, registration retains one file scope for each source file.
   * @param file Source-file local ID, including zero for synthetic source.
   * @return Existing or newly retained scope; a frozen root rejects creation.
   */
  FileScope& prepareFileScope(sun::support::SourceFileId file);

  /** Read an already prepared file without changing the tree.
   * @param file Source-file local ID.
   * @return Retained scope; throws when the file has not been prepared.
   */
  FileScope& getFileScope(sun::support::SourceFileId file) const;

  /** Prepare a logical module's fragment in another file of the same boundary.
   * Nested modules retain the corresponding enclosing fragments.
   * @param module Existing fragment providing identity and lexical ancestry.
   * @param file Source-file local ID.
   * @return Existing or newly prepared fragment; frozen indexes reject
   * creation.
   */
  ModuleScope& prepareModuleFragment(LexicalScope& module,
                                     sun::support::SourceFileId file);

  /** Select an exact file fragment, preserving module and import boundaries.
   * @param module Module declaration local ID.
   * @param file Required source-file local ID; no other file is a fallback.
   * @return Prepared fragment; throws when absent.
   */
  ModuleScope& getModuleFragment(DeclarationId module,
                                 sun::support::SourceFileId file) const;

  /** Read an exact module/file pair without preparing a scope.
   * @param module Module declaration local ID.
   * @param file Required source-file local ID.
   * @return Retained fragment, or null when the pair has not been prepared.
   */
  ModuleScope* findModuleFragment(DeclarationId module,
                                  sun::support::SourceFileId file) const;

  /** Select a fragment for shared declaration lookup, preferring the given
   * file. Unlike file navigation, declaration lookup can use another retained
   * fragment.
   * @param module Module declaration local ID.
   * @param file Preferred source-file local ID.
   * @return Preferred fragment, another retained fragment, or null.
   */
  ModuleScope* findModuleFragmentForLookup(
      DeclarationId module, sun::support::SourceFileId file) const;

  /** Read a retained fragment by its explicit artifact-qualified path. */
  ModuleScope* findModuleFragmentByPath(const std::string& path) const;

  /** Index a retained fragment during serial module preparation.
   * For example, an alias adds another path to the same module/file fragment.
   * @param fragment Scope already retained by its lexical parent.
   * @param path Qualified lookup path, including any artifact prefix.
   */
  void registerModuleFragment(ModuleScope& fragment, const std::string& path);

  /** Associate borrowed syntax with an already reserved declaration.
   * @param id Declaration identity belonging to this analysis.
   * @param syntax Source or generated syntax retained by the owning context.
   */
  void bindDeclarationSyntax(DeclarationId id, const ast::ExprAST* syntax) {
    declarationRegistry.getDeclarationRecord(id);
    declarations[id].syntax = syntax;
  }

  /** Register the lexical scope before resolving a declaration.
   * For example, class preparation supplies a scope with its type bindings.
   * @param id Reserved declaration identity.
   * @param definitionScope Borrowed scope retained by this analysis session.
   */
  void registerDeclarationDefinitionScope(DeclarationId id,
                                          LexicalScope* definitionScope);

  /** Prepare the lexical lifetime bindings for a declaration.
   * For example, a method's scope inherits its class's lifetime parameters.
   * @param id Declaration whose signature or body needs its parameter scope.
   * @return Retained scope binding existing lifetime declaration local IDs.
   */
  ParameterScope* prepareDeclarationParameterScope(DeclarationId id);

  /** Read an already prepared parameter environment without changing bindings.
   * For example, body checking reuses the scope prepared for its signature.
   * @param id Declaration whose parameter environment has been prepared.
   * @return Retained scope; throws if preparation has not established it.
   */
  ParameterScope* getDeclarationParameterScope(DeclarationId id) const;

  /** Read declaration inputs without creating an entry for an unknown
   * declaration. For example, an unregistered function has no defining scope.
   * @param id Reserved declaration identity, or an absent identity.
   * @return Registered inputs, or empty inputs before registration.
   */
  const DeclarationConstructionData& getDeclarationConstruction(
      DeclarationId id) const {
    static const DeclarationConstructionData empty;
    const auto found = declarations.find(id);
    return found == declarations.end() ? empty : found->second;
  }

  /** Read borrowed syntax of the requested kind; for example, a class
   * definition.
   * @param id Declaration identity, or an absent identity.
   * @return Matching syntax, or null when absent or of another kind.
   */
  template <typename Syntax = ast::ExprAST>
  const Syntax* getDeclarationSyntax(DeclarationId id) const {
    return dynamic_cast<const Syntax*>(getDeclarationConstruction(id).syntax);
  }

  /** Read the function, lambda, or intrinsic prototype retained by this
   * context. For example, an intrinsic uses its compiler-owned prototype
   * directly.
   * @param id Registered callable identity.
   * @return Borrowed prototype; missing callable syntax is an internal error.
   */
  const ast::PrototypeAST& getDeclarationPrototype(DeclarationId id) const;

  /** Read the source name retained during declaration naming.
   * Callable names belong to their prototypes; nominal names belong to their
   * definition syntax. The reference belongs to naming facts or imported
   * syntax.
   */
  const QualifiedName& getDeclarationName(DeclarationId id) const {
    const auto kind = declarationRegistry.getDeclarationRecord(id).getKind();
    if (kind == DeclarationKind::Function || kind == DeclarationKind::Lambda) {
      return declarationNames.name(getDeclarationPrototype(id));
    }
    const auto* syntax = getDeclarationSyntax(id);
    if (!syntax) {
      sun::support::logAndThrowError("Declaration has no source name");
    }
    return declarationNames.name(*syntax);
  }

  /** Read the prepared callable inputs without retaining another signature.
   * For example, a specialized pack appends its resolved elements after the
   * fixed parameters. The temporary value is used by one checker or diagnostic;
   * lookup indexes retain only its declaration identity.
   * @param id Prepared callable identity in this analysis context.
   * @return The current signature and captures; absent result types are errors.
   */
  CallableInputs getCallableSignature(DeclarationId id) const;
  /** Read a prepared callable's language type, including its throwing effect.
   */
  sun::types::TypePtr getCallableType(DeclarationId id) const;
  /** Require the registered lexical context without using the requester's
   * scope. For example, an imported template resolves private names in its
   * definition.
   * @param id Declaration whose frontend scope is required.
   * @return Borrowed defining scope; missing registration reports an error.
   */
  LexicalScope* getDeclarationDefinitionScope(DeclarationId id) const;
  /** Read class shape preparation progress without exposing mutable state. */
  ClassShapePreparationState getClassShapePreparationState(
      DeclarationId id) const;
  /** Whether the class shape is ready for reuse.
   * Active or failed preparation is diagnosed instead of treated as complete.
   */
  bool isClassShapePrepared(DeclarationId id) const;
  /** Begin shape preparation unless it is already complete.
   * For example, a later body pass reuses a ready shape without preparing it
   * again. Re-entry during preparation and retries after failure are diagnosed.
   * @param id Class declaration local ID.
   * @return Whether this caller must prepare the shape; failures are diagnosed.
   */
  bool beginClassShapePreparation(DeclarationId id);
  /** Mark a preparing class's fields and explicit signatures ready. */
  void completeClassShapePreparation(DeclarationId id);
  /** Retain failure when shape preparation exits without completing. */
  void failClassShapePreparation(DeclarationId id);

  /** Read fixed parameter types, excluding the receiver and variadic pack.
   * For example, a body checker reads the same types after pending inputs have
   * been erased. Callable queries read pending inputs before preparation and
   * decode the canonical declaration afterward.
   * @param id Callable declaration local ID.
   * @return Resolved fixed parameter types, or an empty list while unresolved.
   */
  std::vector<sun::types::TypePtr> getCallableParamTypes(
      DeclarationId id) const;
  /** Whether fixed parameters have been resolved. */
  bool hasCallableParamTypes(DeclarationId id) const;
  /** Retain fixed parameters until preparation; afterward, reject differing
   * types. */
  void setCallableParamTypes(DeclarationId id,
                             std::vector<sun::types::TypePtr> types);
  /** Read the result type, or an absent type while unresolved. */
  sun::types::TypePtr getCallableReturnType(DeclarationId id) const;
  /** Whether the result has been resolved. */
  bool hasCallableReturnType(DeclarationId id) const;
  /** Retain the result until preparation; afterward, reject differing types. */
  void setCallableReturnType(DeclarationId id, sun::types::TypePtr type);
  /** Read resolved pack elements; an empty resolved pack is still distinct. */
  std::vector<sun::types::TypePtr> getCallableVariadicTypes(
      DeclarationId id) const;
  /** Whether concrete pack expansion has completed. */
  bool hasCallableVariadicTypes(DeclarationId id) const;
  /** Retain pack types until generated parameter declarations are prepared. */
  void setCallableVariadicTypes(DeclarationId id,
                                std::vector<sun::types::TypePtr> types);
  /** Read capture descriptions through their canonical declaration identities.
   */
  std::vector<Capture> getCallableCaptures(DeclarationId id) const;
  /** Retain capture discovery until preparation; afterward, reject differing
   * captures. */
  void setCallableCaptures(DeclarationId id,
                           const std::vector<Capture>& captures);
  /** Whether the callable needs a capture environment. */
  bool hasCallableClosure(DeclarationId id) const;
  /** Whether a captured environment depends on its creating frame. */
  bool hasCallableRefCaptures(DeclarationId id) const;

  /** Whether a prototype still needs generic or pack specialization. */
  bool isTemplate(const ast::PrototypeAST& prototype) const {
    return prototype.isGeneric() ||
           (prototype.hasVariadicParam() &&
            !hasCallableVariadicTypes(
                declarationRegistry.getDeclarationId(prototype)));
  }

  /** Start a session with builtin types and no source declarations. */
  ProgramInterface();
  /** Release retained scopes before the registries they borrow. */
  ~ProgramInterface();
  /** Keep the registry at a stable address for types and the builder. */
  ProgramInterface(const ProgramInterface&) = delete;
  /** Keep the registry at a stable address for types and the builder. */
  ProgramInterface& operator=(const ProgramInterface&) = delete;

 private:
  /** Index source namespaces before closing initial preparation.
   * @param block Retained program syntax, including source files and imports.
   */
  void prepareSourceModules(const ast::BlockExprAST& block);
  /** Construct a partial member's class/parameter ancestry in its source file.
   * Returned scopes are owned by the session tree and recorded on the
   * declaration.
   */
  LexicalScope& prepareMemberDefinitionScope(LexicalScope& scope,
                                             sun::support::SourceFileId file);
  /** Whether the declaration already has its canonical callable type. */
  bool isCallablePrepared(DeclarationId id) const;
  /** Read unresolved inputs without allocating them. */
  const CallableAnalysisState& getPendingCallableInputs(DeclarationId id) const;
  /** Get unresolved inputs for a registered declaration. */
  CallableAnalysisState& getPendingCallableInputs(DeclarationId id);
};

}  // namespace sun::semantic_analysis
