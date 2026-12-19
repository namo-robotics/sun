#include "semantic_analysis/persistent_id.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ast/ast_children.h"
#include "ast/class_definition_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/match_expr_ast.h"
#include "ast/moon_scope_ast.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/type_registry.h"
#include "support/content_hash.h"
#include "support/error.h"
#include "types/array_type.h"
#include "types/function_type.h"
#include "types/lambda_type.h"
#include "types/nominal_type.h"
#include "types/pointer_types.h"
#include "types/reference_type.h"
#include "types/type.h"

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
                                              DeclarationRegistry& table,
                                              const std::string& artifactHash) {
  std::set<DeclarationId> seen;
  std::vector<DeclarationId> derivedSyntax;
  uint64_t ordinal = 1;  // The bundle scope occupies the first ordinal.
  auto assign = [&](DeclarationId id) {
    if (!id || !seen.insert(id).second) {
      return;
    }
    const auto& record = table.getDeclarationRecord(id);
    if (table.getSourceDeclaration(id).specialization ||
        table.getSourceDeclaration(id).origin) {
      derivedSyntax.push_back(id);
      return;
    }
    ++ordinal;
    if (table.getPersistentId(id)) {
      return;
    }
    table.bindSourceIdentity(id, artifactHash, ordinal);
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
    } else if (table.getDeclarationId(node)) {
      identity(table.getDeclarationIdentity(node));
    }
    if (auto* cls = dynamic_cast<const sun::ast::ClassDefinitionAST*>(&node)) {
      for (const auto& field : cls->getFields()) {
        identity(table.getDeclarationIdentity(field.declaration));
      }
    }
    if (auto* iface =
            dynamic_cast<const sun::ast::InterfaceDefinitionAST*>(&node)) {
      for (const auto& field : iface->getFields()) {
        identity(table.getDeclarationIdentity(field.declaration));
      }
    }
    if (auto* enumeration =
            dynamic_cast<const sun::ast::EnumDefinitionAST*>(&node)) {
      for (const auto& variant : enumeration->getVariants()) {
        identity(table.getDeclarationIdentity(variant.declaration));
      }
    }
    if (auto* match = dynamic_cast<const sun::ast::MatchExprAST*>(&node)) {
      for (const auto& arm : match->getArms()) {
        for (const auto& binding : arm.bindings) {
          identity(table.getDeclarationIdentity(binding.declaration));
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

/** Convert frontend types to owned recipes without retaining frontend objects.
 */
namespace {
/** Describe identity inputs without retaining frontend types.
 * For example, a reference to Person records Person's declaration handle.
 * @param type Frontend type, or null for an unresolved argument.
 * @param table Session owning nominal declarations.
 * @return Owned recipe, unresolved for absent, abstract or foreign types.
 */
IdentityType identityType(const Type* type, const DeclarationRegistry& table) {
  IdentityType result;
  using Kind = IdentityType::Kind;
  if (!type) {
    return result;
  }
  if (type->isPrimitive() || type->isSlice() || type->isNullPointer()) {
    result.kind = Kind::Exact;
    result.exact =
        PersistentTypeId::primitive(type->isSlice()         ? "slice"
                                    : type->isNullPointer() ? "null"
                                                            : type->toString());
  } else if (type->isClass() || type->isEnum() || type->isInterface()) {
    const auto& nominal = static_cast<const NominalType&>(*type);
    if (!nominal.belongsTo(table)) {
      return result;
    }
    result.kind = Kind::Nominal;
    result.declaration = nominal.getDeclarationId();
  } else if (type->isReference()) {
    const auto& value = static_cast<const ReferenceType&>(*type);
    result.kind = Kind::Reference;
    result.isMutable = value.isMutable();
    result.children.push_back(
        identityType(value.getReferencedType().get(), table));
  } else if (type->isRawPointer()) {
    result.kind = Kind::Pointer;
    result.children.push_back(identityType(
        static_cast<const RawPointerType&>(*type).getPointeeType().get(),
        table));
  } else if (type->isStaticPointer()) {
    result.kind = Kind::StaticPointer;
    result.children.push_back(identityType(
        static_cast<const StaticPointerType&>(*type).getPointeeType().get(),
        table));
  } else if (type->isArray()) {
    const auto& value = static_cast<const ArrayType&>(*type);
    result.kind = Kind::Array;
    result.dimensions.assign(value.getDimensions().begin(),
                             value.getDimensions().end());
    result.children.push_back(
        identityType(value.getElementType().get(), table));
  } else {
    /** Capture callable flags and ordered result and parameter identities. */
    const auto callable = [&](const auto& value) {
      result.kind = Kind::Function;
      result.canThrow = value.canThrow();
      result.requiresUnsafe = value.requiresUnsafe();
      result.children.push_back(
          identityType(value.getReturnType().get(), table));
      for (const auto& param : value.getParamTypes()) {
        result.children.push_back(identityType(param.get(), table));
      }
    };
    if (type->isFunction()) {
      callable(static_cast<const FunctionType&>(*type));
    }
    if (type->isLambda()) {
      const auto& value = static_cast<const LambdaType&>(*type);
      callable(value);
      result.isLambda = true;
      result.hasRefEnvironment = value.hasRefCaptures();
    }
  }
  return result;
}
}  // namespace

DeclarationId DeclarationRegistry::initializePersistentId(DeclarationId id) {
  const auto& candidate = getDeclarationRecord(id);
  const auto& candidateSource = getSourceDeclaration(id);
  DeclarationId canonical = id;
  if (getSourceDeclaration(id).specialization) {
    const auto& instance = *getSourceDeclaration(id).specialization;
    std::vector<IdentityType> arguments;
    std::optional<std::vector<IdentityType>> variadic;
    for (const auto& type : instance.arguments) {
      arguments.push_back(identityType(type.get(), *this));
    }
    if (instance.variadic) {
      variadic.emplace();
      for (const auto& type : *instance.variadic) {
        variadic->push_back(identityType(type.get(), *this));
      }
    }
    canonical =
        registerSpecialization(id, instance.source, instance.enclosing,
                               std::move(arguments), std::move(variadic));
  } else if (candidateSource.origin && candidate.owner) {
    if (candidateSource.generatedRole.empty() &&
        getSourceKind(id) != getSourceKind(candidateSource.origin)) {
      logAndThrowError(
          "Generated persistent declaration requires an explicit role");
    }
    canonical = registerGeneratedDeclaration(
        id, candidateSource.origin, candidate.owner,
        candidateSource.generatedRole, candidateSource.generatedSlot);
  }
  if (canonical != id) {
    auto& source = entries_[getDeclarationPosition(canonical)].declaration;
    if (!source) {
      const auto key = getPersistentId(canonical);
      source = candidate.clone();
      source->persistentId = key;
      entries_[getDeclarationPosition(canonical)].reservedPersistentId.reset();
    }
    auto& imported = *source;
    if (imported.getKind() != candidate.getKind() ||
        imported.name != candidate.name || imported.owner != candidate.owner ||
        imported.module != candidate.module) {
      logAndThrowError(
          "Generated declaration conflicts with its imported persistent ID");
    }
    sourceDeclarations_[canonical].specialization =
        getSourceDeclaration(id).specialization;
    sourceDeclarations_[canonical].kind = getSourceDeclaration(id).kind;
    sourceDeclarations_[canonical].origin = candidateSource.origin;
    sourceDeclarations_[canonical].generatedRole =
        candidateSource.generatedRole;
    sourceDeclarations_[canonical].generatedSlot =
        candidateSource.generatedSlot;
    sourceDeclarations_.erase(id);
    declarationIdToEntryIndex_.erase(id);
    ids_.pop_back();
    entries_.pop_back();
  }
  return canonical;
}

PersistentDeclarationId PersistentDeclarationId::fromDeclaration(
    DeclarationId id, const DeclarationRegistry& table) {
  table.getDeclarationRecord(id);
  return table.requirePersistentId(id);
}

PersistentTypeId PersistentTypeId::fromType(const Type& type,
                                            const DeclarationRegistry& table) {
  auto key = table.resolveTypeIdentity(identityType(&type, table));
  if (!key) {
    logAndThrowError(
        "Persistent identity requires a concrete type from this analysis "
        "session");
  }
  return *key;
}

PersistentDeclarationId PersistentDeclarationId::fromString(
    const std::string& value) {
  if (value.empty()) {
    logAndThrowError("Persistent declaration identity is not assigned");
  }
  return PersistentDeclarationId(value);
}

PersistentDeclarationId PersistentDeclarationId::fromOptionalString(
    const std::string& value) {
  return value.empty() ? PersistentDeclarationId{} : fromString(value);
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
    bool isLambda, bool hasRefEnvironment, bool requiresUnsafe,
    bool isCVariadic) {
  if (hasRefEnvironment && !isLambda) {
    logAndThrowError("Only lambda types can carry a reference environment");
  }
  if (isCVariadic) {
    return PersistentTypeId(
        tuple('F', {result.encoding(), types(parameters), integer(canThrow),
                    integer(isLambda), integer(hasRefEnvironment),
                    integer(requiresUnsafe), integer(true)}));
  }
  return PersistentTypeId(
      tuple('F', {result.encoding(), types(parameters), integer(canThrow),
                  integer(isLambda), integer(hasRefEnvironment),
                  integer(requiresUnsafe)}));
}

}  // namespace sun::semantic_analysis
