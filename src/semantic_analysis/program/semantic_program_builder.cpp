/** @file Validates and publishes program-owned semantic storage. */
#include "semantic_analysis/program/semantic_program_builder.h"

#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
/** Implementation details for builder state transitions. */
namespace {
/** Report a broken publication contract through the compiler diagnostic path.
 */
void require(bool condition, const char* message) {
  if (!condition) {
    support::logAndThrowError(message);
  }
}

/** Complete a reservation once; copy inputs so caller aliases cannot mutate it.
 */
template <typename T>
void finish(std::vector<T>& records, std::vector<RecordState>& states,
            size_t index, const T& record) {
  require(states[index] == RecordState::Reserved,
          "Semantic record is not reserved");
  records[index] = record;
  states[index] = RecordState::Complete;
}

/** Preserve failure permanently instead of publishing a partially resolved
 * record. */
void markFailed(std::vector<RecordState>& states, size_t index) {
  require(states[index] == RecordState::Reserved,
          "Semantic record is not reserved");
  states[index] = RecordState::Failed;
}

}  // namespace

SemanticProgram& SemanticProgramBuilder::active() const {
  require(bool(program_), "Semantic builder has already published");
  return *program_;
}

const DeclarationIdentity& SemanticProgramBuilder::getDeclarationIdentity(
    DeclarationId id) const {
  auto& p = active();
  auto index = id.checkedIndex(p.programId_, declarations_.size());
  if (p.declarations_.records_[index]) {
    return *p.declarations_.records_[index];
  }
  return reservedDeclarationIdentities_[index];
}

DeclarationIdentity& SemanticProgramBuilder::getDeclarationIdentity(
    DeclarationId id) {
  auto& p = active();
  auto index = id.checkedIndex(p.programId_, declarations_.size());
  if (p.declarations_.records_[index]) {
    return *p.declarations_.records_[index];
  }
  return reservedDeclarationIdentities_[index];
}

SyntaxId SemanticProgramBuilder::addSyntax(const SourceSpan& source) {
  auto& p = active();
  require(!source.file.empty() && source.begin <= source.end,
          "Invalid semantic source range");
  p.syntax_.push_back(source);
  return SyntaxId(p.programId_, p.syntax_.size());
}

SemanticNodeId SemanticProgramBuilder::reserveNode() {
  auto& p = active();
  p.tree_.records_.emplace_back();
  nodes_.push_back(RecordState::Reserved);
  return SemanticNodeId(p.programId_, p.tree_.records_.size());
}

TypeId SemanticProgramBuilder::reserveType() {
  auto& p = active();
  p.types_.records_.emplace_back();
  types_.push_back(RecordState::Reserved);
  typeIdDependents_.emplace_back();
  return TypeId(p.programId_, p.types_.records_.size());
}

TypeId SemanticProgramBuilder::internType(const TypeRecord& record) {
  auto& p = active();
  for (size_t i = 0; i < p.types_.records_.size(); ++i) {
    if (types_[i] == RecordState::Complete && p.types_.records_[i] == record) {
      return TypeId(p.programId_, i + 1);
    }
  }
  auto id = reserveType();
  complete(id, record);
  return id;
}

TypeRecord SemanticProgramBuilder::type(TypeId id) const {
  require(state(id) == RecordState::Complete, "Semantic type is incomplete");
  return active().types().get(id);
}

std::unique_ptr<DeclarationRecord> SemanticProgramBuilder::getDeclaration(
    DeclarationId id) const {
  require(state(id) == RecordState::Complete,
          "Semantic declaration is incomplete");
  return active().declarations().get(id).clone();
}

DeclarationId SemanticProgramBuilder::findSpecialization(
    const Specialization& key) const {
  const auto& p = active();
  state(key.origin);
  if (key.enclosing) {
    state(key.enclosing);
  }
  for (auto arg : key.arguments) {
    p.types().get(arg);
  }
  if (key.variadic) {
    for (auto arg : *key.variadic) {
      p.types().get(arg);
    }
  }
  for (size_t i = 0; i < p.declarations_.records_.size(); ++i) {
    const auto& s = getDeclarationIdentity(DeclarationId(p.programId_, i + 1))
                        .specialization;
    if (s && *s == key) {
      return DeclarationId(p.programId_, i + 1);
    }
  }
  return {};
}

DeclarationId SemanticProgramBuilder::reserveSpecialization(
    const Specialization& key) {
  if (auto existing = findSpecialization(key)) {
    return existing;
  }
  auto id = reserveDeclaration();
  getDeclarationIdentity(id).specialization = key;
  trackPersistentIdDependencies(id);
  resolvePersistentIds({true, id.index() - 1});
  return id;
}

