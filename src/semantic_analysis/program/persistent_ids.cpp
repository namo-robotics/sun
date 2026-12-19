/** @file Reads persistent identities retained in a published program. */
#include <optional>

#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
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
  return assigned(types().get(id).persistentId);
}

const semantic_analysis::PersistentDeclarationId& SemanticUnit::persistentId(
    DeclarationId id) const {
  return assigned(declarations().get(id).persistentId);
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
