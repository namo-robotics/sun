#include "semantic_analysis/persistent_id.h"

#include <algorithm>
#include <set>

#include "ast.h"
#include "ast/ast_children.h"
#include "semantic_analysis/type_registry.h"
#include "support/content_hash.h"
#include "support/error.h"
#include "types/types.h"

using sun::ast::ExprAST;
using sun::support::logAndThrowError;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
using sun::types::ArrayType;
using sun::types::FunctionType;
using sun::types::LambdaType;
using sun::types::NominalType;
using sun::types::RawPointerType;
using sun::types::ReferenceType;
using sun::types::StaticPointerType;
using sun::types::Type;
using sun::types::TypePtr;

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/** Encode integers in a fixed width and byte order on every host. */
std::string integer(uint64_t value) {
  std::string result(8, '\0');
  for (int i = 7; i >= 0; --i) {
    result[i] = static_cast<char>(value & 255);
    value >>= 8;
  }
  return result;
}

/** Encode a tagged tuple with a count and a length for every field. */
std::string tuple(char tag, const std::vector<std::string>& fields) {
  std::string result(1, tag);
  result += integer(fields.size());
  for (const auto& field : fields) {
    result += integer(field.size());
    result += field;
  }
  return result;
}

/** Hash framed derivation inputs without retaining nested keys in the result.
 */
std::string derivedKey(char tag, const std::vector<std::string>& fields) {
  return "$" + sun::support::blake3Hex(tuple(tag, fields));
}

/** Encode type arguments in their declared order. */
std::string types(const std::vector<PersistentTypeId>& arguments) {
  std::vector<std::string> fields;
  for (const auto& arg : arguments) {
    fields.push_back(arg.encoding());
  }
  return tuple('L', fields);
}

/** Reject attempts to emit or derive an identity before its origin exists. */
const std::string& require(const PersistentDeclarationId& key) {
  if (key.empty()) {
    logAndThrowError("Persistent declaration identity is not assigned");
  }
  return key.encoding();
}

}  // namespace

void PersistentDeclarationId::assignOriginals(const ExprAST& root,
                                              DeclarationTable& table,
                                              const std::string& artifactHash) {
  std::set<DeclarationId> seen;
  std::vector<DeclarationId> derivedSyntax;
  uint64_t ordinal = 1;  // The bundle scope occupies the first ordinal.
  auto assign = [&](DeclarationId id) {
    if (!id || !seen.insert(id).second) {
      return;
    }
    const auto& record = table.get(id);
    if (record.specialization || record.origin) {
      derivedSyntax.push_back(id);
      return;
    }
    auto key = original(artifactHash, ++ordinal);
    if (record.persistentId) {
      return;
    }
    table.bindPersistentId(id, key, artifactHash);
  };
  auto identity = [&](const DeclarationIdentity& value) {
    assign(value.id);
    for (auto id : value.typeParameters) {
      assign(id);
    }
    for (auto id : value.lifetimeParameters) {
      assign(id);
    }
    for (auto id : value.parameters) {
      assign(id);
    }
  };
  auto walk = [&](auto&& self, const ExprAST& node) -> void {
    if (auto* moon = dynamic_cast<const sun::ast::MoonScopeAST*>(&node)) {
      if (!moon->isOwnBundle()) {
        return;
      }
    } else if (node.getDeclarationId()) {
      identity(node.declarationIdentity());
    }
    if (auto* cls = dynamic_cast<const sun::ast::ClassDefinitionAST*>(&node)) {
      for (const auto& field : cls->getFields()) {
        identity(field.declaration);
      }
    }
    if (auto* iface =
            dynamic_cast<const sun::ast::InterfaceDefinitionAST*>(&node)) {
      for (const auto& field : iface->getFields()) {
        identity(field.declaration);
      }
    }
    if (auto* enumeration =
            dynamic_cast<const sun::ast::EnumDefinitionAST*>(&node)) {
      for (const auto& variant : enumeration->getVariants()) {
        identity(variant.declaration);
      }
    }
    if (auto* match = dynamic_cast<const sun::ast::MatchExprAST*>(&node)) {
      for (const auto& arm : match->getArms()) {
        for (const auto& binding : arm.bindings) {
          identity(binding.declaration);
        }
      }
    }

    std::vector<const ExprAST*> children;
    sun::ast::forEachChild(
        node, [&](const ExprAST& child) { children.push_back(&child); });
    std::stable_sort(children.begin(), children.end(),
                     [](const auto* a, const auto* b) {
                       const auto& first = a->getLocation();
                       const auto& second = b->getLocation();
                       return std::tie(first.filePath, first.offset) <
                              std::tie(second.filePath, second.offset);
                     });
    for (const auto* child : children) {
      self(self, *child);
    }
  };
  walk(walk, root);
  // Cloned interface defaults are exported syntax too. Retain their derived
  // keys in the bundle's declaration graph after all source keys exist.
  for (auto id : derivedSyntax) {
    table.bindPersistentId(id, fromDeclaration(id, table), artifactHash);
  }
}

