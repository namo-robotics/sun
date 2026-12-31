/** @file Published semantic unit and its source and initialization mappings.
 */
#pragma once

#include <algorithm>
#include <map>
#include <set>
#include <vector>

#include "semantic_analysis/declaration.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/program/initialization.h"
#include "semantic_analysis/program/semantic_tree.h"
#include "semantic_analysis/type_registry.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Owns the immutable semantic representation of one compilation unit.
 * For example, a library and an executable each have their own declarations,
 * types, operation tree, source mappings, and initialization order.
 */
class SemanticUnit {
  friend class SemanticUnitBuilder;
  friend class SemanticSnapshot;
  /** Shared local identity domain supplied by the type registry. */
  ProgramId programId_;
  SemanticTree tree_{programId_};
  DeclarationRegistry declarations_;
  std::shared_ptr<TypeRegistry> types_;
  /** Executable roots owned separately from prepared callable contracts. */
  std::map<DeclarationId, SemanticNodeId> callableBodies_;
  /** Checked global roots retained even when constant evaluation folds them. */
  std::map<DeclarationId, SemanticNodeId> globalInitializers_;
  std::vector<sun::support::SourceLocation> syntax_;
  std::vector<SourceValue> sourceValues_;
  std::vector<Initialization> initialization_;
  /** Target-dependent assertions evaluated before emitting executable bodies.
   */
  std::vector<SemanticNodeId> targetAssertions_;
  /** Directed nominal borrow conversions authorized by import ABI validation.
   */
  std::vector<std::pair<TypeId, TypeId>> nominalBorrows_;
  /** Owned aggregate results consumed by their semantic use sites. */
  std::set<size_t> ownershipTransfers_;
  /** Explicit destructor calls that finish the receiver's cleanup. */
  std::set<size_t> cleanupSuppressions_;

 public:
  /** Prevent copying the identity of a published unit. */
  SemanticUnit(const SemanticUnit&) = delete;
  /** Prevent replacing published storage. */
  SemanticUnit& operator=(const SemanticUnit&) = delete;

  /** Report an explicitly authorized borrow between distinct library revisions.
   */
  bool acceptsNominalBorrow(TypeId source, TypeId target) const {
    return std::find(nominalBorrows_.begin(), nominalBorrows_.end(),
                     std::pair{source, target}) != nominalBorrows_.end();
  }

  /** Report whether this result moves into its consumer.
   * @param id Operation belonging to this unit.
   * @return Whether the semantic use transfers ownership of its aggregate.
   */
  bool transfersOwnership(SemanticNodeId id) const {
    tree_.node(id);
    return ownershipTransfers_.contains(id.index());
  }

  /** Report whether a call explicitly completes its receiver's cleanup.
   * @param id Operation belonging to this unit.
   * @return Whether automatic receiver cleanup must be suppressed afterward.
   */
  bool suppressesCleanup(SemanticNodeId id) const {
    tree_.node(id);
    return cleanupSuppressions_.contains(id.index());
  }

  /** Read the operation tree containing callable bodies and initializers. */
  const SemanticTree& tree() const { return tree_; }

  /** Read the unit's canonical type registry. */
  const TypeRegistry& types() const { return *types_; }

  /** Read the unit's resolved declaration table. */
  const DeclarationRegistry& declarations() const { return declarations_; }

  /** Read a callable body root, or an absent local ID for bodyless code.
   * For example, an imported function has a contract but no local body.
   * @param id Callable declaration local ID belonging to this unit.
   * @return Executable root; unknown or non-callable declarations are errors.
   */
  SemanticNodeId getCallableBody(DeclarationId id) const;
  /** Read a checked global initializer separately from its variable contract.
   * For example, an imported variable has no local initializer root.
   * @param id Variable declaration local ID belonging to this unit.
   * @return Completed root, or an absent local ID when no root is available;
   * unknown or non-variable declarations are errors.
   */
  SemanticNodeId getGlobalInitializer(DeclarationId id) const;

  /** Read a declaration's immutable artifact identity for ABI metadata. */
  const std::string& artifactIdentity(DeclarationId id) const;
  /** Derive a linker symbol from a published declaration and emission role. */
  std::string linkerSymbol(DeclarationId id, const std::string& role) const;
  /** Derive a role-specific symbol for a declaration used within an instance.
   */
  std::string instanceSymbol(DeclarationId origin, DeclarationId instance,
                             const std::string& role) const;

  /** Read expression results associated with original source instances. */
  const std::vector<SourceValue>& sourceValues() const { return sourceValues_; }

  /** Read the owned source range for prepared syntax. */
  const sun::support::SourceLocation& source(SyntaxId id) const {
    return syntax_[id.checkedIndex(programId_, syntax_.size())];
  }

  /** Return all concrete operations originating from one source node. */
  std::vector<SemanticNodeId> instances(SyntaxId id) const;
  /** Return declarations associated with a source node, including generated
   * ones. */
  std::vector<DeclarationId> declarationsFor(SyntaxId id) const;
  /** Read the persistent ID assigned during construction; missing IDs are
   * errors. */
  const semantic_analysis::PersistentTypeId& persistentId(TypeId id) const;
  /** Read an original or instance ID assigned before publication. */
  const semantic_analysis::PersistentDeclarationId& persistentId(
      DeclarationId id) const;

  /** Read module assertions whose operands are exact compile-time constants. */
  const std::vector<SemanticNodeId>& targetAssertions() const {
    return targetAssertions_;
  }

  /** Read constant globals and startup operations in the order selected by
   * semantic analysis. */
  const std::vector<Initialization>& initializationOrder() const {
    return initialization_;
  }

 private:
  /** Create storage privately for one builder. */
  explicit SemanticUnit(std::shared_ptr<TypeRegistry> types)
      : programId_(types->getProgramId()), types_(std::move(types)) {}
};

}  // namespace sun::semantic_analysis::program
