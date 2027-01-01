/** @file Session-owned specialization creation and syntax storage. */
#pragma once

#include <cstddef>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/specialization/specialization_key.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
using sun::ast::PrototypeAST;

class SemanticAnalyzer;
class AnalysisContext;

/**
 * Builds and caches the specializations a program asks for. Bodies are
 * analyzed in the scope the template was declared in, so names inside a
 * template resolve as written at the definition site rather than at the call
 * site that triggered the instantiation. Instantiation returns prepared
 * signatures immediately; bodies remain queued until the requester or an
 * assigned preparation-work task drains them.
 * For example, concurrent requests for Box<i32> share one reserved declaration
 * and AST. All service calls are serialized; recursive requests on the same
 * thread can use unfinished signatures. Direct mutation of shared analysis
 * state or returned syntax must not run concurrently with these calls.
 * The first body requester keeps responsibility; later requests reuse its
 * contract. Collection leaves bodies unclaimed until needed. Requesting
 * contexts and defining scopes must outlive their deferred work.
 */
class GenericSpecializer {
  /** Progress of a specialization's signature, independent of body checking. */
  enum class PreparationState { Reserved, Preparing, Ready };

  /** Whether a drain may claim preparation work without an assigned requester.
   */
  enum class BodySelection { RequestedOnly, IncludeUnclaimed };

  /** One reserved instance or generated member, including deferred body work.
   * For example, a method instance retains its receiver until body analysis
   * claims it. Module queues refer to this record by declaration local ID.
   */
  struct SpecializationEntry {
    /** Original template or member declaration local ID. */
    DeclarationId source;
    /** Request identity; absent for generated members. */
    std::optional<SpecializationKey> key;
    /** Generated syntax retained for analysis and diagnostics. */
    std::shared_ptr<sun::ast::ExprAST> syntax;
    /** Signature preparation progress, independent of body analysis. */
    PreparationState preparation = PreparationState::Reserved;
    /** Saved failure rethrown on subsequent requests. */
    std::exception_ptr failure;
    /** Whether body analysis was ever queued; stays true after draining. */
    bool bodyAnalysisScheduled = false;
    /** Requesting context responsible for the body, independent of its module.
     * Null until a body is needed outside declaration collection. Once claimed,
     * later requests cannot take over or repeat its analysis.
     */
    const AnalysisContext *bodyAnalysisContext = nullptr;
    /** Class context retained until body analysis or queue discard. */
    std::shared_ptr<sun::types::ClassType> ownerClass;
    /** Whether deferred callable analysis uses method semantics. */
    bool isMethod = false;
    /** Order of body-analysis queue registration, valid only once scheduled. */
    size_t queueOrder = 0;
  };

  /** Restore recursive preparation state and publish successful signatures.
   * For example, a recursive lookup must leave its caller marked Preparing.
   */
  class SignaturePreparationGuard {
    SpecializationEntry &entry_;
    PreparationState previous_;
    int exceptionCount_;

   public:
    /** Mark an entry Preparing while remembering the enclosing request. */
    explicit SignaturePreparationGuard(SpecializationEntry &entry);
    /** Publish success, or restore the enclosing state during unwinding. */
    ~SignaturePreparationGuard();
    /** Keep one guard responsible for completing its entry. */
    SignaturePreparationGuard(const SignaturePreparationGuard &) = delete;
    /** Prevent transferring responsibility for an active preparation. */
    SignaturePreparationGuard &operator=(const SignaturePreparationGuard &) =
        delete;
    /** Expose a finished signature before constructing its semantic contract.
     */
    void finish();
  };

  DeclarationRegistry &declarations_;
  /** Serializes requests, including their changes to shared frontend state.
   * Recursive calls on the constructing thread may use reserved declarations.
   */
  mutable std::recursive_mutex mutex_;
  std::unordered_map<SpecializationKey, DeclarationId, SpecializationKeyHash>
      specializations_;
  std::map<DeclarationId, SpecializationEntry> entries_;
  /** Retained syntax by template declaration local ID, excluding reservations
   * without syntax. Access is protected by mutex_, like entries_. */
  std::unordered_map<DeclarationId, std::vector<DeclarationId>>
      instancesByTemplate_;
  /** Queued specializations grouped by their declaration's module local ID.
   * An absent module local ID represents declarations at the source root.
   * Queue order preserves the serial drain's original registration order.
   */
  using SpecializationQueues = std::map<DeclarationId, std::deque<DeclarationId>>;
  /** Work waiting for a batch, including discoveries made by the current batch. */
  SpecializationQueues pendingSpecializations_;
  size_t nextQueueOrder_ = 0;