/** Helpers for early assignment in the existing declaration table. */
namespace {
/** Collect nominal identity inputs without expanding nominal fields or bodies.
 */
bool typeIdentityInputs(const TypePtr& type, const DeclarationTable& table,
                        std::vector<DeclarationId>& inputs) {
  if (!type) {
    return false;
  }
  if (type->isPrimitive() || type->isSlice() || type->isNullPointer()) {
    return true;
  }
  if (type->isClass() || type->isEnum() || type->isInterface()) {
    const auto& nominal = static_cast<const NominalType&>(*type);
    if (!nominal.belongsTo(table)) {
      return false;
    }
    inputs.push_back(nominal.getDeclarationId());
    return true;
  }
  if (type->isReference()) {
    return typeIdentityInputs(
        static_cast<const ReferenceType&>(*type).getReferencedType(), table,
        inputs);
  }
  if (type->isRawPointer()) {
    return typeIdentityInputs(
        static_cast<const RawPointerType&>(*type).getPointeeType(), table,
        inputs);
  }
  if (type->isStaticPointer()) {
    return typeIdentityInputs(
        static_cast<const StaticPointerType&>(*type).getPointeeType(), table,
        inputs);
  }
  if (type->isArray()) {
    return typeIdentityInputs(
        static_cast<const ArrayType&>(*type).getElementType(), table, inputs);
  }
  const auto callable = [&](const auto& value) {
    bool ready = typeIdentityInputs(value.getReturnType(), table, inputs);
    for (const auto& parameter : value.getParamTypes()) {
      ready = typeIdentityInputs(parameter, table, inputs) && ready;
    }
    return ready;
  };
  if (type->isFunction()) {
    return callable(static_cast<const FunctionType&>(*type));
  }
  if (type->isLambda()) {
    return callable(static_cast<const LambdaType&>(*type));
  }
  return false;
}

/** Find declaration inputs for specializations and generated members. */
bool declarationIdentityInputs(const DeclarationRecord& record,
                               const DeclarationTable& table,
                               std::vector<DeclarationId>& inputs) {
  if (record.specialization) {
    const auto& instance = *record.specialization;
    inputs.push_back(instance.source);
    if (instance.enclosing) {
      inputs.push_back(instance.enclosing);
    }
    bool ready = true;
    for (const auto& type : instance.arguments) {
      ready = typeIdentityInputs(type, table, inputs) && ready;
    }
    if (instance.variadic) {
      for (const auto& type : *instance.variadic) {
        ready = typeIdentityInputs(type, table, inputs) && ready;
      }
    }
    return ready;
  }
  if (record.origin && record.owner) {
    inputs = {record.origin, record.owner};
    return true;
  }
  return false;
}

/** Derive an ID once every declaration and concrete argument has an identity.
 */
std::optional<PersistentDeclarationId> derivePersistentId(
    DeclarationId id, const DeclarationTable& table) {
  const auto& record = table.get(id);
  std::vector<DeclarationId> inputs;
  if (!declarationIdentityInputs(record, table, inputs)) {
    return {};
  }
  for (auto input : inputs) {
    if (!table.get(input).persistentId) {
      return {};
    }
  }
  if (record.specialization) {
    const auto& instance = *record.specialization;
    auto origin =
        PersistentDeclarationId::fromDeclaration(instance.source, table);
    if (instance.enclosing) {
      origin = PersistentDeclarationId::inInstance(
          origin,
          PersistentDeclarationId::fromDeclaration(instance.enclosing, table));
    }
    std::vector<PersistentTypeId> arguments;
    for (const auto& type : instance.arguments) {
      if (!type) {
        logAndThrowError(
            "Persistent specialization has an unresolved argument");
      }
      arguments.push_back(PersistentTypeId::fromType(*type, table));
    }
    std::optional<std::vector<PersistentTypeId>> variadic;
    if (instance.variadic) {
      variadic.emplace();
      for (const auto& type : *instance.variadic) {
        if (!type) {
          logAndThrowError(
              "Persistent specialization has an unresolved pack element");
        }
        variadic->push_back(PersistentTypeId::fromType(*type, table));
      }
    }
    return PersistentDeclarationId::specialization(origin, arguments, variadic);
  }
  if (record.origin && record.owner) {
    auto origin =
        PersistentDeclarationId::fromDeclaration(record.origin, table);
    auto owner = PersistentDeclarationId::fromDeclaration(record.owner, table);
    auto member = PersistentDeclarationId::inInstance(origin, owner);
    if (!record.generatedRole.empty()) {
      return PersistentDeclarationId::generated(member, record.generatedRole,
                                                record.generatedSlot);
    }
    if (record.kind != table.get(record.origin).kind) {
      logAndThrowError(
          "Generated persistent declaration requires an explicit role");
    }
    return member;
  }
  return {};
}
}  // namespace