DeclarationId SemanticProgramBuilder::reserveDeclaration(
    std::optional<semantic_analysis::PersistentDeclarationId> persistentId) {
  auto& p = active();
  p.declarations_.records_.emplace_back();
  declarations_.push_back(RecordState::Reserved);
  reservedDeclarationIdentities_.emplace_back();
  declarationIdDependents_.emplace_back();
  auto id = DeclarationId(p.programId_, p.declarations_.records_.size());
  if (persistentId) {
    bindPersistentId(id, *persistentId);
  }
  return id;
}

void SemanticProgramBuilder::complete(SemanticNodeId id,
                                      const SemanticNode& node) {
  auto& p = active();
  auto index = id.checkedIndex(p.programId_, nodes_.size());
  require(nodes_[index] == RecordState::Reserved,
          "Semantic record is not reserved");
  p.tree_.records_[index] = node.clone();
  nodes_[index] = RecordState::Complete;
}

void SemanticProgramBuilder::complete(TypeId id, const TypeRecord& record) {
  auto& p = active();
  auto description = record;
  description.persistentId.reset();
  finish(p.types_.records_, types_,
         id.checkedIndex(p.programId_, types_.size()), description);
  trackPersistentIdDependencies(id);
  resolvePersistentIds({false, id.index() - 1});
}

void SemanticProgramBuilder::complete(DeclarationId id,
                                      const DeclarationRecord& record) {
  auto& p = active();
  auto index = id.checkedIndex(p.programId_, declarations_.size());
  require(declarations_[index] == RecordState::Reserved,
          "Semantic record is not reserved");
  const auto& reserved = getDeclarationIdentity(id).specialization;
  require(!reserved || record.specialization == reserved,
          "Specialization completion changed its reserved identity");
  auto description = record.clone();
  const auto& assigned = getDeclarationIdentity(id).persistentId;
  require(!assigned || !description->persistentId ||
              assigned == description->persistentId,
          "Declaration completion changed its persistent ID");
  if (assigned) {
    description->persistentId = assigned;
  }
  const bool tracked = reserved.has_value();
  p.declarations_.records_[index] = std::move(description);
  declarations_[index] = RecordState::Complete;
  reservedDeclarationIdentities_[index] = {};
  if (!tracked) {
    trackPersistentIdDependencies(id);
  }
  resolvePersistentIds({true, index});
}

void SemanticProgramBuilder::fail(SemanticNodeId id) {
  markFailed(nodes_, id.checkedIndex(active().programId_, nodes_.size()));
}

void SemanticProgramBuilder::fail(TypeId id) {
  markFailed(types_, id.checkedIndex(active().programId_, types_.size()));
}

void SemanticProgramBuilder::fail(DeclarationId id) {
  markFailed(declarations_,
             id.checkedIndex(active().programId_, declarations_.size()));
}

RecordState SemanticProgramBuilder::state(DeclarationId id) const {
  return declarations_[id.checkedIndex(active().programId_,
                                       declarations_.size())];
}

RecordState SemanticProgramBuilder::state(TypeId id) const {
  return types_[id.checkedIndex(active().programId_, types_.size())];
}

RecordState SemanticProgramBuilder::state(SemanticNodeId id) const {
  return nodes_[id.checkedIndex(active().programId_, nodes_.size())];
}

DeclarationId SemanticProgramBuilder::module(const std::string& name,
                                             DeclarationId owner,
                                             const SourceOrigin& fragment) {
  auto& p = active();
  p.source(fragment.syntax);
  if (owner) {
    require(
        state(owner) == RecordState::Complete &&
            p.declarations().get(owner).getKind() == DeclarationKind::Module,
        "Module owner must be a completed module");
  }
  for (size_t i = 0; i < p.declarations_.records_.size(); ++i) {
    auto* d = p.declarations_.records_[i].get();
    if (declarations_[i] == RecordState::Complete &&
        d->getKind() == DeclarationKind::Module && d->name == name &&
        d->owner == owner) {
      d->origins.push_back(fragment);
      return DeclarationId(p.programId_, i + 1);
    }
  }
  auto id = reserveDeclaration();
  ModuleDeclarationRecord record;
  record.name = name;
  record.owner = owner;
  record.module = owner;
  record.origins.push_back(fragment);
  complete(id, record);
  return id;
}

void SemanticProgramBuilder::addInitialization(
    const Initialization& initialization) {
  active().initialization_.push_back(initialization);
}

std::unique_ptr<const SemanticProgram> SemanticProgramBuilder::publish() {
  validate();
  return std::move(program_);
}
}  // namespace sun::semantic_analysis::program
