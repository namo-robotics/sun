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

SyntaxId SemanticProgramBuilder::addSyntax(const SourceSpan& source) {
  auto& p = active();
  require(!source.file.empty() && source.begin <= source.end,
          "Invalid semantic source range");
  p.syntax_.push_back(source);
  return SyntaxId(p.programId_, p.syntax_.size());
}

NodeId SemanticProgramBuilder::reserveNode() {
  auto& p = active();
  p.tree_.records_.emplace_back();
  nodes_.push_back(RecordState::Reserved);
  return NodeId(p.programId_, p.tree_.records_.size());
}

TypeId SemanticProgramBuilder::reserveType() {
  auto& p = active();
  p.types_.records_.emplace_back();
  types_.push_back(RecordState::Reserved);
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

DeclarationRecord SemanticProgramBuilder::declaration(DeclarationId id) const {
  require(state(id) == RecordState::Complete,
          "Semantic declaration is incomplete");
  return active().declarations().get(id);
}

DeclarationId SemanticProgramBuilder::findSpecialization(
    const Specialization& key) const {
  const auto& p = active();
  p.declarations().get(key.origin);
  if (key.enclosing) {
    p.declarations().get(key.enclosing);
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
    const auto& s = p.declarations_.records_[i].specialization;
    if (declarations_[i] == RecordState::Complete && s && *s == key) {
      return DeclarationId(p.programId_, i + 1);
    }
  }
  return {};
}

DeclarationId SemanticProgramBuilder::reserveDeclaration() {
  auto& p = active();
  p.declarations_.records_.emplace_back();
  declarations_.push_back(RecordState::Reserved);
  return DeclarationId(p.programId_, p.declarations_.records_.size());
}

void SemanticProgramBuilder::complete(NodeId id, const SemanticNode& node) {
  auto& p = active();
  auto index = id.checkedIndex(p.programId_, nodes_.size());
  require(nodes_[index] == RecordState::Reserved,
          "Semantic record is not reserved");
  p.tree_.records_[index] = node.clone();
  nodes_[index] = RecordState::Complete;
}

void SemanticProgramBuilder::complete(TypeId id, const TypeRecord& record) {
  auto& p = active();
  finish(p.types_.records_, types_,
         id.checkedIndex(p.programId_, types_.size()), record);
}

void SemanticProgramBuilder::complete(DeclarationId id,
                                      const DeclarationRecord& record) {
  auto& p = active();
  finish(p.declarations_.records_, declarations_,
         id.checkedIndex(p.programId_, declarations_.size()), record);
}

void SemanticProgramBuilder::fail(NodeId id) {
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

RecordState SemanticProgramBuilder::state(NodeId id) const {
  return nodes_[id.checkedIndex(active().programId_, nodes_.size())];
}

DeclarationId SemanticProgramBuilder::module(const std::string& name,
                                             DeclarationId owner,
                                             const SourceOrigin& fragment) {
  auto& p = active();
  p.source(fragment.syntax);
  if (owner) {
    require(state(owner) == RecordState::Complete &&
                p.declarations().get(owner).kind == DeclarationKind::Module,
            "Module owner must be a completed module");
  }
  for (size_t i = 0; i < p.declarations_.records_.size(); ++i) {
    auto& d = p.declarations_.records_[i];
    if (declarations_[i] == RecordState::Complete &&
        d.kind == DeclarationKind::Module && d.name == name &&
        d.owner == owner) {
      d.origins.push_back(fragment);
      return DeclarationId(p.programId_, i + 1);
    }
  }
  auto id = reserveDeclaration();
  DeclarationRecord record;
  record.kind = DeclarationKind::Module;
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