 public:
  /** Use session declarations, which must outlive the specializer. */
  explicit GenericSpecializer(DeclarationRegistry &declarations)
      : declarations_(declarations) {}

  /** Release context claims when a serial task hands its decisions to the
   * session. Queued work becomes claimable by the next task; completed work
   * remains completed and is never queued again.
   * @param context Checking context whose lifetime is ending.
   */
  void releaseBodyClaims(const AnalysisContext& context);

  /** Atomically find or reserve an instance before resolving recursive types.
   * For example, simultaneous requests for Box<i32> receive the same ID.
   * @param key Template and semantic arguments belonging to this session.
   * @return Existing or newly allocated declaration ID; rethrows saved
   * failures.
   */
  DeclarationId reserveSpecialization(const SpecializationKey &key);
  /** Find a reserved instance, or an absent ID; rethrow a saved failure. */
  DeclarationId findSpecialization(const SpecializationKey &key) const;
  /** Copy an instance's frontend arguments, absent for ordinary declarations.
   */
  std::optional<SpecializationKey> getSpecialization(DeclarationId id) const;
  /** Whether a recursive request has reached an unfinished signature. */
  bool isPreparing(DeclarationId id) const;
  /** Read retained class syntax; mutation requires serialized analysis. */
  std::shared_ptr<sun::ast::ClassDefinitionAST> getClassSyntax(
      DeclarationId id) const;
  /** Read retained function syntax; mutation requires serialized analysis. */
  std::shared_ptr<sun::ast::FunctionAST> getFunctionSyntax(
      DeclarationId id) const;
  /** Snapshot retained class syntax using the template's index.
   * For example, Box returns its retained Box<i32> and Box<i64> syntax.
   * @param templateDeclaration Template declaration local ID.
   * @return An independent map in declaration local ID order. Reservations
   * without syntax are omitted; body readiness is not required.
   */
  std::map<DeclarationId, std::shared_ptr<sun::ast::ClassDefinitionAST>>
  getClassInstances(DeclarationId templateDeclaration) const;
  /** Snapshot retained function syntax using the template's index.
   * For example, a generic method returns instances for its class owner.
   * @param templateDeclaration Function or method template declaration local
   * ID.
   * @return An independent map in declaration local ID order, including
   * generated interface methods. Body readiness is not required.
   */
  std::map<DeclarationId, std::shared_ptr<sun::ast::FunctionAST>>
  getFunctionInstances(DeclarationId templateDeclaration) const;

  // ---- Classes -----------------------------------------------------------

  /**
   * Monomorphize a generic class for the given type arguments, reusing the
   * specialization if it already exists.
   */
  std::shared_ptr<sun::types::ClassType> instantiateGenericClass(
      SemanticAnalyzer &analyzer, const std::string &baseName,
      const std::vector<sun::types::TypePtr> &typeArgs);
  /** The same when the template has already been looked up. */
  std::shared_ptr<sun::types::ClassType> instantiateGenericClass(
      SemanticAnalyzer &analyzer, DeclarationId templateDeclaration,
      const std::vector<sun::types::TypePtr> &typeArgs);
  /** Retrieve the template or generic-method definition by declaration ID. */
  DeclarationId lookupGenericClassOf(
      SemanticAnalyzer &analyzer,
      const sun::types::ClassType &specialized) const;
  /** Finish this requester's claimed bodies across all definition modules.
   * For example, B checks A.identity<i32> and its nested requests before B's
   * task completes. Unclaimed collection work and other producers stay queued.
   * @param analyzer Producer whose context owns the claimed work.
   */
  void analyzeRequestedSpecializations(SemanticAnalyzer &analyzer);

  /** Analyze queued bodies in registration order for all or one module.
   * For example, selecting a caller's module leaves newly requested bodies
   * from other modules queued. New work for the selected module is drained.
   * Drains batches under the service lock until this analyzer has no eligible
   * owned or unclaimed bodies.
   * @param analyzer Requesting analyzer, whose context must outlive its work.
   * @param module Selected definition-owner module local ID; an absent local ID
   * selects source root work, while std::nullopt selects all modules.
   */
  void analyzeQueuedSpecializations(
      SemanticAnalyzer &analyzer,
      std::optional<DeclarationId> module = std::nullopt);