DeclarationId DeclarationTable::initializePersistentId(DeclarationId id) {
  auto persistentId = derivePersistentId(id, *this);
  if (persistentId) {
    if (auto existing = findPersistentId(*persistentId)) {
      const auto& candidate = get(id);
      auto& imported = records_[existing.index() - 1];
      if (imported.kind != candidate.kind || imported.name != candidate.name ||
          imported.owner != candidate.owner ||
          imported.module != candidate.module) {
        logAndThrowError(
            "Generated declaration conflicts with its imported persistent ID");
      }
      // Imported records already own the identity. Attach the regenerated
      // declaration's derivation before exposing any new local ID.
      imported.specialization = candidate.specialization;
      imported.origin = candidate.origin;
      imported.generatedRole = candidate.generatedRole;
      imported.generatedSlot = candidate.generatedSlot;
      records_.pop_back();
      persistentIdDependents_.pop_back();
      return existing;
    }
  }
  std::vector<DeclarationId> inputs;
  declarationIdentityInputs(get(id), *this, inputs);
  for (auto input : inputs) {
    get(input);
    persistentIdDependents_[input.index() - 1].push_back(id);
  }
  if (persistentId) {
    bindPersistentId(id, *persistentId);
  }
  return id;
}

void DeclarationTable::validatePersistentIdBinding(
    DeclarationId id, const PersistentDeclarationId& persistentId) const {
  const auto& record = get(id);
  if (!record.specialization && !record.origin) {
    return;
  }
  auto expected = derivePersistentId(id, *this);
  if (!expected || *expected != persistentId) {
    logAndThrowError(
        "Derived persistent ID must be assigned from its resolved inputs");
  }
}

void DeclarationTable::propagatePersistentId(DeclarationId id) {
  std::vector<DeclarationId> pending{id};
  while (!pending.empty()) {
    auto ready = pending.back();
    pending.pop_back();
    for (auto dependent : persistentIdDependents_[ready.index() - 1]) {
      auto& record = records_[dependent.index() - 1];
      if (record.persistentId) {
        continue;
      }
      if (auto persistentId = derivePersistentId(dependent, *this)) {
        auto existing = findPersistentId(*persistentId);
        if (existing && existing != dependent) {
          logAndThrowError(
              "Persistent ID already belongs to another declaration");
        }
        persistentDeclarations_.emplace(*persistentId, dependent);
        record.persistentId = std::move(persistentId);
        pending.push_back(dependent);
      }
    }
  }
}

PersistentDeclarationId PersistentDeclarationId::fromDeclaration(
    DeclarationId id, const DeclarationTable& table) {
  const auto& record = table.get(id);
  if (!record.persistentId) {
    logAndThrowError("Declaration has no persistent ID: " + record.name);
  }
  return *record.persistentId;
}

PersistentTypeId PersistentTypeId::fromType(const Type& type,
                                            const DeclarationTable& table) {
  if (type.isPrimitive()) {
    return primitive(type.toString());
  }
  auto encode = [&](const TypePtr& value) {
    if (!value) {
      logAndThrowError("Cannot export an unresolved type identity");
    }
    return fromType(*value, table);
  };
  auto parameters = [&](const auto& callable) {
    std::vector<PersistentTypeId> result;
    for (const auto& param : callable.getParamTypes()) {
      result.push_back(encode(param));
    }
    return result;
  };
  switch (type.getKind()) {
    case Type::Kind::Slice:
      return primitive("slice");
    case Type::Kind::NullPointer:
      return primitive("null");
    case Type::Kind::Class:
    case Type::Kind::Interface:
    case Type::Kind::Enum: {
      const auto& value = static_cast<const NominalType&>(type);
      if (!value.belongsTo(table)) {
        logAndThrowError(
            "Persistent type identity belongs to another analysis session");
      }
      return nominal(PersistentDeclarationId::fromDeclaration(
          value.getDeclarationId(), table));
    }
    case Type::Kind::Reference: {
      const auto& value = static_cast<const ReferenceType&>(type);
      return reference(encode(value.getReferencedType()), value.isMutable());
    }
    case Type::Kind::RawPointer:
      return pointer(
          encode(static_cast<const RawPointerType&>(type).getPointeeType()),
          false);
    case Type::Kind::StaticPointer:
      return pointer(
          encode(static_cast<const StaticPointerType&>(type).getPointeeType()),
          true);
    case Type::Kind::Array: {
      const auto& value = static_cast<const ArrayType&>(type);
      return array(
          encode(value.getElementType()),
          {value.getDimensions().begin(), value.getDimensions().end()});
    }
    case Type::Kind::Function: {
      const auto& value = static_cast<const FunctionType&>(type);
      return function(encode(value.getReturnType()), parameters(value),
                      value.canThrow(), false, false, value.requiresUnsafe());
    }
    case Type::Kind::Lambda: {
      const auto& value = static_cast<const LambdaType&>(type);
      return function(encode(value.getReturnType()), parameters(value),
                      value.canThrow(), true, value.hasRefCaptures(),
                      value.requiresUnsafe());
    }
    default:
      logAndThrowError("Persistent identity requires a concrete value type");
  }
}

