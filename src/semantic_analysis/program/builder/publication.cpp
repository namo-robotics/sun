/** @file Validates and transfers completed or interrupted program ownership. */
#include "construction_checks.h"
#include "semantic_analysis/program/builder/semantic_program_builder.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
using builder_detail::require;

SemanticProgram& SemanticProgramBuilder::active() const {
  require(bool(program_), "Semantic builder has already published");
  return *program_;
}

void SemanticProgramBuilder::retainDeclarationIdentities() {
  auto& p = active();
  for (auto id : p.declarations_.ids()) {
    auto& record = p.declarations_.records_[p.declarations_.position(id)];
    if (record) {
      record->persistentId = registry_->getPersistentId(id);
    }
  }
}

std::unique_ptr<const SemanticSnapshot> SemanticProgramBuilder::takeSnapshot() {
  retainDeclarationIdentities();
  return std::unique_ptr<const SemanticSnapshot>(
      new SemanticSnapshot(std::move(program_), std::move(nodes_),
                           std::move(types_), std::move(declarations_)));
}

void SemanticProgramBuilder::addInitialization(
    const Initialization& initialization) {
  active().initialization_.push_back(initialization);
}

void SemanticProgramBuilder::addTargetAssertion(SemanticNodeId assertion) {
  active().targetAssertions_.push_back(assertion);
}

std::unique_ptr<const SemanticProgram> SemanticProgramBuilder::publish() {
  // Frontend assignments use the same registry. Refresh structural type caches
  // before validating the published records.
  for (size_t index = 0; index < declarations_.size(); ++index) {
    resolvePersistentIds({true, index});
  }
  validate();
  completeOwnershipEffects();
  retainDeclarationIdentities();
  return std::move(program_);
}

}  // namespace sun::semantic_analysis::program