  /** Analyze one batch of already queued bodies for all or one module.
   * For example, if first<T> requests second<T>, the new second<T> body stays
   * pending for the next batch, even when both belong to the same module.
   * Takes ownership of the selected pending queues and checks eligible bodies
   * in registration order. Unused imported bodies return to pending work.
   * Analysis remains serialized; failure discards owned and pending work.
   * Only this analyzer's bodies and eligible unclaimed bodies are selected.
   * @param analyzer Requesting analyzer, whose context must outlive its work.
   * @param module Selected definition-owner module local ID; an absent local ID
   * selects source root work, while std::nullopt selects all modules.
   * @return Number of queued specializations processed; a class and its
   * methods count as one entry. Zero means no selected work was eligible,
   * not that every module is complete or every request has settled.
   */
  size_t analyzeQueuedSpecializationBatch(
      SemanticAnalyzer &analyzer,
      std::optional<DeclarationId> module = std::nullopt);

  /** Snapshot module local IDs with queued work, without scanning declarations.
   * The returned local ID order is not a persistent output order. Imported
   * bodies retain their existing module until synthetic owners are introduced.
   * @return Independent module list; an absent local ID denotes source root.
   */
  std::vector<DeclarationId> getQueuedSpecializationModules() const;

  /** Discard queued work without analyzing it after a failed compilation. */
  void discardQueuedSpecializations();

  /** Whether prepared specializations still require body checking. */
  bool hasQueuedSpecializations() const;

  // ---- Functions ---------------------------------------------------------

  /**
   * Monomorphize a generic function for the given type arguments, reusing the
   * cached specialization when there is one. Empty when it cannot be built.
   * variadicArgTypes carries the types filling an `args...` pack at the call
   * site; like the method path, they drive the specialization's arity and its
   * specialization key, and `std::nullopt` defers a pack-bearing template until
   * a call site supplies them.
   */
  std::optional<DeclarationId> instantiateGenericFunction(
      SemanticAnalyzer &analyzer, DeclarationId genericInfo,
      const std::vector<sun::types::TypePtr> &typeArgs,
      const std::optional<std::vector<sun::types::TypePtr>> &variadicArgTypes =
          std::nullopt);
  /**
   * Instantiate for a call site: same as instantiateGenericFunction, but a
   * failure is the call's error rather than an empty optional to unpack.
   */
  DeclarationId requireGenericSpecialization(
      SemanticAnalyzer &analyzer, DeclarationId genericInfo,
      const std::vector<sun::types::TypePtr> &typeArgs,
      const std::string &displayName,
      std::optional<sun::support::SourceLocation> loc,
      const std::optional<std::vector<sun::types::TypePtr>> &variadicArgTypes =
          std::nullopt);
  /**
   * Type-argument inference itself is sun::semantic_analysis
   * (generic_type_arguments.h). The signature a generic function has under
   * the given type arguments, without instantiating it: what a call in a
   * template body resolves to until the enclosing generic is specialized.
   */
  sun::types::TypePtr genericFunctionSignature(
      SemanticAnalyzer &analyzer, DeclarationId genericInfo,
      const std::vector<sun::types::TypePtr> &typeArgs);
  /**
   * True when a call cannot be specialized yet because the template's type
   * arguments are still type parameters. Usually that shows in typeArgs, but
   * a pack-only template has none of its own and may still borrow a type
   * parameter from an enclosing generic through `args...: _params_of<T>`.
   */
  bool templateStillAbstract(SemanticAnalyzer &analyzer,
                             DeclarationId genericInfo,
                             const std::vector<sun::types::TypePtr> &typeArgs);
  // ---- Methods -----------------------------------------------------------

