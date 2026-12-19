/** @file Assign persistent IDs during construction, then expose stored IDs. */
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/program_id.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/type.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
/** Implementation details for identity dependency tracking. */
namespace {
/** Recognize a local reference without changing publication's validation
 * timing. */
template <typename Id>
bool local(Id id, ProgramId program, size_t size) {
  return id && id.index() <= size && id == Id(program, id.index());
}

}  // namespace

void SemanticUnitBuilder::trackPersistentIdDependencies(TypeId id) {
  auto& p = active();
  const auto& type = p.types().get(id);
  PersistentIdTarget target{false, id.index() - 1};
  if (type.kind == TypeKind::Nominal) {
    if (p.declarations_.contains(type.declaration)) {
      declarationIdDependents_[active().declarations_.getDeclarationPosition(
                                   type.declaration)]
          .push_back(target);
    }
  } else {
    auto inputs = type.parameters;
    if (type.element) {
      inputs.push_back(type.element);
    }
    if (type.result) {
      inputs.push_back(type.result);
    }
    for (auto input : inputs) {
      if (local(input, p.programId_, types_.size())) {
        typeIdDependents_[input.index() - 1].push_back(target);
      }
    }
  }
}

void SemanticUnitBuilder::trackPersistentIdDependencies(DeclarationId id) {
  auto& p = active();
  const auto& declaration = getDeclarationIdentity(id);
  if (!declaration.specialization) {
    return;
  }
  const auto& s = *declaration.specialization;
  PersistentIdTarget target{true,
                            active().declarations_.getDeclarationPosition(id)};
  for (auto input : {s.origin, s.enclosing}) {
    if (p.declarations_.contains(input)) {
      declarationIdDependents_[active().declarations_.getDeclarationPosition(
                                   input)]
          .push_back(target);
    }
  }
  auto arguments = s.arguments;
  if (s.variadic) {
    arguments.insert(arguments.end(), s.variadic->begin(), s.variadic->end());
  }
  for (auto input : arguments) {
    if (local(input, p.programId_, types_.size())) {
      typeIdDependents_[input.index() - 1].push_back(target);
    }
  }
}

std::optional<semantic_analysis::PersistentTypeId>
SemanticUnitBuilder::readyPersistentId(TypeId id) const {
  const auto& p = active();
  if (state(id) != RecordState::Complete) {
    return {};
  }
  const auto& t = p.types().get(id);
  /** Structural identity constructors shared with artifact serialization. */
  using Id = semantic_analysis::PersistentTypeId;
  const auto input = [&](TypeId child) -> std::optional<Id> {
    if (!local(child, p.programId_, types_.size()) ||
        state(child) != RecordState::Complete) {
      return {};
    }
    return p.types().get(child).persistentId;
  };
  switch (t.kind) {
    case TypeKind::Void:
      return Id::primitive("void");
    case TypeKind::Bool:
      return Id::primitive("bool");
    case TypeKind::Char:
      return Id::primitive("char");
    case TypeKind::Slice:
      return Id::primitive("slice");
    case TypeKind::NullPointer:
      return Id::primitive("null");
    case TypeKind::Integer:
      if (t.bitWidth != 8 && t.bitWidth != 16 && t.bitWidth != 32 &&
          t.bitWidth != 64) {
        return {};
      }
      return Id::primitive(std::string(t.isSigned ? "i" : "u") +
                           std::to_string(t.bitWidth));
    case TypeKind::Float:
      if (t.bitWidth != 32 && t.bitWidth != 64) {
        return {};
      }
      return Id::primitive("f" + std::to_string(t.bitWidth));
    case TypeKind::Nominal:
      if (p.declarations_.contains(t.declaration)) {
        const auto& key = registry_->getPersistentId(t.declaration);
        if (key) {
          return Id::nominal(*key);
        }
      }
      return {};
    case TypeKind::Reference:
    case TypeKind::Pointer:
    case TypeKind::StaticPointer:
    case TypeKind::Array: {
      auto element = input(t.element);
      if (!element) {
        return {};
      }
      if (t.kind == TypeKind::Reference) {
        return Id::reference(*element, t.isMutable);
      }
      if (t.kind == TypeKind::Array) {
        return Id::array(*element, t.dimensions);
      }
      return Id::pointer(*element, t.kind == TypeKind::StaticPointer);
    }
    case TypeKind::Function:
    case TypeKind::Lambda: {
      auto result = input(t.result);
      if (!result) {
        return {};
      }
      std::vector<Id> parameters;
      for (auto parameter : t.parameters) {
        auto value = input(parameter);
        if (!value) {
          return {};
        }
        parameters.push_back(*value);
      }
      return Id::function(*result, parameters, t.canThrow,
                          t.kind == TypeKind::Lambda, t.hasRefEnvironment,
                          t.requiresUnsafe, t.isCVariadic);
    }
    case TypeKind::Module:
    case TypeKind::TypeParameter:
      return {};
  }
  return {};
}

