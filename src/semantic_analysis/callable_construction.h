/** @file Pending callable inputs and access to completed signatures. */
#pragma once
#include <optional>

#include "ast/prototype_ast.h"
#include "semantic_analysis/capture.h"

/** Resolves callable construction without retaining completed signature copies.
 */
namespace sun::semantic_analysis {
struct SemanticAnalysisState;

/** Inputs retained only until a callable signature has been prepared.
 * For example, a pack's types are known before its generated parameter IDs.
 */
struct CallableConstructionData {
  std::optional<std::vector<sun::types::TypePtr>> parameters;
  sun::types::TypePtr result;
  std::optional<std::vector<sun::types::TypePtr>> pack;
  std::vector<Capture> captures;
};

/** Accesses pending inputs or the authoritative completed declaration.
 * For example, parameter reads decode the callable record's canonical type.
 * This view stores no signature. Setters update pending inputs or verify that
 * repeated preparation preserves an already completed signature.
 */
class CallableConstructionAccess {
  const SemanticAnalysisState& state_;
  SemanticAnalysisState* mutableState_ = nullptr;
  const ast::PrototypeAST& prototype_;

 public:
  /** Borrow a declaration's owning state and retained source prototype. */
  CallableConstructionAccess(SemanticAnalysisState& state,
                             const ast::PrototypeAST& prototype)
      : state_(state), mutableState_(&state), prototype_(prototype) {}

  /** Borrow immutable construction inputs for read-only queries. */
  CallableConstructionAccess(const SemanticAnalysisState& state,
                             const ast::PrototypeAST& prototype)
      : state_(state), prototype_(prototype) {}

  /** Read fixed parameter types, excluding the receiver and variadic pack. */
  std::vector<sun::types::TypePtr> getResolvedParamTypes() const;
  /** Whether fixed parameters have been resolved. */
  bool hasResolvedParamTypes() const;
  /** Retain fixed parameters until signature preparation completes. */
  void setResolvedParamTypes(std::vector<sun::types::TypePtr> types);
  /** Read the result type, or an absent type while unresolved. */
  sun::types::TypePtr getResolvedReturnType() const;
  /** Whether the result has been resolved. */
  bool hasResolvedReturnType() const;
  /** Retain the result until signature preparation completes. */
  void setResolvedReturnType(sun::types::TypePtr type);
  /** Read resolved pack elements; an empty resolved pack is still distinct. */
  std::vector<sun::types::TypePtr> getResolvedVariadicTypes() const;
  /** Whether concrete pack expansion has completed. */
  bool hasResolvedVariadicTypes() const;
  /** Retain pack types until generated parameter declarations are prepared. */
  void setResolvedVariadicTypes(std::vector<sun::types::TypePtr> types);
  /** Read capture descriptions through their canonical declaration identities.
   */
  std::vector<Capture> getCaptures() const;
  /** Retain capture discovery until the callable signature is prepared. */
  void setCaptures(const std::vector<Capture>& captures);
  /** Whether the callable needs a capture environment. */
  bool hasClosure() const;
  /** Whether a captured environment depends on its creating frame. */
  bool hasRefCaptures() const;

 private:
  /** Whether the declaration already has its canonical callable type. */
  bool isPrepared() const;
  /** Read unresolved inputs without allocating them. */
  const CallableConstructionData& pending() const;
  /** Get unresolved inputs for a registered declaration. */
  CallableConstructionData& pending();
};
}  // namespace sun::semantic_analysis
