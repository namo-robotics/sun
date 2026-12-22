/** @file Owns checked frontend facts and instantiated syntax for analysis. */
#pragma once

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "ast/ast_fwd.h"
#include "semantic_analysis/callable_construction.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/instantiated_syntax.h"
#include "semantic_analysis/type_registry.h"

/** Source syntax referenced only while analysis is active. */
namespace sun::ast {
class ExprAST;
}

/** Resolves source syntax into owned semantic records. */
namespace sun::semantic_analysis {
struct CallableInputs;
struct SemanticScopeBase;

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
 * The context's scope tree must outlive deferred signature and body work.
 */
struct DeclarationConstructionData {
  /** Borrowed syntax, absent for declarations without an individual node. */
  const ast::ExprAST* syntax = nullptr;
  /** Compiler-owned prototype for an intrinsic without an expression node. */
  const ast::PrototypeAST* intrinsicPrototype = nullptr;
  /** Frontend arguments retained until the instance contract is constructed. */
  std::optional<SpecializationKey> specialization;
  /** Lexical context registered before declaration resolution begins. */
  SemanticScopeBase* definitionScope = nullptr;
};

/** Owns the mutable working data for one semantic analysis session.
 * For example, resolving a variable records its frontend type and constructs
 * its semantic storage through a separate builder. Frontend facts remain
 * available until library export and other session consumers finish.
 * Published programs and editor snapshots own their data.
 */
struct SemanticAnalysisState {
  /** Common frontend inputs keyed by reserved declaration identity. */
  std::unordered_map<DeclarationId, DeclarationConstructionData> declarations;
  /** Class preparation work, allocated only when a shape is requested. */
  std::unordered_map<DeclarationId, ClassConstructionData> classConstruction;
  // Who is declared: the identity of every declaration in the program.
  // Declared before `types`, which is built on top of it.
  DeclarationRegistry declarationRegistry;
  /** Inferred expression types keyed by stable syntax identity. */
  ExpressionFacts expressions;
  /** Unfinished callable inputs, erased when canonical contracts are ready. */
  std::unordered_map<DeclarationId, CallableConstructionData> pendingCallables;
  // What types exist: declared classes, interfaces and enums, and the
  // specializations of generic ones. Shared, because a nominal type can
  // outlive the code that looked it up.
  std::shared_ptr<TypeRegistry> types =
      std::make_shared<TypeRegistry>(declarationRegistry);
  /** Specializations whose frontend signatures are still being resolved. */
  std::set<DeclarationId> resolvingSpecializations;
  /** Concrete function bodies retained only while this analysis session lives.
   */
  InstantiatedSyntax<sun::ast::FunctionAST> functions;
  /** Concrete class shapes and methods retained for frontend analysis. */
  InstantiatedSyntax<sun::ast::ClassDefinitionAST> classes;

  /** Reserve an instance and retain its resolution inputs in this context.
   * For example, Box<i32> reuses its identity on repeated requests.
   * @param key Template identity and frontend arguments selected by the caller.
   * @return The existing or newly reserved specialization identity.
   */
  DeclarationId specialize(const SpecializationKey& key) {
    const auto id = types->specialize(key);
    auto& inputs = declarations[id];
    if (!inputs.specialization) {
      inputs.specialization = key;
    }
    return id;
  }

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
   * @param definitionScope Borrowed scope owned by this analysis context.
   */
  void registerDeclarationDefinitionScope(DeclarationId id,
                                          SemanticScopeBase* definitionScope);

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

  /** Read the qualified source name of a registered callable. */
  const QualifiedName& getDeclarationName(DeclarationId id) const {
    return expressions.name(getDeclarationPrototype(id));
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
  SemanticScopeBase* getDeclarationDefinitionScope(DeclarationId id) const;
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

  /** Access unresolved inputs or the canonical callable contract. */
  CallableConstructionAccess getCallable(const ast::PrototypeAST& prototype) {
    return {*this, prototype};
  }

  /** Read unresolved inputs or the canonical callable contract. */
  const CallableConstructionAccess getCallable(
      const ast::PrototypeAST& prototype) const {
    return {*this, prototype};
  }

  /** Whether a prototype still needs generic or pack specialization. */
  bool isTemplate(const ast::PrototypeAST& prototype) const {
    return prototype.isGeneric() ||
           (prototype.hasVariadicParam() &&
            !getCallable(prototype).hasResolvedVariadicTypes());
  }

  /** Start a session with builtin types and no source declarations. */
  SemanticAnalysisState() = default;
  /** Keep the registry at a stable address for types and the builder. */
  SemanticAnalysisState(const SemanticAnalysisState&) = delete;
  /** Keep the registry at a stable address for types and the builder. */
  SemanticAnalysisState& operator=(const SemanticAnalysisState&) = delete;
};

}  // namespace sun::semantic_analysis