void SemanticUnitBuilder::registerIdentity(DeclarationId id) {
  const auto& p = active();
  const auto& d = getDeclarationIdentity(id);
  if (!d.specialization || registry_->hasDerivation(id)) {
    return;
  }
  const auto& s = *d.specialization;
  if (!p.declarations_.contains(s.origin) ||
      (s.enclosing && !p.declarations_.contains(s.enclosing))) {
    return;
  }
  std::vector<IdentityType> arguments;
  std::optional<std::vector<IdentityType>> variadic;
  if (s.variadic) {
    variadic.emplace();
  }
  for (auto [inputs, outputs] : {std::pair{&s.arguments, &arguments},
                                 std::pair{s.variadic ? &*s.variadic : nullptr,
                                           variadic ? &*variadic : nullptr}}) {
    if (!inputs) {
      continue;
    }
    for (auto input : *inputs) {
      if (!local(input, p.programId_, types_.size()) ||
          state(input) != RecordState::Complete) {
        return;
      }
      const auto& type = p.types().get(input);
      IdentityType recipe;
      if (type.kind == TypeKind::Nominal) {
        recipe.kind = IdentityType::Kind::Nominal;
        recipe.declaration = type.declaration;
      } else {
        if (!type.persistentId) {
          return;
        }
        recipe.kind = IdentityType::Kind::Exact;
        recipe.exact = type.persistentId;
      }
      outputs->push_back(std::move(recipe));
    }
  }
  auto canonical = registry_->registerSpecialization(
      id, s.origin, s.enclosing, std::move(arguments), std::move(variadic));
  if (canonical != id) {
    support::logAndThrowError(
        "Specialization already has another declaration identity");
  }
}

void SemanticUnitBuilder::resolvePersistentIds(PersistentIdTarget target) {
  auto& p = active();
  std::vector<PersistentIdTarget> pending{target};
  bool initial = true;
  while (!pending.empty()) {
    auto [declaration, index] = pending.back();
    pending.pop_back();
    bool changed = false;
    if (declaration) {
      auto id = p.declarations_.ids_[index];
      registerIdentity(id);
      if (registry_->getPersistentId(id)) {
        changed = resolvedDeclarations_.insert(id).second;
      }
    } else {
      auto value = readyPersistentId(TypeId(p.programId_, index + 1));
      auto& stored = p.types_.records_[index].persistentId;
      if (value) {
        changed = !stored;
        stored = std::move(value);
      }
    }
    if (initial || changed) {
      const auto& dependents = declaration ? declarationIdDependents_[index]
                                           : typeIdDependents_[index];
      pending.insert(pending.end(), dependents.begin(), dependents.end());
    }
    initial = false;
  }
}

void SemanticUnitBuilder::bindPersistentId(
    DeclarationId id,
    const semantic_analysis::PersistentDeclarationId& persistentId) {
  auto& p = active();
  auto index = p.declarations_.getDeclarationPosition(id);
  if (getDeclarationIdentity(id).specialization) {
    support::logAndThrowError(
        "Specialization persistent IDs are assigned from their inputs");
  }
  registry_->bindPersistentId(id, persistentId);
  resolvePersistentIds({true, index});
}

semantic_analysis::PersistentTypeId SemanticUnitBuilder::persistentId(
    TypeId id) const {
  return active().persistentId(id);
}

semantic_analysis::PersistentDeclarationId SemanticUnitBuilder::persistentId(
    DeclarationId id) const {
  getDeclarationIdentity(id);
  return registry_->requirePersistentId(id);
}

}  // namespace sun::semantic_analysis::program
