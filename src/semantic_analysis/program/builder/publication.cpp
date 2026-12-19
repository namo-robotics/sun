/** @file Validates and transfers completed or interrupted program ownership. */
#include <cstddef>
#include <memory>
#include <utility>

#include "construction_checks.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/initialization.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/semantic_unit.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
using builder_detail::require;

SemanticUnit& SemanticUnitBuilder::active() const {
  require(bool(program_), "Semantic builder has already published");
  return *program_;
}

void SemanticUnitBuilder::retainDeclarationIdentities() {
  auto& p = active();
  for (auto id : p.declarations_.ids()) {
    auto& record =
        p.declarations_.entries_[p.declarations_.getDeclarationPosition(id)]
            .declaration;
    if (record) {
      if (const auto& key = registry_->getPersistentId(id)) {
        p.declarations_.assignPersistentId(id, *key);
      }
    }
  }
}

std::unique_ptr<const SemanticSnapshot> SemanticUnitBuilder::takeSnapshot() {
  retainDeclarationIdentities();
  return std::unique_ptr<const SemanticSnapshot>(new SemanticSnapshot(
      std::move(program_), std::move(nodes_), std::move(types_)));
}

void SemanticUnitBuilder::addInitialization(
    const Initialization& initialization) {
  active().initialization_.push_back(initialization);
}

void SemanticUnitBuilder::addTargetAssertion(SemanticNodeId assertion) {
  active().targetAssertions_.push_back(assertion);
}

std::unique_ptr<const SemanticUnit> SemanticUnitBuilder::publish() {
  // Frontend assignments use the same registry. Refresh structural type caches
  // before validating the published records.
  for (size_t index = 0; index < active().declarations_.size(); ++index) {
    resolvePersistentIds({true, index});
  }
  validate();
  completeOwnershipEffects();
  retainDeclarationIdentities();
  active().declarations_.buildIndexes();
  return std::move(program_);
}

}  // namespace sun::semantic_analysis::program
