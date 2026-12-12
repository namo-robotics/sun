/** @file Assign persistent IDs during construction, then expose stored IDs. */
#include "semantic_analysis/program/semantic_program_builder.h"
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

/** Return an assigned identity without deriving or mutating any data. */
template <typename Id>
const Id& assigned(const std::optional<Id>& id) {
  if (!id) {
    support::logAndThrowError("Persistent ID is not assigned yet");
  }
  return *id;
}
}  // namespace

void SemanticProgramBuilder::trackPersistentIdDependencies(TypeId id) {
  auto& p = active();
  const auto& type = p.types().get(id);
  PersistentIdTarget target{false, id.index() - 1};
  if (type.kind == TypeKind::Nominal) {
    if (local(type.declaration, p.programId_, declarations_.size())) {
      declarationIdDependents_[type.declaration.index() - 1].push_back(target);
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

void SemanticProgramBuilder::trackPersistentIdDependencies(DeclarationId id) {
  auto& p = active();
  const auto& declaration = getDeclarationIdentity(id);
  if (!declaration.specialization) {
    return;
  }
  const auto& s = *declaration.specialization;
  PersistentIdTarget target{true, id.index() - 1};
  for (auto input : {s.origin, s.enclosing}) {
    if (local(input, p.programId_, declarations_.size())) {
      declarationIdDependents_[input.index() - 1].push_back(target);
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
SemanticProgramBuilder::readyPersistentId(TypeId id) const {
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
      if (local(t.declaration, p.programId_, declarations_.size())) {
        const auto& declaration = getDeclarationIdentity(t.declaration);
        if (declaration.persistentId) {
          return Id::nominal(*declaration.persistentId);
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
                          t.requiresUnsafe);
    }
    case TypeKind::Module:
    case TypeKind::TypeParameter:
      return {};
  }
  return {};
}

std::optional<semantic_analysis::PersistentDeclarationId>
SemanticProgramBuilder::readyPersistentId(DeclarationId id) const {
  const auto& p = active();
  const auto& d = getDeclarationIdentity(id);
  if (!d.specialization) {
    return d.persistentId;
  }
  const auto& s = *d.specialization;
  if (!local(s.origin, p.programId_, declarations_.size())) {
    return {};
  }
  auto origin = getDeclarationIdentity(s.origin).persistentId;
  if (!origin) {
    return {};
  }
  if (s.enclosing) {
    if (!local(s.enclosing, p.programId_, declarations_.size())) {
      return {};
    }
    auto enclosing = getDeclarationIdentity(s.enclosing).persistentId;
    if (!enclosing) {
      return {};
    }
    origin = semantic_analysis::PersistentDeclarationId::inInstance(*origin,
                                                                    *enclosing);
  }
  std::vector<semantic_analysis::PersistentTypeId> arguments;
  std::optional<std::vector<semantic_analysis::PersistentTypeId>> variadic;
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
      if (!local(input, p.programId_, types_.size())) {
        return {};
      }
      auto value = p.types().get(input).persistentId;
      if (!value) {
        return {};
      }
      outputs->push_back(*value);
    }
  }
  return semantic_analysis::PersistentDeclarationId::specialization(
      *origin, arguments, variadic);
}

void SemanticProgramBuilder::resolvePersistentIds(PersistentIdTarget target) {
  auto& p = active();
  std::vector<PersistentIdTarget> pending{target};
  bool initial = true;
  while (!pending.empty()) {
    auto [declaration, index] = pending.back();
    pending.pop_back();
    bool changed = false;
    if (declaration) {
      auto value = readyPersistentId(DeclarationId(p.programId_, index + 1));
      auto& stored =
          getDeclarationIdentity(DeclarationId(p.programId_, index + 1))
              .persistentId;
      if (value) {
        if (stored && stored != value) {
          support::logAndThrowError(
              "Persistent declaration ID disagrees with its identity inputs");
        }
        changed = !stored;
        stored = std::move(value);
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

void SemanticProgramBuilder::bindPersistentId(
    DeclarationId id,
    const semantic_analysis::PersistentDeclarationId& persistentId) {
  auto& p = active();
  auto index = id.checkedIndex(p.programId_, declarations_.size());
  auto& stored = getDeclarationIdentity(id);
  if (persistentId.empty() ||
      (stored.persistentId && *stored.persistentId != persistentId)) {
    support::logAndThrowError(
        "Cannot bind an empty or conflicting persistent ID");
  }
  if (stored.specialization) {
    support::logAndThrowError(
        "Specialization persistent IDs are assigned from their inputs");
  }
  stored.persistentId = persistentId;
  resolvePersistentIds({true, index});
}

semantic_analysis::PersistentTypeId SemanticProgramBuilder::persistentId(
    TypeId id) const {
  return active().persistentId(id);
}

semantic_analysis::PersistentDeclarationId SemanticProgramBuilder::persistentId(
    DeclarationId id) const {
  return assigned(getDeclarationIdentity(id).persistentId);
}

const semantic_analysis::PersistentTypeId& SemanticProgram::persistentId(
    TypeId id) const {
  return assigned(types().get(id).persistentId);
}

const semantic_analysis::PersistentDeclarationId& SemanticProgram::persistentId(
    DeclarationId id) const {
  return assigned(declarations().get(id).persistentId);
}

}  // namespace sun::semantic_analysis::program
