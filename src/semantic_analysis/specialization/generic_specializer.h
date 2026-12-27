/** @file Session-owned specialization creation and syntax storage. */
#pragma once

#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/specialization/specialization_key.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
using sun::ast::PrototypeAST;

class SemanticAnalyzer;
class SemanticContext;

/**
 * Builds and caches the specializations a program asks for. Bodies are
 * analyzed in the scope the template was declared in, so names inside a
 * template resolve as written at the definition site rather than at the call
 * site that triggered the instantiation. Instantiation returns prepared
 * signatures immediately; bodies are always queued until analyzePendingBodies.
 * For example, concurrent requests for Box<i32> share one reserved declaration
 * and AST. All service calls are serialized; recursive requests on the same
 * thread can use unfinished signatures. Direct mutation of shared analysis
 * state or returned syntax must not run concurrently with these calls.
 * Worker contexts and defining scopes must outlive their deferred body work.
 */
class GenericSpecializer {
  /** A deferred body identified in this context's construction storage.
   * For example, a method job retains its receiver's type and declaration ID.
   */
  struct PendingBody {
    DeclarationId declaration;
    std::shared_ptr<sun::types::ClassType> ownerClass;
    bool isMethod = false;
  };

  /** Progress of a specialization's signature, independent of body checking. */
  enum class PreparationState { Reserved, Preparing, Ready };

  /** One reserved instance or generated member retained by the service. */
  struct Entry {
    DeclarationId source;
    std::optional<SpecializationKey> key;
    std::shared_ptr<sun::ast::ExprAST> syntax;
    PreparationState preparation = PreparationState::Reserved;
    std::exception_ptr failure;
  };

  /** Restore recursive preparation state and publish successful signatures.
   * For example, a recursive lookup must leave its caller marked Preparing.
   */
  class SignaturePreparation {
    Entry &entry_;
    PreparationState previous_;
    int exceptionCount_;

   public:
    /** Mark an entry Preparing while remembering the enclosing request. */
    explicit SignaturePreparation(Entry &entry);
    /** Publish success, or restore the enclosing state during unwinding. */
    ~SignaturePreparation();
    /** Keep one guard responsible for completing its entry. */
    SignaturePreparation(const SignaturePreparation &) = delete;
    /** Prevent transferring responsibility for an active preparation. */
    SignaturePreparation &operator=(const SignaturePreparation &) = delete;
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
  std::map<DeclarationId, Entry> entries_;
  /** Retained syntax by template declaration local ID, excluding reservations
   * without syntax. Access is protected by mutex_, like entries_. */
  std::unordered_map<DeclarationId, std::vector<DeclarationId>>
      instancesByTemplate_;
  std::deque<PendingBody> pendingBodies_;

 public:
  /** Use session declarations, which must outlive the specializer. */
  explicit GenericSpecializer(DeclarationRegistry &declarations)
      : declarations_(declarations) {}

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
      SemanticAnalyzer &analyzer, const GenericClassInfo &genericClassInfo,
      const std::vector<sun::types::TypePtr> &typeArgs);
  /** Retrieve the template or generic-method definition by declaration ID. */
  const GenericClassInfo *lookupGenericClassOf(
      SemanticAnalyzer &analyzer,
      const sun::types::ClassType &specialized) const;
  /** Drain prepared specialization bodies in FIFO order, including new jobs.
   * Direct instantiation callers must drain before consuming analyzed bodies.
   * On failure, discard remaining work and preserve the original diagnostic.
   */
  void analyzePendingBodies(SemanticAnalyzer &analyzer);

  /** Discard pending work without analyzing it after a failed compilation. */
  void discardPendingBodies();

  /** Whether prepared specializations still require body checking. */
  bool hasPendingBodies() const;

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
      SemanticAnalyzer &analyzer, const GenericInterfaceInfo &genericInfo,
      const std::vector<sun::types::TypePtr> &typeArgs);
  /** Instantiate Option<i32> from a generic enum template (monomorphization).
   */
  std::shared_ptr<sun::types::EnumType> instantiateGenericEnum(
      SemanticAnalyzer &analyzer, const std::string &baseName,
      const std::vector<sun::types::TypePtr> &typeArgs);
  /** Instantiate an already selected template without repeating name lookup. */
  std::shared_ptr<sun::types::EnumType> instantiateGenericEnum(
      SemanticAnalyzer &analyzer, const GenericEnumInfo &genericInfo,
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
   * Bring a specialization's `args...` pack into scope for body analysis: the
   * pack itself, so `args...` can be expanded, and one variable per element
   * under the name codegen gives that parameter.
   */
  void declareVariadicPack(SemanticAnalyzer &analyzer,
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
  SemanticContext &getContext(SemanticAnalyzer &analyzer) const;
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