  /**
   * Instantiates a generic method on a class with specific type arguments.
   * Retains generated syntax in this context and returns its declaration ID.
   * variadicArgTypes carries the resolved types of the actual variadic
   * arguments at the call site (for a method ending in a pack). When
   * the method is variadic, these drive the specialization's arity, its init
   * overload selection, and its specialization key. `std::nullopt` means "no
   * call info available" (e.g. from type inference): a variadic method is then
   * not specialized here and the call-site trigger, which supplies the types
   * (possibly an empty vector for a zero-arg call), does the real work.
   */
  DeclarationId instantiateGenericMethod(
      SemanticAnalyzer &analyzer,
      std::shared_ptr<sun::types::ClassType> classType,
      const std::string &methodName,
      const std::vector<sun::types::TypePtr> &methodTypeArgs,
      const std::optional<std::vector<sun::types::TypePtr>> &variadicArgTypes =
          std::nullopt);
  /**
   * Find a generic method's FunctionAST on a class by name (nullptr if none).
   */
  sun::ast::FunctionAST *findGenericMethodAST(
      SemanticAnalyzer &analyzer, const sun::types::ClassType *classType,
      const std::string &methodName);
  // ---- Interfaces and enums ----------------------------------------------

  /**
   * Monomorphize a generic interface for the given type arguments, reusing
   * the specialization if it already exists.
   */
  std::shared_ptr<sun::types::InterfaceType> instantiateGenericInterface(
      SemanticAnalyzer &analyzer, const std::string &baseName,
      const std::vector<sun::types::TypePtr> &typeArgs);
  /** Instantiate an already selected template without repeating name lookup. */
  std::shared_ptr<sun::types::InterfaceType> instantiateGenericInterface(
      SemanticAnalyzer &analyzer, DeclarationId templateDeclaration,
      const std::vector<sun::types::TypePtr> &typeArgs);
  /** Instantiate Option<i32> from a generic enum template (monomorphization).
   */
  std::shared_ptr<sun::types::EnumType> instantiateGenericEnum(
      SemanticAnalyzer &analyzer, const std::string &baseName,
      const std::vector<sun::types::TypePtr> &typeArgs);
  /** Instantiate an already selected template without repeating name lookup. */
  std::shared_ptr<sun::types::EnumType> instantiateGenericEnum(
      SemanticAnalyzer &analyzer, DeclarationId templateDeclaration,
      const std::vector<sun::types::TypePtr> &typeArgs);
  // ---- Constraints and variadic packs ------------------------------------

  /**
   * Check each type argument against its parameter's constraint, if it has
   * one, and report the first violation. Call it at every instantiation
   * point, right after the arity check.
   *
   * Defer arguments containing unresolved type parameters, such as Box<U>
   * while resolving a generic signature. Check them when specialization
   * supplies concrete types; deferral does not prove constraint satisfaction.
   *
   * `what` and `name` name the thing being instantiated, e.g.
   * ("generic function", "spawn").
   */
  void checkTypeParameterConstraints(
      SemanticAnalyzer &analyzer,
      const std::vector<sun::ast::TypeParameter> &typeParams,
      const std::vector<sun::types::TypePtr> &typeArgs, const std::string &what,
      const std::string &name,
      std::optional<sun::support::SourceLocation> loc = std::nullopt);
  /**
   * Retain a specialization's pack types and parameter local IDs for expansion.
   * For example, `args...` expands without looking up element labels.
   * @param analyzer Analyzer whose function scope retains the pack.
   * @param proto Specialized prototype supplying the pack's parameter records.
   */
  void prepareVariadicPack(SemanticAnalyzer &analyzer,
                           const PrototypeAST &proto);
  /**
   * Record a specialization's pack element types on its cloned prototype and
   * check them against the pack's declared type annotation. `_params_of<C>`
   * for a class C means C must have a matching `init` overload; for a lambda,
   * that lambda's parameters must match. Any other annotation is recorded and
   * left unchecked. Call inside the type parameter scope, so the `T` in
   * `_params_of<T>` resolves.
   */
  void applyVariadicParamTypes(
      SemanticAnalyzer &analyzer, PrototypeAST &clonedProto,
      const PrototypeAST &proto,
      const std::vector<sun::types::TypePtr> &variadicArgTypes,
      std::optional<sun::support::SourceLocation> loc);

