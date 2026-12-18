/** @file Reserves and completes declarations, modules and specializations. */
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include "construction_checks.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/declarations/declaration_identity.h"
#include "semantic_analysis/program/declarations/declaration_kind.h"
#include "semantic_analysis/program/declarations/declaration_record.h"
#include "semantic_analysis/program/declarations/module_declaration_record.h"
#include "semantic_analysis/program/declarations/specialization.h"
#include "semantic_analysis/program/declarations/variable_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/type.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
using builder_detail::markFailed;
using builder_detail::require;

SemanticNodeId SemanticUnitBuilder::completeVariable(
    DeclarationId id, VariableDeclarationRecord record,
    SemanticNodeId initializer, bool global) {
  const auto source = record.origins.front();
  const auto unit = internType(TypeRecord{});
  auto operation =
      buildAssign(unit, ValueCategory::Statement, source,
                  storage(id, record.type, source), initializer, true);
  if (global) {
    operation = buildBlock(unit, ValueCategory::Statement, source, {operation});
    record.initializer = operation;
  }
  complete(id, record);
  return operation;
}

const DeclarationIdentity& SemanticUnitBuilder::getDeclarationIdentity(
    DeclarationId id) const {
  auto& p = active();
  auto index = p.declarations_.position(id);
  if (p.declarations_.records_[index]) {
    return *p.declarations_.records_[index];
  }
  return reservedDeclarationIdentities_[index];
}

DeclarationIdentity& SemanticUnitBuilder::getDeclarationIdentity(
    DeclarationId id) {
  auto& p = active();
  auto index = p.declarations_.position(id);
  if (p.declarations_.records_[index]) {
    return *p.declarations_.records_[index];
  }
  return reservedDeclarationIdentities_[index];
}

std::unique_ptr<DeclarationRecord> SemanticUnitBuilder::getDeclaration(
    DeclarationId id) const {
  require(state(id) == RecordState::Complete,
          "Semantic declaration is incomplete");
  return active().declarations().get(id).clone();
}

DeclarationId SemanticUnitBuilder::findSpecialization(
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
    const auto& s =
        getDeclarationIdentity(p.declarations_.ids_[i]).specialization;
    if (s && *s == key) {
      return p.declarations_.ids_[i];
    }
  }
  return {};
}

DeclarationId SemanticUnitBuilder::reserveSpecialization(
    const Specialization& key, DeclarationId identity) {
  if (auto existing = findSpecialization(key)) {
    require(!identity || identity == existing,
            "Specialization already has another declaration identity");
    return existing;
  }
  auto id = identity ? reserveDeclaration(identity) : reserveDeclaration();
  getDeclarationIdentity(id).specialization = key;
  trackPersistentIdDependencies(id);
  resolvePersistentIds({true, active().declarations_.position(id)});
  return id;
}

DeclarationId SemanticUnitBuilder::reserveDeclaration(
    std::optional<semantic_analysis::PersistentDeclarationId> persistentId) {
  return reserveDeclaration(
      persistentId ? registry_->importPersistentIdentity(*persistentId)
                   : registry_->allocateDeclarationId());
}

DeclarationId SemanticUnitBuilder::reserveDeclaration(
    DeclarationId id,
    std::optional<semantic_analysis::PersistentDeclarationId> persistentId) {
  auto& p = active();
  require(bool(id), "Cannot reserve an absent declaration identity");
  registry_->reserveDeclarationId(id);
  if (p.declarations_.contains(id)) {
    if (persistentId) {
      bindPersistentId(id, *persistentId);
    }
    return id;
  }
  p.declarations_.records_.emplace_back();
  declarations_.push_back(RecordState::Reserved);
  reservedDeclarationIdentities_.emplace_back();
  declarationIdDependents_.emplace_back();
  p.declarations_.positions_.emplace(id, p.declarations_.records_.size() - 1);
  p.declarations_.ids_.push_back(id);
  if (persistentId) {
    bindPersistentId(id, *persistentId);
  }
  return id;
}

void SemanticUnitBuilder::complete(DeclarationId id,
                                   const DeclarationRecord& record) {
  auto& p = active();
  auto index = p.declarations_.position(id);
  require(declarations_[index] == RecordState::Reserved,
          ("Semantic record is not reserved: " + record.name).c_str());
  const auto& reserved = getDeclarationIdentity(id).specialization;
  require(!reserved || record.specialization == reserved,
          "Specialization completion changed its reserved identity");
  auto description = record.clone();
  description->persistentId.reset();
  const bool tracked = reserved.has_value();
  p.declarations_.records_[index] = std::move(description);
  declarations_[index] = RecordState::Complete;
  reservedDeclarationIdentities_[index] = {};
  if (!tracked) {
    trackPersistentIdDependencies(id);
  }
  resolvePersistentIds({true, index});
}

void SemanticUnitBuilder::fail(DeclarationId id) {
  markFailed(declarations_, active().declarations_.position(id));
}

RecordState SemanticUnitBuilder::state(DeclarationId id) const {
  return declarations_[active().declarations_.position(id)];
}

DeclarationId SemanticUnitBuilder::module(const std::string& name,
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
      return p.declarations_.ids_[i];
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

}  // namespace sun::semantic_analysis::program