PersistentDeclarationId PersistentDeclarationId::fromString(
    const std::string& value) {
  if (value.empty()) {
    logAndThrowError("Persistent declaration identity is not assigned");
  }
  return PersistentDeclarationId(value);
}

PersistentDeclarationId PersistentDeclarationId::original(
    const std::string& bundleHash, uint64_t declarationNumber) {
  if (bundleHash.size() != 64 ||
      !std::all_of(bundleHash.begin(), bundleHash.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
      })) {
    logAndThrowError("Bundle identity must be a full lowercase BLAKE3 digest");
  }
  if (!declarationNumber) {
    logAndThrowError("Bundle declaration number is unassigned");
  }
  return PersistentDeclarationId("$" + bundleHash + "$_" +
                                 std::to_string(declarationNumber));
}

PersistentDeclarationId PersistentDeclarationId::specialization(
    const PersistentDeclarationId& origin,
    const std::vector<PersistentTypeId>& arguments,
    const std::optional<std::vector<PersistentTypeId>>& variadicArguments) {
  return PersistentDeclarationId(derivedKey(
      'S', {require(origin), types(arguments),
            variadicArguments ? types(*variadicArguments) : tuple('V', {})}));
}

PersistentDeclarationId PersistentDeclarationId::inInstance(
    const PersistentDeclarationId& origin,
    const PersistentDeclarationId& instance) {
  return PersistentDeclarationId(
      derivedKey('I', {require(origin), require(instance)}));
}

PersistentDeclarationId PersistentDeclarationId::generated(
    const PersistentDeclarationId& origin, const std::string& role,
    uint64_t slot) {
  if (role.empty()) {
    logAndThrowError("Generated declaration role must not be empty");
  }
  return PersistentDeclarationId(
      derivedKey('G', {require(origin), role, integer(slot)}));
}

std::string PersistentDeclarationId::symbol(const std::string& role) const {
  if (role.empty()) {
    logAndThrowError("Symbol emission role must not be empty");
  }
  return "_SUN2_" +
         sun::support::blake3Hex(tuple('E', {"SUN2", require(*this), role}));
}

PersistentTypeId PersistentTypeId::primitive(const std::string& name) {
  static const std::set<std::string> names = {
      "void", "bool", "i8",  "i16", "i32",  "i64",   "u8",  "u16",
      "u32",  "u64",  "f32", "f64", "char", "slice", "null"};
  if (!names.count(name)) {
    logAndThrowError("Unknown primitive in persistent type identity: " + name);
  }
  return PersistentTypeId(tuple('P', {name}));
}

PersistentTypeId PersistentTypeId::nominal(
    const PersistentDeclarationId& declaration) {
  return PersistentTypeId(tuple('N', {require(declaration)}));
}

PersistentTypeId PersistentTypeId::reference(const PersistentTypeId& value,
                                             bool isMutable) {
  return PersistentTypeId(tuple('R', {value.encoding(), integer(isMutable)}));
}

PersistentTypeId PersistentTypeId::pointer(const PersistentTypeId& value,
                                           bool isStatic) {
  return PersistentTypeId(tuple('Q', {value.encoding(), integer(isStatic)}));
}

PersistentTypeId PersistentTypeId::array(
    const PersistentTypeId& element, const std::vector<uint64_t>& dimensions) {
  std::vector<std::string> fields{element.encoding()};
  for (auto dimension : dimensions) {
    fields.push_back(integer(dimension));
  }
  return PersistentTypeId(tuple('A', fields));
}

PersistentTypeId PersistentTypeId::function(
    const PersistentTypeId& result,
    const std::vector<PersistentTypeId>& parameters, bool canThrow,
    bool isLambda, bool hasRefEnvironment, bool requiresUnsafe) {
  if (hasRefEnvironment && !isLambda) {
    logAndThrowError("Only lambda types can carry a reference environment");
  }
  return PersistentTypeId(
      tuple('F', {result.encoding(), types(parameters), integer(canThrow),
                  integer(isLambda), integer(hasRefEnvironment),
                  integer(requiresUnsafe)}));
}

}  // namespace sun::semantic_analysis
