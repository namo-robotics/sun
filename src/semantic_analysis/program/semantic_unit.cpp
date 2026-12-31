/** @file Queries source mappings and persistent identities in published
 * semantic data. */
#include "semantic_analysis/program/semantic_unit.h"

#include <cstddef>
#include <optional>
#include <vector>

#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/ids.h"
#include "support/error.h"

/** Queries source mappings and persistent identities in published semantic
 * data. */
namespace sun::semantic_analysis::program {

SemanticNodeId SemanticUnit::getCallableBody(DeclarationId id) const {
  declarations().getDefinedRecord<CallableDeclarationRecord>(id);
  const auto found = callableBodies_.find(id);
  return found == callableBodies_.end() ? SemanticNodeId{} : found->second;
}

SemanticNodeId SemanticUnit::getGlobalInitializer(DeclarationId id) const {
  declarations().getDefinedRecord<VariableDeclarationRecord>(id);
  const auto found = globalInitializers_.find(id);
  return found == globalInitializers_.end() ? SemanticNodeId{} : found->second;
}

std::vector<SemanticNodeId> SemanticUnit::instances(SyntaxId id) const {
  source(id);
  std::vector<SemanticNodeId> result;
  for (size_t i = 0; i < tree_.records_.size(); ++i) {
    if (tree_.records_[i]->origin.syntax == id) {
      result.push_back(SemanticNodeId(programId_, i + 1));
    }
  }
  return result;
}

std::vector<DeclarationId> SemanticUnit::declarationsFor(SyntaxId id) const {
  source(id);
  std::vector<DeclarationId> result;
  for (size_t i = 0; i < declarations_.entries_.size(); ++i) {
    for (const auto& origin : declarations_.entries_[i].declaration->origins) {
      if (origin.syntax == id) {
        result.push_back(declarations_.ids_[i]);
        break;
      }
    }
  }
  return result;
}

/** Validate retained identity queries. */
namespace {
/** Return an assigned identity without deriving or mutating any data. */
template <typename Id>
const Id& assigned(const std::optional<Id>& id) {
  if (!id) {
    support::logAndThrowError("Persistent ID is not assigned yet");
  }
  return *id;
}
}  // namespace

const semantic_analysis::PersistentTypeId& SemanticUnit::persistentId(
    TypeId id) const {
  return assigned(types().getTypeRecord(id).persistentId);
}

const semantic_analysis::PersistentDeclarationId& SemanticUnit::persistentId(
    DeclarationId id) const {
  return assigned(declarations().getDefinedRecord(id).persistentId);
}

const std::string& SemanticUnit::artifactIdentity(DeclarationId id) const {
  return persistentId(id).encoding();
}

std::string SemanticUnit::linkerSymbol(DeclarationId id,
                                       const std::string& role) const {
  return persistentId(id).symbol(role);
}

std::string SemanticUnit::instanceSymbol(DeclarationId origin,
                                         DeclarationId instance,
                                         const std::string& role) const {
  return semantic_analysis::PersistentDeclarationId::inInstance(
             persistentId(origin), persistentId(instance))
      .symbol(role);
}

}  // namespace sun::semantic_analysis::program