 private:
  /** Register a body once and claim it for its requester when already needed.
   * For example, B prepares A's method while later C requests reuse its
   * contract. Call while holding mutex_. Collection leaves the body unclaimed.
   * @param analyzer Analyzer requesting the specialization.
   * @param declaration Prepared specialization declaration local ID.
   * @param ownerClass Receiver context retained until body analysis.
   * @param isMethod Whether the specialization is a method.
   */
  void queueSpecialization(SemanticAnalyzer &analyzer,
                           DeclarationId declaration,
                           std::shared_ptr<sun::types::ClassType> ownerClass,
                           bool isMethod = false);
  /** Assign an unclaimed body to the requesting context when needed.
   * For example, a context using a previously collected interface can claim
   * its default method bodies. Existing claims are preserved. Declarations
   * without queued bodies are ignored; saved failures are rethrown.
   * Declaration collection leaves bodies unclaimed. Call while holding mutex_.
   * @param context Requesting context from this compilation session.
   * @param declaration Specialization or generated member declaration local ID.
   * @param needsBody Whether the requester's builder requires this body.
   */
  void claimSpecializationBody(const AnalysisContext &context,
                               DeclarationId declaration, bool needsBody);
  /** Remove the earliest eligible specialization from queues owned by a drain.
   * For example, imported bodies remain queued until the builder needs them.
   * Holds no references into queues after removal. Call while holding mutex_.
   * @param analyzer Analyzer whose builder decides which bodies are needed.
   * @param queues Work owned by the current drain, separate from new requests.
   * @param selection Whether unclaimed preparation work is eligible.
   * @return Removed declaration local ID, or absent when no body is eligible.
   */
  DeclarationId takeQueuedSpecialization(SemanticAnalyzer &analyzer,
                                         SpecializationQueues &queues,
                                         BodySelection selection);
  /** Drain one batch, selecting either owned requests or eligible module work.
   * New discoveries remain pending for the next batch. Call while holding
   * mutex_.
   * @param analyzer Producer whose context checks selected bodies.
   * @param module Optional definition-owner filter.
   * @param selection Whether unclaimed preparation work is eligible.
   * @return Number of queued specialization entries processed.
   */
  size_t analyzeSpecializationBatch(SemanticAnalyzer &analyzer,
                                    std::optional<DeclarationId> module,
                                    BodySelection selection);
  /** Register a nominal instance's lifetime binders before preparing members.
   * For example, Box<'a, i32> owns a binder distinct from its template's 'a.
   * @param instance Reserved nominal specialization declaration local ID.
   * @param origin Template supplying the declared lifetime parameters.
   */
  void registerLifetimeParameters(DeclarationId instance, DeclarationId origin);
  /** Analyze one owned body in its defining context and retain any failure.
   * For example, a method uses its saved receiver class and its definition's
   * lexical lifetime bindings without inheriting the requester's scope.
   * Restores the requester's context on success or failure. Call while holding
   * mutex_.
   * @param analyzer Analyzer from this compilation session.
   * @param declaration Specialization declaration local ID removed from a
   * queue.
   */
  void analyzeSpecializationBody(SemanticAnalyzer &analyzer,
                                 DeclarationId declaration);
  /** Release receiver contexts and retain the active failure for queued work.
   * For example, a failed drain discards both its remaining and pending work.
   * Call while holding mutex_.
   * @param queues Queues to discard, emptied on return.
   */
  void discardQueuedSpecializations(SpecializationQueues &queues);
  /** Copy one template's retained instances of the requested syntax kind.
   * For example, a class query omits function syntax. Holds mutex_ while
   * reading the index and entries.
   * @param templateDeclaration Template declaration local ID.
   * @return An independent map ordered by instance declaration local ID.
   */
  template <typename Syntax>
  std::map<DeclarationId, std::shared_ptr<Syntax>> getInstances(
      DeclarationId templateDeclaration) const;
  /** Return the worker context, rejecting a worker from another session.
   * Call while holding mutex_ before using shared frontend state.
   * @param analyzer Worker requesting specialization in this session.
   * @return The worker's mutable analysis context.
   */
  AnalysisContext &getContext(SemanticAnalyzer &analyzer) const;
  /** Retain generated syntax before recursive requests can reuse its body. */
  void retainSyntax(DeclarationId source, DeclarationId instance,
                    std::shared_ptr<sun::ast::ExprAST> syntax);
  /** Check ordinary specialized methods, then constructor initialization. */
  void analyzeClassBody(SemanticAnalyzer &analyzer,
                        sun::ast::ClassDefinitionAST &ast,
                        std::shared_ptr<sun::types::ClassType> classType);
  /** Bind prepared parameters, captures and packs before checking a callable.
   */
  void analyzeCallableBody(SemanticAnalyzer &analyzer,
                           sun::ast::FunctionAST &ast,
                           std::shared_ptr<sun::types::ClassType> classType,
                           bool isMethod);
};

}  // namespace sun::semantic_analysis
