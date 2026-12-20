/** @file Validates completed semantic storage before publication. */
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ast.pb.h"
#include "construction_checks.h"
#include "google/protobuf/message.h"
#include "intrinsics/intrinsic.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/declarations/callable_declaration_record.h"
#include "semantic_analysis/program/declarations/class_declaration_record.h"
#include "semantic_analysis/program/declarations/declaration_kind.h"
#include "semantic_analysis/program/declarations/declaration_record.h"
#include "semantic_analysis/program/declarations/definition_kind.h"
#include "semantic_analysis/program/declarations/enum_declaration_record.h"
#include "semantic_analysis/program/declarations/function_declaration_record.h"
#include "semantic_analysis/program/declarations/interface_declaration_record.h"
#include "semantic_analysis/program/declarations/lifetime_contract.h"
#include "semantic_analysis/program/declarations/lifetime_kind.h"
#include "semantic_analysis/program/declarations/lifetime_use.h"
#include "semantic_analysis/program/declarations/variable_declaration_record.h"
#include "semantic_analysis/program/declarations/variant_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/array_query_node.h"
#include "semantic_analysis/program/nodes/assign_node.h"
#include "semantic_analysis/program/nodes/block_node.h"
#include "semantic_analysis/program/nodes/branch_node.h"
#include "semantic_analysis/program/nodes/call_node.h"
#include "semantic_analysis/program/nodes/capture_mode.h"
#include "semantic_analysis/program/nodes/closure_node.h"
#include "semantic_analysis/program/nodes/compare_node.h"
#include "semantic_analysis/program/nodes/constant_node.h"
#include "semantic_analysis/program/nodes/construct_node.h"
#include "semantic_analysis/program/nodes/conversion_kind.h"
#include "semantic_analysis/program/nodes/convert_node.h"
#include "semantic_analysis/program/nodes/dereference_node.h"
#include "semantic_analysis/program/nodes/evaluate_node.h"
#include "semantic_analysis/program/nodes/field_node.h"
#include "semantic_analysis/program/nodes/floating_node.h"
#include "semantic_analysis/program/nodes/function_value_node.h"
#include "semantic_analysis/program/nodes/index_node.h"
#include "semantic_analysis/program/nodes/integer_binary_node.h"
#include "semantic_analysis/program/nodes/intrinsic_node.h"
#include "semantic_analysis/program/nodes/iterate_node.h"
#include "semantic_analysis/program/nodes/load_node.h"
#include "semantic_analysis/program/nodes/loop_exit_node.h"
#include "semantic_analysis/program/nodes/loop_node.h"
#include "semantic_analysis/program/nodes/match_node.h"
#include "semantic_analysis/program/nodes/materialize_node.h"
#include "semantic_analysis/program/nodes/pattern_kind.h"
#include "semantic_analysis/program/nodes/raw_memory_node.h"
#include "semantic_analysis/program/nodes/return_node.h"
#include "semantic_analysis/program/nodes/semantic_node_kind.h"
#include "semantic_analysis/program/nodes/static_pointer_query_node.h"
#include "semantic_analysis/program/nodes/storage_node.h"
#include "semantic_analysis/program/nodes/throw_node.h"
#include "semantic_analysis/program/nodes/try_node.h"
#include "semantic_analysis/program/nodes/type_query_node.h"
#include "semantic_analysis/program/nodes/type_test_node.h"
#include "semantic_analysis/program/nodes/unsafe_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"
#include "serialization/ast_deserializer.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
using builder_detail::require;

/** Local publication checks. */
namespace {
/** Check the selected type of one outer array element, retaining nested
 * dimensions. */
bool arraySlotType(const SemanticUnit& program, const TypeRecord& array,
                   TypeId slot) {
  if (array.dimensions.size() <= 1) {
    return slot == array.element;
  }
  const auto& nested = program.types().get(slot);
  return nested.kind == TypeKind::Array && nested.element == array.element &&
         nested.dimensions ==
             std::vector<uint64_t>(array.dimensions.begin() + 1,
                                   array.dimensions.end());
}

/** Recognize declarations which may be selected as callable targets. */
bool callable(DeclarationKind kind) {
  return kind == DeclarationKind::Function || kind == DeclarationKind::Lambda;
}

/** Check lifetime references without treating names as part of type identity.
 */
void validateLifetime(const SemanticUnit& p, const LifetimeContract& contract,
                      DeclarationId context) {
  const auto use = [&](const LifetimeUse& value) {
    require(bool(value.parameter) == (value.kind == LifetimeKind::Parameter),
            "Lifetime parameter and kind disagree");
    if (value.kind == LifetimeKind::Receiver) {
      auto scope = context;
      std::set<size_t> seen;
      while (scope &&
             p.declarations().get(scope).getKind() != DeclarationKind::Class &&
             p.declarations().get(scope).getKind() !=
                 DeclarationKind::Interface) {
        require(seen.insert(scope.index()).second,
                "Cyclic receiver lifetime scope");
        scope = p.declarations().get(scope).owner;
      }
      require(bool(scope), "Receiver lifetime requires an enclosing class");
    }
    if (value.parameter) {
      require(p.declarations().get(value.parameter).getKind() ==
                  DeclarationKind::LifetimeParameter,
              "Lifetime use does not select a lifetime parameter");
      const auto owner = p.declarations().get(value.parameter).owner;
      auto scope = context;
      std::set<size_t> visited;
      while (scope && scope != owner) {
        require(visited.insert(scope.index()).second,
                "Cyclic lifetime declaration scope");
        scope = p.declarations().get(scope).owner;
      }
      require(owner && scope == owner,
              "Lifetime parameter is outside its declaration scope");
    }
  };
  use(contract.lifetime);
  for (const auto& argument : contract.arguments) {
    use(argument);
  }
  require(contract.results.size() <= 1,
          "Lifetime contract has multiple results");
  for (const auto& parameter : contract.parameters) {
    validateLifetime(p, parameter, context);
  }
  for (const auto& result : contract.results) {
    validateLifetime(p, result, context);
  }
}

/** Check whether zero bits can initialize a value without creating a resource.
 * For example, an enum containing an integer array needs no runtime
 * initializer.
 * @param program Published type and declaration descriptions.
 * @param id Value representation to inspect.
 * @param active Types on the current inline-layout path, used to reject cycles.
 * @return Whether zero initialization has a complete resource-free layout.
 */
bool zeroInitializable(const SemanticUnit& program, TypeId id,
                       std::set<size_t>& active) {
  const auto& type = program.types().get(id);
  switch (type.kind) {
    case TypeKind::Bool:
    case TypeKind::Char:
    case TypeKind::Integer:
    case TypeKind::Float:
    case TypeKind::Pointer:
    case TypeKind::StaticPointer:
    case TypeKind::Function:
      return true;
    case TypeKind::Array:
    case TypeKind::Nominal:
      break;
    default:
      return false;
  }
  if (!active.insert(id.index()).second) {
    return false;
  }
  bool valid = false;
  if (type.kind == TypeKind::Array) {
    valid = !type.dimensions.empty() &&
            zeroInitializable(program, type.element, active);
  } else if (program.declarations().get(type.declaration).getKind() ==
             DeclarationKind::Class) {
    valid = std::all_of(
        nominalMembers(program, type).begin(),
        nominalMembers(program, type).end(), [&](auto member) {
          const auto& field = program.declarations().get(member);
          return field.getKind() == DeclarationKind::Function ||
                 (field.getKind() == DeclarationKind::Field &&
                  zeroInitializable(program, field.getType(), active));
        });
  } else if (program.declarations().get(type.declaration).getKind() ==
             DeclarationKind::Enum) {
    valid = std::all_of(
        nominalMembers(program, type).begin(),
        nominalMembers(program, type).end(), [&](auto member) {
          const auto& variant =
              program.declarations().get<VariantDeclarationRecord>(member);
          return std::all_of(variant.payloadTypes.begin(),
                             variant.payloadTypes.end(), [&](auto payload) {
                               return zeroInitializable(program, payload,
                                                        active);
                             });
        });
  }
  active.erase(id.index());
  return valid;
}

/** Validate exact constant bits and recursively check array shape and element
 * types. */
void validateConstantEvalResult(const SemanticUnit& p,
                                const ConstantEvalResult& result,
                                TypeId expected) {
  require(result.type == expected, "Constant value type mismatch");
  const auto& type = p.types().get(expected);
  if (result.kind == ConstantEvalResultKind::Array) {
    require(type.kind == TypeKind::Array && !type.dimensions.empty(),
            "Constant value requires a sized array");
    require(result.elements.size() == type.dimensions.front(),
            "Constant value array extent mismatch");
    for (const auto& element : result.elements) {
      if (type.dimensions.size() == 1) {
        validateConstantEvalResult(p, element, type.element);
      } else {
        const auto& nested = p.types().get(element.type);
        require(nested.kind == TypeKind::Array &&
                    nested.element == type.element &&
                    nested.dimensions ==
                        std::vector<uint64_t>(type.dimensions.begin() + 1,
                                              type.dimensions.end()),
                "Constant value nested array shape mismatch");
        validateConstantEvalResult(p, element, element.type);
      }
    }
    require(result.bits == 0 && result.text.empty(),
            "Array value has scalar data");
    return;
  }
  require(result.elements.empty(), "Scalar value has array elements");
  if (result.kind == ConstantEvalResultKind::Zero) {
    std::set<size_t> active;
    require(zeroInitializable(p, expected, active) && result.bits == 0 &&
                result.text.empty(),
            "Zero initialization requires a resource-free representation");
    return;
  }
  if (result.kind == ConstantEvalResultKind::NullPointer) {
    require(
        type.kind == TypeKind::NullPointer && result.bits == 0 &&
            result.text.empty(),
        "Null pointer constant must retain its null type and no address bits");
    return;
  }
  if (result.kind == ConstantEvalResultKind::String) {
    require(type.kind == TypeKind::StaticPointer &&
                p.types().get(type.element).kind == TypeKind::Integer &&
                p.types().get(type.element).bitWidth == 8 &&
                !p.types().get(type.element).isSigned,
            "String value requires a static byte pointer");
    require(result.bits == 0, "String value has numeric data");
    return;
  }
  require(result.text.empty(), "Numeric value has string data");
  unsigned width = type.bitWidth;
  if (result.kind == ConstantEvalResultKind::Float) {
    require(type.kind == TypeKind::Float, "Float value type mismatch");
  } else {
    require(result.kind == ConstantEvalResultKind::Integer,
            "Unknown constant value kind");
    if (type.kind == TypeKind::Bool) {
      width = 1;
    } else if (type.kind == TypeKind::Char) {
      width = 32;
    } else if (type.kind == TypeKind::Nominal) {
      require(p.declarations().get(type.declaration).getKind() ==
                  DeclarationKind::Enum,
              "Integer value requires an integer or payload-free enum");
      const auto& enumeration =
          p.declarations().get<EnumDeclarationRecord>(type.declaration);
      width = p.types().get(enumeration.underlyingType).bitWidth;
      const auto mask = width == 64 ? UINT64_MAX : (uint64_t(1) << width) - 1;
      bool found = false;
      for (auto member : nominalMembers(p, type)) {
        const auto& memberRecord = p.declarations().get(member);
        if (memberRecord.getKind() != DeclarationKind::Variant) {
          continue;
        }
        const auto& variant =
            p.declarations().get<VariantDeclarationRecord>(member);
        require(variant.payloadTypes.empty(),
                "Enum value has payload variants");
        found |=
            variant.variantTag &&
            (static_cast<uint64_t>(*variant.variantTag) & mask) == result.bits;
      }
      require(found, "Enum value has an unknown tag");
    } else {
      require(type.kind == TypeKind::Integer, "Integer value type mismatch");
    }
  }
  require(
      width > 0 && width <= 64 && (width == 64 || (result.bits >> width) == 0),
      "Constant value bits exceed its type precision");
  if (type.kind == TypeKind::Char) {
    require(result.bits <= 0x10ffff &&
                !(result.bits >= 0xd800 && result.bits <= 0xdfff),
            "Character value is not a Unicode scalar");
  }
}

/** Reject missing expression operands and unknown nested nodes before decoding.
 */
void validateSyntaxMessages(const google::protobuf::Message& root) {
  std::vector<const google::protobuf::Message*> pending{&root};
  while (!pending.empty()) {
    const auto& message = *pending.back();
    pending.pop_back();
    const auto* descriptor = message.GetDescriptor();
    const auto* reflection = message.GetReflection();
    if (descriptor == sun::proto::ast::ASTNode::descriptor()) {
      require(
          reflection->HasOneof(message, descriptor->FindOneofByName("node")),
          "Retained template contains an unknown or empty syntax node");
    }
    for (int i = 0; i < descriptor->field_count(); ++i) {
      const auto* field = descriptor->field(i);
      if (field->cpp_type() !=
          google::protobuf::FieldDescriptor::CPPTYPE_MESSAGE) {
        continue;
      }
      if (field->is_repeated()) {
        for (int index = 0; index < reflection->FieldSize(message, field);
             ++index) {
          pending.push_back(
              &reflection->GetRepeatedMessage(message, field, index));
        }
      } else if (reflection->HasField(message, field)) {
        pending.push_back(&reflection->GetMessage(message, field));
      } else if (field->message_type() ==
                     sun::proto::ast::ASTNode::descriptor() &&
                 !field->has_optional_keyword() && !field->containing_oneof()) {
        sun::support::logAndThrowError(
            "Retained template is missing an expression operand: " +
            field->full_name());
      }
    }
  }
}

/** Decode retained Moon syntax at publication, without retaining executable
 * ASTs. */
void validateTemplate(const DeclarationRecord& declaration) {
  sun::proto::ast::ASTNode syntax;
  require(syntax.ParseFromString(declaration.generic->serializedSyntax),
          "Malformed retained template syntax");
  const bool matches =
      (declaration.getKind() == DeclarationKind::Function &&
       syntax.has_function_def()) ||
      (declaration.getKind() == DeclarationKind::Class &&
       syntax.has_class_def()) ||
      (declaration.getKind() == DeclarationKind::Interface &&
       syntax.has_interface_def()) ||
      (declaration.getKind() == DeclarationKind::Enum && syntax.has_enum_def());
  require(matches, "Retained template syntax has the wrong declaration kind");
  validateSyntaxMessages(syntax);
  require(bool(serialization::ASTDeserializer{}.deserialize(syntax)),
          "Retained template syntax cannot be decoded");
}

}  // namespace

void SemanticUnitBuilder::validate() const {
  const auto& p = active();
  for (const auto* states : {&nodes_, &types_}) {
    for (auto state : *states) {
      require(state == RecordState::Complete,
              "Cannot publish incomplete or failed semantic records");
    }
  }
  for (auto id : p.declarations_.ids()) {
    require(p.declarations_.getDeclarationDefinitionState(id) ==
                DeclarationDefinitionState::Defined,
            "Cannot publish incomplete or failed semantic declarations");
  }
  // Identity dependencies must terminate even when no artifact ID was supplied.
  // Nominal member recursion is allowed: members are not identity inputs.
  std::vector<unsigned char> identityVisits(
      types_.size() + p.declarations_.size(), 0);
  for (size_t root = 0; root < identityVisits.size(); ++root) {
    std::vector<std::pair<size_t, bool>> pending{{root, false}};
    while (!pending.empty()) {
      auto [index, leaving] = pending.back();
      pending.pop_back();
      if (leaving) {
        identityVisits[index] = 2;
        continue;
      }
      if (identityVisits[index] == 2) {
        continue;
      }
      require(identityVisits[index] == 0, "Cyclic persistent ID dependencies");
      identityVisits[index] = 1;
      pending.emplace_back(index, true);
      const auto& dependents =
          index < types_.size()
              ? typeIdDependents_[index]
              : declarationIdDependents_[index - types_.size()];
      for (auto [declaration, dependent] : dependents) {
        pending.emplace_back(
            declaration ? types_.size() + dependent : dependent, false);
      }
    }
  }
  const auto origin = [&](const SourceOrigin& o) {
    p.source(o.syntax);
    if (o.instance) {
      p.declarations().get(o.instance);
    }
  };
  const auto category = [&](SemanticNodeId id, ValueCategory expected) {
    require(p.tree().node(id).category == expected,
            "Semantic operand has the wrong value category");
  };
  const auto block = [&](SemanticNodeId id) {
    require(p.tree().node(id).kind() == SemanticNodeKind::Block,
            "Expected a structured semantic block");
  };
  const auto arguments = [&](DeclarationId callee, TypeId signature,
                             const std::vector<SemanticNodeId>& args) {
    const auto& declaration = p.declarations().get(callee);
    require(callable(declaration.getKind()), "Selected callee is not callable");
    require(declaration.getType() == signature,
            "Call signature does not match selected callee");
    const auto& type = p.types().get(signature);
    require(
        (type.kind == TypeKind::Function || type.kind == TypeKind::Lambda) &&
            (type.isCVariadic
                 ? declaration.definition == DefinitionKind::Foreign &&
                       args.size() >= type.parameters.size()
                 : type.parameters.size() == args.size()),
        "Call arguments do not match resolved signature");
    for (size_t i = 0; i < args.size(); ++i) {
      category(args[i], ValueCategory::Value);
      if (i < type.parameters.size()) {
        require(p.tree().node(args[i]).type == type.parameters[i],
                "Call argument requires an explicit conversion");
      } else {
        const auto& argument = p.types().get(p.tree().node(args[i]).type);
        require(
            (argument.kind == TypeKind::Integer && argument.bitWidth >= 32) ||
                (argument.kind == TypeKind::Float && argument.bitWidth == 64) ||
                argument.kind == TypeKind::Pointer ||
                argument.kind == TypeKind::NullPointer ||
                argument.kind == TypeKind::Char,
            "Foreign variadic argument requires an explicit scalar promotion");
      }
    }
  };
  for (size_t typeIndex = 0; typeIndex < p.types_.records_.size();
       ++typeIndex) {
    const auto& t = p.types_.records_[typeIndex];
    require(t.persistentId ==
                readyPersistentId(TypeId(p.programId_, typeIndex + 1)),
            "Stored type persistent ID disagrees with its description");
    for (size_t previous = 0; previous < typeIndex; ++previous) {
      require(!(t == p.types_.records_[previous]),
              "Duplicate semantic type; use internType");
    }
    if (t.declaration) {
      p.declarations().get(t.declaration);
    }
    if (t.element) {
      p.types().get(t.element);
    }
    if (t.result) {
      p.types().get(t.result);
    }
    for (auto parameter : t.parameters) {
      p.types().get(parameter);
    }
    for (auto member : t.members) {
      p.declarations().get(member);
    }
    const bool callableType =
        t.kind == TypeKind::Function || t.kind == TypeKind::Lambda;
    const bool elementType =
        t.kind == TypeKind::Reference || t.kind == TypeKind::Pointer ||
        t.kind == TypeKind::StaticPointer || t.kind == TypeKind::Array;
    require(elementType || !t.element, "Type has an unexpected element");
    require(t.kind == TypeKind::Array || t.dimensions.empty(),
            "Nonarray has dimensions");
    require(callableType || (t.parameters.empty() && !t.result && !t.canThrow &&
                             !t.requiresUnsafe && !t.isCVariadic),
            "Noncallable type has signature metadata");
    require(
        !t.isCVariadic || (t.kind == TypeKind::Function && t.requiresUnsafe),
        "C variadic signatures require an unsafe foreign function");
    require(t.kind == TypeKind::Nominal ||
                (t.members.empty() && t.interfaces.empty() && !t.packed &&
                 !t.alignment),
            "Nonnominal type has layout or members");
    require(t.kind == TypeKind::Reference || !t.isMutable,
            "Nonreference type has borrow mutability");
    require(t.kind == TypeKind::Integer || !t.isSigned,
            "Only integer types have signedness");
    require(t.kind == TypeKind::Nominal || t.kind == TypeKind::Module ||
                t.kind == TypeKind::TypeParameter || !t.declaration,
            "Structural type unexpectedly has a declaration");
    for (auto interface : t.interfaces) {
      const auto& type = p.types().get(interface);
      require(type.kind == TypeKind::Nominal &&
                  p.declarations().get(type.declaration).getKind() ==
                      DeclarationKind::Interface,
              "Implemented type is not an interface");
    }
    if (t.alignment) {
      require(*t.alignment && !(*t.alignment & (*t.alignment - 1)),
              "Invalid semantic alignment");
    }
    if (t.kind == TypeKind::Nominal) {
      const auto& d = p.declarations().get(t.declaration);
      require(d.getKind() == DeclarationKind::Class ||
                  d.getKind() == DeclarationKind::Enum ||
                  d.getKind() == DeclarationKind::Interface,
              "Nominal type has the wrong declaration kind");
      require(d.getType() == TypeId(p.programId_, typeIndex + 1),
              "Nominal declaration and type disagree");
      require(d.getKind() == DeclarationKind::Interface || t.interfaces.empty(),
              "Only interface types carry direct ancestry");
      require(d.getKind() != DeclarationKind::Class || t.members.empty(),
              "Class fields belong to the completed class declaration");
      if (d.getKind() == DeclarationKind::Interface) {
        std::set<size_t> ancestry;
        auto current = TypeId(p.programId_, typeIndex + 1);
        while (current) {
          require(ancestry.insert(current.index()).second,
                  "Cyclic interface ancestry");
          const auto& parents = p.types().get(current).interfaces;
          require(parents.size() <= 1,
                  "An interface may have only one direct parent");
          current = parents.empty() ? TypeId{} : parents.front();
        }
      }
      std::set<int64_t> tags;
      for (auto member : nominalMembers(p, t)) {
        const auto& declaration = p.declarations().get(member);
        const auto* variant =
            dynamic_cast<const VariantDeclarationRecord*>(&declaration);
        if (variant && variant->variantTag) {
          require(tags.insert(*variant->variantTag).second,
                  "Duplicate enum variant tag");
        }
        require(p.declarations().get(member).owner == t.declaration ||
                    (d.getKind() == DeclarationKind::Interface &&
                     implementsInterface(
                         p, TypeId(p.programId_, typeIndex + 1),
                         p.declarations()
                             .get(p.declarations().get(member).owner)
                             .getType())),
                "Nominal member has another owner");
      }
    }
    if (t.kind == TypeKind::Integer || t.kind == TypeKind::Float) {
      require((t.bitWidth == 32 || t.bitWidth == 64 ||
               (t.kind == TypeKind::Integer &&
                (t.bitWidth == 8 || t.bitWidth == 16))),
              "Unsupported semantic numeric precision");
    } else {
      require(t.bitWidth == 0 && !t.isSigned,
              "Nonnumeric type has numeric metadata");
    }
    require(!t.hasRefEnvironment || t.kind == TypeKind::Lambda,
            "Only lambda types have captured environments");
    if (t.kind == TypeKind::Module || t.kind == TypeKind::TypeParameter) {
      require(p.declarations().get(t.declaration).getKind() ==
                  (t.kind == TypeKind::Module ? DeclarationKind::Module
                                              : DeclarationKind::TypeParameter),
              "Type has the wrong declaration kind");
    }
    if (t.kind == TypeKind::Reference || t.kind == TypeKind::Pointer ||
        t.kind == TypeKind::StaticPointer || t.kind == TypeKind::Array) {
      p.types().get(t.element);
    }
    if (t.kind == TypeKind::Function || t.kind == TypeKind::Lambda) {
      p.types().get(t.result);
    }
  }
  std::vector<unsigned char> typeVisits(p.types_.records_.size(), 0);
  for (size_t root = 0; root < p.types_.records_.size(); ++root) {
    std::vector<std::pair<size_t, bool>> pending{{root, false}};
    while (!pending.empty()) {
      auto [index, leaving] = pending.back();
      pending.pop_back();
      if (leaving) {
        typeVisits[index] = 2;
        continue;
      }
      if (typeVisits[index] == 2) {
        continue;
      }
      require(typeVisits[index] == 0, "Cyclic structural semantic type");
      typeVisits[index] = 1;
      pending.emplace_back(index, true);
      const auto& type = p.types_.records_[index];
      auto edges = type.parameters;
      if (type.element) {
        edges.push_back(type.element);
      }
      if (type.result) {
        edges.push_back(type.result);
      }
      for (auto edge : edges) {
        pending.emplace_back(edge.checkedIndex(p.programId_, typeVisits.size()),
                             false);
      }
    }
  }
  std::set<semantic_analysis::PersistentDeclarationId> persistentIds;
  for (size_t i = 0; i < p.declarations_.entries_.size(); ++i) {
    const auto& d = *p.declarations_.entries_[i].declaration;
    const auto* callableRecord =
        dynamic_cast<const CallableDeclarationRecord*>(&d);
    if (d.owner) {
      p.declarations().get(d.owner);
    }
    if (d.module) {
      require(
          p.declarations().get(d.module).getKind() == DeclarationKind::Module,
          "Declaration module is not a module");
    }
    if (d.getType()) {
      p.types().get(d.getType());
    }
    if (callableRecord && callableRecord->body) {
      block(callableRecord->body);
    }
    if (const auto* variable =
            dynamic_cast<const VariableDeclarationRecord*>(&d);
        variable && variable->initializer) {
      require(!d.owner || p.declarations().get(d.owner).getKind() ==
                              DeclarationKind::Module,
              "Only global declarations retain an initializer body");
      block(variable->initializer);
    }
    for (const auto& o : d.origins) {
      origin(o);
    }
    require(!d.origins.empty() || d.definition == DefinitionKind::Imported,
            "Source declaration has no source origin");
    const auto& persistentId =
        registry_->getPersistentId(p.declarations_.ids_[i]);
    if (persistentId) {
      require(
          !persistentId->empty() && persistentIds.insert(*persistentId).second,
          "Duplicate or empty persistent declaration identity");
    }
    if (callable(d.getKind()) && d.definition != DefinitionKind::Template) {
      require(p.types().get(d.getType()).kind == TypeKind::Function ||
                  p.types().get(d.getType()).kind == TypeKind::Lambda,
              "Callable signature is incomplete");
    }
    if (d.getKind() != DeclarationKind::Module &&
        d.getKind() != DeclarationKind::LifetimeParameter &&
        d.definition != DefinitionKind::Template && !callable(d.getKind())) {
      p.types().get(d.getType());
    }
    if (d.definition == DefinitionKind::Executable) {
      require(callable(d.getKind()), "Executable declaration is not callable");
      require(callableRecord != nullptr,
              "Executable declaration has no callable record");
      block(callableRecord->body);
    }
    if (const auto* klass = dynamic_cast<const ClassDeclarationRecord*>(&d)) {
      require(!klass->frontend,
              "Published class declaration retains mutable frontend data");
    }
    if (const auto* klass = dynamic_cast<const ClassDeclarationRecord*>(&d);
        klass && klass->destructor) {
      const auto& destructor =
          p.declarations().get<FunctionDeclarationRecord>(klass->destructor);
      const auto& signature = p.types().get(destructor.type);
      require(destructor.owner == p.types().get(klass->type).declaration &&
                  signature.parameters.size() == 1 &&
                  p.types().get(signature.result).kind == TypeKind::Void,
              "Class destructor must select an owned method with one receiver "
              "and no result");
      const auto& receiver = p.types().get(signature.parameters.front());
      require(receiver.kind == TypeKind::Reference &&
                  receiver.element == klass->type && receiver.isMutable,
              "Class destructor must borrow its own mutable storage");
    }
    if (d.definition == DefinitionKind::Contract) {
      require(d.getKind() == DeclarationKind::Function && callableRecord &&
                  !callableRecord->body && d.owner &&
                  p.declarations().get(d.owner).getKind() ==
                      DeclarationKind::Interface,
              "An interface method contract requires an interface owner and no "
              "executable body");
      const auto& signature = p.types().get(d.getType());
      require(!signature.parameters.empty(),
              "Interface contract requires a receiver");
      const auto& receiver = p.types().get(signature.parameters.front());
      require(receiver.kind == TypeKind::Reference &&
                  receiver.element == p.declarations().get(d.owner).getType(),
              "Interface contract must borrow its declared receiver type");
    }
    if (const auto* interface =
            dynamic_cast<const InterfaceDeclarationRecord*>(&d)) {
      require(!interface->frontend,
              "Published interface declaration retains mutable frontend data");
      std::set<size_t> fields;
      for (auto id : interface->fields) {
        const auto& field = p.declarations().get(id);
        require(field.getKind() == DeclarationKind::Field &&
                    fields.insert(id.index()).second && field.owner &&
                    implementsInterface(
                        p, interface->type,
                        p.declarations().get(field.owner).getType()),
                "Interface field requirement must belong to this contract or "
                "an ancestor");
      }
    }
    if (const auto* klass = dynamic_cast<const ClassDeclarationRecord*>(&d);
        klass && d.definition != DefinitionKind::Template) {
      std::set<size_t> fields;
      for (auto field : klass->fields) {
        require(
            p.declarations().get(field).getKind() == DeclarationKind::Field &&
                fields.insert(field.index()).second,
            "Class storage requires distinct field declarations");
      }
      if (klass->exceptionParent) {
        const auto& parentType = p.types().get(klass->exceptionParent);
        require(klass->isException && parentType.kind == TypeKind::Nominal &&
                    parentType.declaration !=
                        p.types().get(klass->type).declaration &&
                    p.declarations().get(parentType.declaration).getKind() ==
                        DeclarationKind::Class &&
                    p.declarations()
                        .get<ClassDeclarationRecord>(parentType.declaration)
                        .isException,
                "Exception parent must name a distinct exception family");
      }
      std::set<size_t> contracts;
      for (auto interface : klass->interfaces) {
        require(isInterfaceValue(p, interface) &&
                    contracts.insert(interface.index()).second,
                "Class conformance requires distinct interface contracts");
        for (auto requirement : p.types().get(interface).members) {
          require(
              std::count_if(klass->interfaceMethods.begin(),
                            klass->interfaceMethods.end(),
                            [&](const auto& binding) {
                              return binding.first == requirement;
                            }) == 1,
              "Each interface requirement needs one selected implementation");
        }
      }
      for (const auto& [requirement, implementation] :
           klass->interfaceMethods) {
        const auto& contract =
            p.declarations().get<FunctionDeclarationRecord>(requirement);
        const auto& method =
            p.declarations().get<FunctionDeclarationRecord>(implementation);
        const auto& required = p.types().get(contract.type);
        const auto& supplied = p.types().get(method.type);
        const bool compatibleResult =
            required.result == supplied.result ||
            (isInterfaceValue(p, required.result) &&
             implementsInterface(p, supplied.result, required.result));
        require(
            contract.definition == DefinitionKind::Contract &&
                method.owner == p.types().get(klass->type).declaration &&
                compatibleResult &&
                required.parameters.size() == supplied.parameters.size() &&
                !required.parameters.empty() &&
                (!contract.isConstMethod || method.isConstMethod) &&
                supplied.requiresUnsafe == required.requiresUnsafe &&
                std::equal(required.parameters.begin() + 1,
                           required.parameters.end(),
                           supplied.parameters.begin() + 1),
            "Interface implementation does not match its selected contract");
      }
    }
    if (d.definition == DefinitionKind::Foreign &&
        d.getKind() == DeclarationKind::Variable) {
      require(!d.externalSymbol.empty() &&
                  (!d.owner || p.declarations().get(d.owner).getKind() ==
                                   DeclarationKind::Module) &&
                  !static_cast<const VariableDeclarationRecord&>(d).initializer,
              "Foreign storage requires an external symbol and no local owner "
              "or initializer");
    } else if (d.definition == DefinitionKind::Foreign) {
      require(d.getKind() == DeclarationKind::Function && callableRecord &&
                  !callableRecord->body && !d.externalSymbol.empty() &&
                  p.types().get(d.getType()).requiresUnsafe,
              "Foreign function requires an unsafe signature and external "
              "symbol without a body");
    }
    if (callable(d.getKind())) {
      require(d.definition != DefinitionKind::Data,
              "Source callable lacks an executable or template definition");
    }
    require(d.generic.has_value() == (d.definition == DefinitionKind::Template),
            "Template definition and retained source disagree");
    validateLifetime(p, d.getLifetimes(), p.declarations_.ids_[i]);
    for (auto lifetime : d.getLifetimeParameters()) {
      const auto& parameter = p.declarations().get(lifetime);
      require(parameter.getKind() == DeclarationKind::LifetimeParameter &&
                  parameter.owner == p.declarations_.ids_[i],
              "Declared lifetime has the wrong owner or kind");
    }
    if (callableRecord) {
      if (!callableRecord->parameters.empty()) {
        const auto& signature = p.types().get(d.getType());
        require(callable(d.getKind()) && callableRecord->parameters.size() ==
                                             signature.parameters.size(),
                "Callable parameter declarations do not match its signature");
        for (size_t parameter = 0;
             parameter < callableRecord->parameters.size(); ++parameter) {
          const auto& value =
              p.declarations().get(callableRecord->parameters[parameter]);
          require(value.getKind() == DeclarationKind::Parameter &&
                      value.owner == p.declarations_.ids_[i] &&
                      value.getType() == signature.parameters[parameter],
                  "Callable parameter has the wrong owner or type");
        }
      }
      std::set<size_t> captureDeclarations;
      for (const auto& capture : callableRecord->captures) {
        require(callable(d.getKind()) &&
                    p.types().get(d.getType()).kind == TypeKind::Lambda,
                "Only lambdas have capture environments");
        require(captureDeclarations.insert(capture.declaration.index()).second,
                "Duplicate closure capture declaration");
        p.declarations().get(capture.declaration);
        p.types().get(capture.type);
      }
    }
    if (const auto* enumeration =
            dynamic_cast<const EnumDeclarationRecord*>(&d)) {
      require(!enumeration->frontend,
              "Published enum declaration retains mutable frontend data");
      require(
          p.types().get(enumeration->underlyingType).kind == TypeKind::Integer,
          "Enum requires a declared integer representation");
    }
    if (const auto* variant =
            dynamic_cast<const VariantDeclarationRecord*>(&d)) {
      const auto& owner = p.declarations().get(d.owner);
      require(owner.getKind() == DeclarationKind::Enum &&
                  d.getType() == owner.getType() && variant->variantTag,
              "Enum variant lacks its owner, type or resolved tag");
      const auto& members = p.types().get(owner.getType()).members;
      require(std::find(members.begin(), members.end(),
                        p.declarations_.ids_[i]) != members.end(),
              "Enum variant is absent from its owner");
      for (auto payload : variant->payloadTypes) {
        p.types().get(payload);
      }
    }
    if (d.generic) {
      validateTemplate(d);
      require(!d.generic->serializedSyntax.empty(),
              "Generic template source is missing");
      for (auto binding : d.generic->environment) {
        p.declarations().get(binding);
      }
      require(!callableRecord || !callableRecord->body,
              "Generic template cannot contain an executable body");
    }
    if (d.specialization) {
      const auto& s = *d.specialization;
      const auto& generic = p.declarations().get(s.origin);
      require(generic.definition == DefinitionKind::Template,
              "Specialization origin is not a template");
      require(s.origin != p.declarations_.ids_[i],
              "Specialization cannot be its own origin");
      require(d.getKind() == generic.getKind(),
              "Specialization kind does not match its template");
      if (s.enclosing) {
        p.declarations().get(s.enclosing);
      }
      for (auto arg : s.arguments) {
        p.types().get(arg);
      }
      if (s.variadic) {
        for (auto arg : *s.variadic) {
          p.types().get(arg);
        }
      }
      for (size_t j = 0; j < i; ++j) {
        const auto& previous =
            p.declarations_.entries_[j].declaration->specialization;
        require(!previous || *previous != s,
                "Duplicate semantic specialization");
      }
    }
    std::set<size_t> owners{p.declarations_.ids_[i].index()};
    for (auto owner = d.owner; owner;
         owner = p.declarations().get(owner).owner) {
      require(owners.insert(owner.index()).second,
              "Cyclic declaration ownership");
    }
  }
  for (auto id : p.tree().ids()) {
    const auto& n = p.tree().node(id);
    p.types().get(n.type);
    origin(n.origin);
    switch (n.kind()) {
      case SemanticNodeKind::Constant: {
        const auto& op = static_cast<const ConstantNode&>(n);
        require(op.constantEvalResult.has_value() != !op.spelling.empty(),
                "Constant must have exactly one spelling or evaluated value");
        if (op.constantEvalResult) {
          validateConstantEvalResult(p, *op.constantEvalResult, n.type);
        }
        require(n.category == ValueCategory::Value, "Constant is not a value");
        break;
      }
      case SemanticNodeKind::Storage: {
        const auto& op = static_cast<const StorageNode&>(n);
        const auto& d = p.declarations().get(op.declaration);
        require(d.getKind() == DeclarationKind::Variable ||
                    d.getKind() == DeclarationKind::Reference ||
                    d.getKind() == DeclarationKind::Parameter ||
                    d.getKind() == DeclarationKind::Binding,
                "Storage reference does not select storage");
        require(n.category == ValueCategory::Storage && n.type == d.getType(),
                "Storage type or category mismatch");
        break;
      }
      case SemanticNodeKind::Materialize: {
        const auto& op = static_cast<const MaterializeNode&>(n);
        category(op.value, ValueCategory::Value);
        require(n.category == ValueCategory::Storage &&
                    p.tree().node(op.value).type == n.type,
                "Temporary storage must retain its value type");
        break;
      }
      case SemanticNodeKind::Dereference: {
        const auto& op = static_cast<const DereferenceNode&>(n);
        category(op.reference, ValueCategory::Value);
        const auto& reference = p.types().get(p.tree().node(op.reference).type);
        require(
            n.category == ValueCategory::Storage &&
                reference.kind == TypeKind::Reference &&
                reference.element == n.type,
            "Dereference requires a reference to the selected storage type");
        break;
      }
      case SemanticNodeKind::Load: {
        const auto& op = static_cast<const LoadNode&>(n);
        category(op.storage, ValueCategory::Storage);
        require(n.category == ValueCategory::Value &&
                    n.type == p.tree().node(op.storage).type,
                "Load type or category mismatch");
        break;
      }
      case SemanticNodeKind::Field: {
        const auto& op = static_cast<const FieldNode&>(n);
        category(op.base, ValueCategory::Storage);
        const auto& field = p.declarations().get(op.field);
        const auto& base = p.types().get(p.tree().node(op.base).type);
        require(field.getKind() == DeclarationKind::Field &&
                    field.owner == base.declaration &&
                    std::find(nominalMembers(p, base).begin(),
                              nominalMembers(p, base).end(),
                              op.field) != nominalMembers(p, base).end(),
                ("Selected field is not a member of its base: " + field.name +
                 " on " + base.name + " (declared by " +
                 p.declarations().get(field.owner).name + ", owner " +
                 std::to_string(field.owner.index()) + ", base " +
                 std::to_string(base.declaration.index()) + ", members " +
                 std::to_string(nominalMembers(p, base).size()) + ")")
                    .c_str());
        require(
            n.category == ValueCategory::Storage && n.type == field.getType(),
            "Field projection type or category mismatch");
        break;
      }
      case SemanticNodeKind::Index: {
        const auto& op = static_cast<const IndexNode&>(n);
        const auto& base = p.tree().node(op.base);
        require(base.category == ValueCategory::Storage ||
                    (base.category == ValueCategory::Value &&
                     p.types().get(base.type).kind == TypeKind::Array),
                "Index requires storage or an evaluated array value");
        category(op.index, ValueCategory::Value);
        require(p.types().get(p.tree().node(op.index).type).kind ==
                    TypeKind::Integer,
                "Index is not an integer");
        require(op.additionalIndices.empty() ||
                    (p.types().get(base.type).kind == TypeKind::Array &&
                     p.types().get(base.type).dimensions.empty()),
                "Only an array view retains multiple runtime coordinates");
        for (auto index : op.additionalIndices) {
          category(index, ValueCategory::Value);
          require(p.types().get(p.tree().node(index).type).kind ==
                      TypeKind::Integer,
                  "View index is not an integer");
        }
        require(
            n.category == ValueCategory::Storage &&
                (p.types().get(p.tree().node(op.base).type).kind ==
                         TypeKind::Array
                     ? arraySlotType(p,
                                     p.types().get(p.tree().node(op.base).type),
                                     n.type)
                     : n.type ==
                           p.types().get(p.tree().node(op.base).type).element),
            "Index projection type or category mismatch");
        break;
      }
      case SemanticNodeKind::ArrayQuery: {
        const auto& query = static_cast<const ArrayQueryNode&>(n);
        category(query.array, ValueCategory::Value);
        require(p.types().get(p.tree().node(query.array).type).kind ==
                        TypeKind::Array &&
                    n.category == ValueCategory::Value &&
                    p.types().get(n.type).kind == TypeKind::Integer &&
                    p.types().get(n.type).bitWidth == 64,
                "Array query requires an array and an i64 result");
        if (query.dimension) {
          category(query.dimension, ValueCategory::Value);
          require(p.tree().node(query.dimension).type == n.type,
                  "Array dimension must use the selected index representation");
        }
        break;
      }
      case SemanticNodeKind::Assign: {
        const auto& op = static_cast<const AssignNode&>(n);
        category(op.storage, ValueCategory::Storage);
        category(op.value, ValueCategory::Value);
        require(p.tree().node(op.storage).type == p.tree().node(op.value).type,
                "Assignment requires an explicit conversion");
        if (op.resultValue) {
          category(op.resultValue, ValueCategory::Value);
          require(n.category == ValueCategory::Value &&
                      n.type == p.tree().node(op.resultValue).type,
                  "Assignment result type or category mismatch");
          auto operand = op.value;
          std::set<size_t> seen;
          while (operand != op.resultValue &&
                 seen.insert(operand.index()).second) {
            const auto* conversion =
                dynamic_cast<const ConvertNode*>(&p.tree().node(operand));
            if (!conversion) {
              break;
            }
            operand = conversion->value;
          }
          require(operand == op.resultValue,
                  "Assignment result must alias its value before conversion");
        } else {
          require(n.category == ValueCategory::Statement,
                  "A value assignment requires a selected result");
        }
        break;
      }
      case SemanticNodeKind::RawMemory: {
        const auto& access = static_cast<const RawMemoryNode&>(n);
        p.types().get(access.elementType);
        category(access.pointer, ValueCategory::Value);
        category(access.index, ValueCategory::Value);
        const auto& index = p.types().get(p.tree().node(access.index).type);
        require(p.types().get(p.tree().node(access.pointer).type).kind ==
                        TypeKind::Pointer &&
                    index.kind == TypeKind::Integer && index.bitWidth == 64 &&
                    index.isSigned,
                "Raw memory access requires a raw pointer and a signed element "
                "offset");
        require(!access.destroysValue || !access.storedValue,
                "Raw destruction cannot also store a value");
        if (access.destroysValue) {
          require(n.category == ValueCategory::Statement &&
                      p.types().get(n.type).kind == TypeKind::Void,
                  "Raw destruction requires a void statement result");
        } else if (access.storedValue) {
          category(access.storedValue, ValueCategory::Value);
          require(
              n.category == ValueCategory::Statement &&
                  p.types().get(n.type).kind == TypeKind::Void &&
                  p.tree().node(access.storedValue).type == access.elementType,
              "Raw store requires its selected element value and void result");
        } else {
          require(n.category == ValueCategory::Value &&
                      n.type == access.elementType,
                  "Raw load must produce its selected element type");
        }
        break;
      }
      case SemanticNodeKind::StaticPointerQuery: {
        const auto& query = static_cast<const StaticPointerQueryNode&>(n);
        category(query.pointer, ValueCategory::Value);
        const auto& input = p.types().get(p.tree().node(query.pointer).type);
        const auto& output = p.types().get(n.type);
        require(input.kind == TypeKind::StaticPointer &&
                    n.category == ValueCategory::Value,
                "Static pointer accessor requires a static pointer value");
        require(query.raw ? output.kind == TypeKind::Pointer &&
                                output.element == input.element
                          : output.kind == TypeKind::Integer &&
                                output.bitWidth == 64 && output.isSigned,
                "Static pointer accessor has the wrong result type");
        break;
      }
      case SemanticNodeKind::Intrinsic: {
        const auto& intrinsic = static_cast<const IntrinsicNode&>(n);
        using sun::intrinsics::Intrinsic;
        if (intrinsic.operation == Intrinsic::AssertCLayout ||
            intrinsic.operation == Intrinsic::AssertCTarget) {
          require(n.category == ValueCategory::Statement &&
                      p.types().get(n.type).kind == TypeKind::Void,
                  "Target assertion requires a void statement");
          require(
              std::find(p.targetAssertions_.begin(), p.targetAssertions_.end(),
                        id) != p.targetAssertions_.end(),
              "Target assertion must be a module root");
          size_t expected = 1;
          if (intrinsic.operation == Intrinsic::AssertCLayout) {
            require(bool(intrinsic.typeArgument) &&
                        isClassValue(p, intrinsic.typeArgument),
                    "C layout assertion requires a concrete class");
            expected = 2;
            for (auto member :
                 nominalMembers(p, p.types().get(intrinsic.typeArgument))) {
              if (p.declarations().get(member).getKind() ==
                  DeclarationKind::Field) {
                ++expected;
              }
            }
          }
          require(intrinsic.operands.size() == expected,
                  "Target assertion has the wrong operand count");
          for (auto operand : intrinsic.operands) {
            const auto* literal =
                dynamic_cast<const ConstantNode*>(&p.tree().node(operand));
            require(literal && literal->constantEvalResult &&
                        literal->category == ValueCategory::Value &&
                        literal->constantEvalResult->kind ==
                            (intrinsic.operation == Intrinsic::AssertCTarget
                                 ? ConstantEvalResultKind::String
                                 : ConstantEvalResultKind::Integer),
                    "Target assertion requires exact literal operands");
          }
          break;
        }
        if (intrinsic.operation == Intrinsic::EnumFromInt) {
          require(
              bool(intrinsic.typeArgument) && intrinsic.operands.size() == 1,
              "Enum decoding requires a target and one integer operand");
          const auto operand = intrinsic.operands.front();
          category(operand, ValueCategory::Value);
          require(p.types().get(p.tree().node(operand).type).kind ==
                      TypeKind::Integer,
                  "Enum decoding requires an integer operand");
          const auto& target = p.types().get(intrinsic.typeArgument);
          const auto& result = p.types().get(n.type);
          require(target.kind == TypeKind::Nominal && target.declaration &&
                      p.declarations().get(target.declaration).getKind() ==
                          DeclarationKind::Enum &&
                      !hasEnumPayload(p, intrinsic.typeArgument),
                  "Enum decoding requires a payload-free target enum");
          require(result.kind == TypeKind::Nominal && result.declaration &&
                      p.declarations().get(result.declaration).getKind() ==
                          DeclarationKind::Enum &&
                      n.category == ValueCategory::Value,
                  "Enum decoding requires an enum result");
          require(
              bool(intrinsic.successVariant) && bool(intrinsic.failureVariant),
              "Enum decoding requires resolved result variants");
          const auto& some = p.declarations().get<VariantDeclarationRecord>(
              intrinsic.successVariant);
          const auto& none = p.declarations().get<VariantDeclarationRecord>(
              intrinsic.failureVariant);
          require(some.owner == result.declaration &&
                      none.owner == result.declaration &&
                      some.payloadTypes ==
                          std::vector<TypeId>{intrinsic.typeArgument} &&
                      none.payloadTypes.empty(),
                  "Enum decoding result variants have incompatible payloads");
          break;
        }
        if (intrinsic.operation == Intrinsic::CreateInterface) {
          require(isInterfaceValue(p, n.type) &&
                      intrinsic.typeArgument == n.type &&
                      intrinsic.operands.size() == 3,
                  "Interface ownership requires its contract, allocation, "
                  "object and cleanup");
          for (auto operand : intrinsic.operands) {
            category(operand, ValueCategory::Value);
          }
          const auto& owner =
              p.types().get(p.tree().node(intrinsic.operands[0]).type);
          const auto& object =
              p.types().get(p.tree().node(intrinsic.operands[1]).type);
          const auto& cleanup =
              p.types().get(p.tree().node(intrinsic.operands[2]).type);
          require(
              owner.kind == TypeKind::Pointer &&
                  object.kind == TypeKind::Pointer &&
                  isClassValue(p, object.element) &&
                  implementsInterface(p, object.element, n.type),
              "Interface ownership requires a concrete implementing object");
          require(cleanup.kind == TypeKind::Function && !cleanup.canThrow &&
                      !cleanup.requiresUnsafe &&
                      p.types().get(cleanup.result).kind == TypeKind::Void &&
                      cleanup.parameters.size() == 1 &&
                      cleanup.parameters.front() ==
                          p.tree().node(intrinsic.operands[0]).type,
                  "Interface ownership requires matching nonthrowing cleanup");
          break;
        }
        if (intrinsic.operation == Intrinsic::Spawn ||
            intrinsic.operation == Intrinsic::ThreadJoin ||
            intrinsic.operation == Intrinsic::ThreadJoinDrop) {
          require(bool(intrinsic.typeArgument),
                  "Thread operation requires its selected type argument");
          const bool spawn = intrinsic.operation == Intrinsic::Spawn;
          require(!intrinsic.operands.empty() &&
                      (spawn || intrinsic.operands.size() == 1),
                  "Thread operation has an invalid operand count");
          for (auto operand : intrinsic.operands) {
            category(operand, ValueCategory::Value);
          }
          const auto& contextPointer = p.types().get(
              spawn ? n.type : p.tree().node(intrinsic.operands.front()).type);
          require(contextPointer.kind == TypeKind::Pointer,
                  "Thread context requires a raw pointer");
          const auto& context = p.types().get(contextPointer.element);
          require(context.kind == TypeKind::Nominal &&
                      p.declarations().get(context.declaration).getKind() ==
                          DeclarationKind::Class &&
                      nominalMembers(p, context).size() == 5,
                  "Thread context requires its five declared fields");
          for (size_t index = 0; index < nominalMembers(p, context).size();
               ++index) {
            const auto& member =
                p.declarations().get(nominalMembers(p, context)[index]);
            const auto& field = p.types().get(member.getType());
            require(member.getKind() == DeclarationKind::Field &&
                        (index == 3 ? field.kind == TypeKind::Integer &&
                                          field.bitWidth == 64 && field.isSigned
                                    : field.kind == TypeKind::Pointer),
                    "Thread context field has an invalid representation");
          }
          if (spawn) {
            const auto& signature = p.types().get(intrinsic.typeArgument);
            require((signature.kind == TypeKind::Function ||
                     signature.kind == TypeKind::Lambda) &&
                        !signature.canThrow && !signature.requiresUnsafe &&
                        intrinsic.operands.size() ==
                            signature.parameters.size() + 1 &&
                        p.tree().node(intrinsic.operands.front()).type ==
                            intrinsic.typeArgument,
                    "Spawn requires a safe nonthrowing callable with matching "
                    "arguments");
            for (size_t index = 0; index < signature.parameters.size();
                 ++index) {
              require(p.tree().node(intrinsic.operands[index + 1]).type ==
                          signature.parameters[index],
                      "Spawn argument does not match the selected parameter");
            }
          } else {
            require(intrinsic.operation == Intrinsic::ThreadJoin
                        ? n.type == intrinsic.typeArgument
                        : p.types().get(n.type).kind == TypeKind::Void,
                    "Thread join has an invalid result type");
          }
          break;
        }
        if (sun::intrinsics::isExceptionIntrinsic(intrinsic.operation)) {
          const bool frames =
              intrinsic.operation == Intrinsic::ExceptionTraceFrames;
          const bool status =
              intrinsic.operation == Intrinsic::ExceptionTraceStatus;
          require(intrinsic.operands.size() == (frames || status ? 1 : 0),
                  "Exception operation has an invalid operand count");
          const auto& result = p.types().get(n.type);
          if (frames || status) {
            require(intrinsic.exceptionBinding &&
                        p.declarations()
                                .get(intrinsic.exceptionBinding)
                                .getKind() == DeclarationKind::Binding,
                    "Exception trace requires a selected catch binding");
            category(intrinsic.operands.front(), ValueCategory::Value);
            const auto& input =
                p.types().get(p.tree().node(intrinsic.operands.front()).type);
            require(input.kind == TypeKind::Reference &&
                        input.element == p.declarations()
                                             .get(intrinsic.exceptionBinding)
                                             .getType(),
                    "Exception trace operand must borrow its selected binding");
            require(n.category == ValueCategory::Value,
                    "Trace extraction must produce a value");
            if (frames) {
              require(result.kind == TypeKind::Reference && !result.isMutable,
                      "Exception frames require a shared array view");
              const auto& array = p.types().get(result.element);
              require(array.kind == TypeKind::Array && array.dimensions.empty(),
                      "Exception frames require an unsized array");
              const auto& element = p.types().get(array.element);
              require(element.kind == TypeKind::Integer &&
                          element.bitWidth == 64 && !element.isSigned,
                      "Exception frames require u64 addresses");
            } else {
              require(result.kind == TypeKind::Integer &&
                          result.bitWidth == 32 && !result.isSigned,
                      "Exception trace status requires u32");
            }
          } else {
            require(!intrinsic.exceptionBinding &&
                        n.category == ValueCategory::Statement &&
                        result.kind == TypeKind::Void,
                    "Exception reporting has no value or selected binding");
          }
          break;
        }
        if (auto signature =
                sun::intrinsics::fixedIntrinsicSignature(intrinsic.operation)) {
          /** Check one selected native helper representation before emission.
           */
          auto matches = [&](TypeId type,
                             sun::intrinsics::IntrinsicValueKind expected) {
            using sun::intrinsics::IntrinsicValueKind;
            const auto& value = p.types().get(type);
            if (expected == IntrinsicValueKind::Void) {
              return value.kind == TypeKind::Void;
            }
            if (expected == IntrinsicValueKind::Bool) {
              return value.kind == TypeKind::Bool;
            }
            if (expected == IntrinsicValueKind::F32) {
              return value.kind == TypeKind::Float && value.bitWidth == 32;
            }
            if (expected == IntrinsicValueKind::I32 ||
                expected == IntrinsicValueKind::I64) {
              return value.kind == TypeKind::Integer && value.isSigned &&
                     value.bitWidth ==
                         (expected == IntrinsicValueKind::I32 ? 32 : 64);
            }
            const auto pointerKind = expected == IntrinsicValueKind::StaticU8
                                         ? TypeKind::StaticPointer
                                         : TypeKind::Pointer;
            if (value.kind != pointerKind) {
              return false;
            }
            const auto& element = p.types().get(value.element);
            if (expected == IntrinsicValueKind::RawF32) {
              return element.kind == TypeKind::Float && element.bitWidth == 32;
            }
            return element.kind == TypeKind::Integer &&
                   element.bitWidth ==
                       (expected == IntrinsicValueKind::RawI32 ? 32 : 8) &&
                   element.isSigned == (expected == IntrinsicValueKind::RawI8 ||
                                        expected == IntrinsicValueKind::RawI32);
          };
          require(
              n.category == (signature->result ==
                                     sun::intrinsics::IntrinsicValueKind::Void
                                 ? ValueCategory::Statement
                                 : ValueCategory::Value) &&
                  matches(n.type, signature->result),
              "Fixed intrinsic has an invalid result representation");
          require(intrinsic.operands.size() == signature->parameters.size(),
                  "Fixed intrinsic has an invalid operand count");
          for (size_t index = 0; index < intrinsic.operands.size(); ++index) {
            category(intrinsic.operands[index], ValueCategory::Value);
            require(matches(p.tree().node(intrinsic.operands[index]).type,
                            signature->parameters[index]),
                    "Fixed intrinsic has an invalid operand representation");
          }
          if (intrinsic.operation == Intrinsic::TargetIs) {
            const auto* literal = dynamic_cast<const ConstantNode*>(
                &p.tree().node(intrinsic.operands[0]));
            require(
                literal && literal->constantEvalResult &&
                    literal->constantEvalResult->kind ==
                        ConstantEvalResultKind::String &&
                    sun::intrinsics::isTargetPredicate(
                        literal->constantEvalResult->text),
                "Target predicate requires a recognized literal target name");
          }
          break;
        }
        if (auto atomic =
                sun::intrinsics::atomicIntrinsic(intrinsic.operation)) {
          using sun::intrinsics::AtomicOperation;
          const auto operation = atomic->operation;
          const bool fence = operation == AtomicOperation::AcquireFence ||
                             operation == AtomicOperation::ReleaseFence;
          const bool returnsValue =
              operation == AtomicOperation::Load ||
              operation == AtomicOperation::CompareExchange ||
              operation == AtomicOperation::Add ||
              operation == AtomicOperation::Subtract;
          const size_t count = fence ? 0
                               : operation == AtomicOperation::CompareExchange
                                   ? 3
                               : operation == AtomicOperation::Load ||
                                       operation == AtomicOperation::Wake
                                   ? 1
                                   : 2;
          require(intrinsic.operands.size() == count,
                  "Atomic intrinsic has an invalid operand count");
          for (size_t index = 0; index < count; ++index) {
            category(intrinsic.operands[index], ValueCategory::Value);
            auto type = p.tree().node(intrinsic.operands[index]).type;
            if (index == 0) {
              const auto& pointer = p.types().get(type);
              require(pointer.kind == TypeKind::Pointer,
                      "Atomic intrinsic requires a raw pointer");
              type = pointer.element;
            }
            const auto& integer = p.types().get(type);
            require(integer.kind == TypeKind::Integer &&
                        integer.bitWidth == atomic->bitWidth &&
                        integer.isSigned == atomic->signedValues,
                    "Atomic intrinsic has an invalid integer representation");
          }
          const auto& output = p.types().get(n.type);
          require(returnsValue ? n.category == ValueCategory::Value &&
                                     output.kind == TypeKind::Integer &&
                                     output.bitWidth == atomic->bitWidth &&
                                     output.isSigned == atomic->signedValues
                               : n.category == ValueCategory::Statement &&
                                     output.kind == TypeKind::Void,
                  "Atomic intrinsic has an invalid result representation");
          break;
        }
        if (sun::intrinsics::isPrintIntrinsic(intrinsic.operation)) {
          require(n.category == ValueCategory::Statement &&
                      p.types().get(n.type).kind == TypeKind::Void,
                  "Print intrinsic must have a void result");
          const size_t count =
              intrinsic.operation == Intrinsic::PrintNewline ? 0
              : intrinsic.operation == Intrinsic::PrintBytes ? 2
                                                             : 1;
          require(intrinsic.operands.size() == count,
                  "Print intrinsic has an invalid operand count");
          for (auto operand : intrinsic.operands) {
            category(operand, ValueCategory::Value);
          }
          if (count) {
            const auto& input =
                p.types().get(p.tree().node(intrinsic.operands[0]).type);
            if (intrinsic.operation == Intrinsic::PrintlnStr ||
                intrinsic.operation == Intrinsic::PrintBytes) {
              require(input.kind == TypeKind::Pointer ||
                          (intrinsic.operation == Intrinsic::PrintlnStr &&
                           input.kind == TypeKind::StaticPointer),
                      "Print intrinsic requires a byte pointer");
              const auto& element = p.types().get(input.element);
              require(
                  element.kind == TypeKind::Integer && element.bitWidth == 8,
                  "Print intrinsic requires a byte pointer");
              if (count == 2) {
                const auto& length =
                    p.types().get(p.tree().node(intrinsic.operands[1]).type);
                require(length.kind == TypeKind::Integer &&
                            length.bitWidth == 64 && length.isSigned,
                        "Byte output requires an i64 length");
              }
            } else if (intrinsic.operation == Intrinsic::PrintChar) {
              require(input.kind == TypeKind::Char,
                      "Character output requires a Unicode scalar");
            } else if (intrinsic.operation == Intrinsic::PrintF64) {
              require(input.kind == TypeKind::Float && input.bitWidth == 64,
                      "Floating output requires f64");
            } else {
              const unsigned width =
                  intrinsic.operation == Intrinsic::PrintI32 ? 32 : 64;
              require(input.kind == TypeKind::Integer &&
                          input.bitWidth == width &&
                          input.isSigned ==
                              (intrinsic.operation != Intrinsic::PrintU64),
                      "Integer output has the wrong width or signedness");
            }
          }
          break;
        }
        if (sun::intrinsics::isMemoryIntrinsic(intrinsic.operation)) {
          std::vector<TypeKind> parameters;
          TypeKind result = TypeKind::Void;
          switch (intrinsic.operation) {
            case Intrinsic::Malloc:
              parameters = {TypeKind::Integer};
              result = TypeKind::Pointer;
              break;
            case Intrinsic::Free:
              parameters = {TypeKind::Pointer};
              break;
            case Intrinsic::Memcpy:
            case Intrinsic::Memmove:
              parameters = {TypeKind::Pointer, TypeKind::Pointer,
                            TypeKind::Integer};
              break;
            case Intrinsic::Memset:
            case Intrinsic::StoreI64:
              parameters = {TypeKind::Pointer, TypeKind::Integer,
                            TypeKind::Integer};
              break;
            case Intrinsic::AlignedAlloc:
              parameters = {TypeKind::Integer, TypeKind::Integer};
              result = TypeKind::Pointer;
              break;
            case Intrinsic::PtrOffset:
              parameters = {TypeKind::Pointer, TypeKind::Integer};
              result = TypeKind::Pointer;
              break;
            case Intrinsic::LoadI64:
            case Intrinsic::AlignmentPadding:
              parameters = {TypeKind::Pointer, TypeKind::Integer};
              result = TypeKind::Integer;
              break;
            default:
              break;
          }
          require(intrinsic.operands.size() == parameters.size(),
                  "Memory intrinsic has an invalid operand count");
          for (size_t index = 0; index < parameters.size(); ++index) {
            category(intrinsic.operands[index], ValueCategory::Value);
            const auto& parameter =
                p.types().get(p.tree().node(intrinsic.operands[index]).type);
            require(parameter.kind == parameters[index],
                    "Memory intrinsic has an invalid operand type");
            if (parameter.kind == TypeKind::Integer) {
              const unsigned width =
                  intrinsic.operation == Intrinsic::Memset && index == 1 ? 32
                                                                         : 64;
              require(parameter.isSigned && parameter.bitWidth == width,
                      "Memory intrinsic integer operand has the wrong width or "
                      "signedness");
            }
          }
          const auto& output = p.types().get(n.type);
          require(output.kind == result &&
                      n.category == (result == TypeKind::Void
                                         ? ValueCategory::Statement
                                         : ValueCategory::Value),
                  "Memory intrinsic has an invalid result type or category");
          if (result == TypeKind::Integer) {
            require(output.bitWidth == 64 && output.isSigned,
                    "Memory intrinsic must return i64");
          }
          break;
        }
        require(sun::intrinsics::isBitIntrinsic(intrinsic.operation),
                "Unsupported resolved compiler operation");
        const unsigned width = intrinsic.operation == Intrinsic::BswapU16 ? 16
                               : intrinsic.operation == Intrinsic::BswapU32
                                   ? 32
                                   : 64;
        const auto& result = p.types().get(n.type);
        require(
            n.category == ValueCategory::Value &&
                result.kind == TypeKind::Integer && !result.isSigned &&
                result.bitWidth == width,
            "Bit intrinsic must produce its selected unsigned integer type");
        require(intrinsic.operands.size() ==
                    (intrinsic.operation == Intrinsic::MulHiU64 ? 2 : 1),
                "Bit intrinsic has an invalid operand count");
        for (auto operand : intrinsic.operands) {
          category(operand, ValueCategory::Value);
          require(p.tree().node(operand).type == n.type,
                  "Bit intrinsic operands must match its selected unsigned "
                  "result type");
        }
        break;
      }
      case SemanticNodeKind::TypeTest: {
        const auto& test = static_cast<const TypeTestNode&>(n);
        p.tree().node(test.operand);
        require(n.category == ValueCategory::Value &&
                    p.types().get(n.type).kind == TypeKind::Bool,
                "Type tests must produce a Boolean value");
        break;
      }
      case SemanticNodeKind::TypeQuery: {
        const auto& query = static_cast<const TypeQueryNode&>(n);
        const auto& result = p.types().get(n.type);
        require(n.category == ValueCategory::Value &&
                    result.kind == TypeKind::Integer && result.bitWidth == 64 &&
                    result.isSigned,
                "Type storage query must return i64");
        require(p.types().get(query.queriedType).kind != TypeKind::Void,
                "Type storage query requires a storage type");
        break;
      }
      case SemanticNodeKind::Compare: {
        const auto& op = static_cast<const CompareNode&>(n);
        category(op.left, ValueCategory::Value);
        category(op.right, ValueCategory::Value);
        const auto operand = p.tree().node(op.left).type;
        const auto kind = p.types().get(operand).kind;
        require(
            n.category == ValueCategory::Value &&
                p.types().get(n.type).kind == TypeKind::Bool &&
                (kind == TypeKind::Integer || kind == TypeKind::Bool ||
                 kind == TypeKind::Char || kind == TypeKind::Float ||
                 kind == TypeKind::Pointer || kind == TypeKind::NullPointer ||
                 (kind == TypeKind::Nominal &&
                  p.declarations()
                          .get(p.types().get(operand).declaration)
                          .getKind() == DeclarationKind::Enum)) &&
                p.tree().node(op.right).type == operand,
            "Comparison requires matching scalar operands and a boolean "
            "result");
        switch (op.operation) {
          case ComparisonOperation::FloatEqual:
          case ComparisonOperation::FloatNotEqual:
          case ComparisonOperation::FloatLess:
          case ComparisonOperation::FloatLessEqual:
          case ComparisonOperation::FloatGreater:
          case ComparisonOperation::FloatGreaterEqual:
            require(kind == TypeKind::Float,
                    "Floating comparison requires float operands");
            break;
          case ComparisonOperation::Equal:
          case ComparisonOperation::NotEqual:
          case ComparisonOperation::Less:
          case ComparisonOperation::LessEqual:
          case ComparisonOperation::Greater:
          case ComparisonOperation::GreaterEqual:
            require(kind != TypeKind::Float,
                    "Integer comparison requires integer operands");
            break;
          default:
            require(false, "Unknown comparison predicate");
        }
        break;
      }
      case SemanticNodeKind::Floating: {
        const auto& op = static_cast<const FloatingNode&>(n);
        category(op.left, ValueCategory::Value);
        require(n.category == ValueCategory::Value &&
                    p.types().get(n.type).kind == TypeKind::Float &&
                    p.tree().node(op.left).type == n.type,
                "Floating operation requires matching float values");
        switch (op.operation) {
          case FloatingOperation::Negate:
            require(!op.right, "Floating negation requires one operand");
            break;
          case FloatingOperation::Add:
          case FloatingOperation::Subtract:
          case FloatingOperation::Multiply:
          case FloatingOperation::Divide:
            category(op.right, ValueCategory::Value);
            require(p.tree().node(op.right).type == n.type,
                    "Floating operation requires matching float values");
            break;
          default:
            require(false, "Unknown floating operation");
        }
        break;
      }
      case SemanticNodeKind::IntegerBinary: {
        const auto& op = static_cast<const IntegerBinaryNode&>(n);
        category(op.left, ValueCategory::Value);
        category(op.right, ValueCategory::Value);
        require(n.category == ValueCategory::Value &&
                    (p.types().get(n.type).kind == TypeKind::Integer ||
                     p.types().get(n.type).kind == TypeKind::Bool) &&
                    p.tree().node(op.left).type == n.type &&
                    p.tree().node(op.right).type == n.type,
                "Integer operation requires matching integer values");
        switch (op.operation) {
          case IntegerBinaryOperation::Add:
          case IntegerBinaryOperation::Subtract:
          case IntegerBinaryOperation::SignedDivide:
          case IntegerBinaryOperation::UnsignedDivide:
          case IntegerBinaryOperation::SignedRemainder:
          case IntegerBinaryOperation::UnsignedRemainder:
          case IntegerBinaryOperation::Multiply:
          case IntegerBinaryOperation::And:
          case IntegerBinaryOperation::Or:
          case IntegerBinaryOperation::Xor:
          case IntegerBinaryOperation::ShiftLeft:
          case IntegerBinaryOperation::ShiftRight:
          case IntegerBinaryOperation::LogicalShiftRight:
            break;
          default:
            require(false, "Unknown integer operation");
        }
        break;
      }
      case SemanticNodeKind::Convert: {
        const auto& op = static_cast<const ConvertNode&>(n);
        require(
            !op.retainPointerLifetime ||
                (op.conversionKind == ConversionKind::RawPointerAsReference &&
                 p.tree().node(op.value).kind() == SemanticNodeKind::Load),
            "Only a loaded raw pointer can supply a reference lifetime");
        require(
            !op.method || op.conversionKind == ConversionKind::MethodResultView,
            "Only a method result view selects a method contract");
        if (op.conversionKind == ConversionKind::UpcastInterface) {
          require(
              isInterfaceValue(p, n.type) &&
                  isInterfaceValue(p, p.tree().node(op.value).type) &&
                  implementsInterface(p, p.tree().node(op.value).type, n.type),
              "Interface owner upcast requires a declared ancestor");
          category(op.value, ValueCategory::Value);
          require(n.category == ValueCategory::Value,
                  "Interface owner upcast requires a value");
          break;
        }
        if (op.conversionKind == ConversionKind::PassValue &&
            p.types().get(n.type).kind == TypeKind::Lambda) {
          const auto& source = p.types().get(p.tree().node(op.value).type);
          const auto& target = p.types().get(n.type);
          require(source.kind == TypeKind::Lambda &&
                      source.result == target.result &&
                      source.parameters == target.parameters &&
                      source.canThrow == target.canThrow &&
                      source.requiresUnsafe == target.requiresUnsafe &&
                      (!source.hasRefEnvironment || target.hasRefEnvironment),
                  "Lambda value conversion must preserve its signature and "
                  "environment restrictions");
          category(op.value, ValueCategory::Value);
          require(n.category == ValueCategory::Value,
                  "Lambda conversion requires a value");
          break;
        }
        if (op.conversionKind == ConversionKind::MethodResultView) {
          category(op.value, ValueCategory::Value);
          const auto& method =
              p.declarations().get<FunctionDeclarationRecord>(op.method);
          const auto& signature = p.types().get(method.type);
          require(!signature.parameters.empty(),
                  "Const method result view requires its receiver parameter");
          const auto& receiver = p.types().get(signature.parameters.front());
          require(
              receiver.kind == TypeKind::Reference && !receiver.isMutable &&
                  p.types().get(receiver.element).kind == TypeKind::Nominal &&
                  p.types().get(receiver.element).declaration == method.owner,
              "Const method result view requires its declared immutable "
              "receiver");
          require(
              method.isConstMethod && method.owner &&
                  (p.declarations().get(method.owner).getKind() ==
                       DeclarationKind::Class ||
                   p.declarations().get(method.owner).getKind() ==
                       DeclarationKind::Interface) &&
                  n.category == ValueCategory::Value && !op.integerConversion &&
                  !op.floatingConversion &&
                  (isReadOnlyView(p, p.tree().node(op.value).type, n.type) ||
                   isReadOnlyView(p, n.type, p.tree().node(op.value).type)),
              "Method result view must preserve its const method "
              "representation");
          break;
        }
        if (op.conversionKind == ConversionKind::DereferenceRawPointer) {
          category(op.value, ValueCategory::Value);
          const auto& input = p.types().get(p.tree().node(op.value).type);
          require(n.category == ValueCategory::Value &&
                      input.kind == TypeKind::Pointer &&
                      input.element == n.type && !op.integerConversion &&
                      !op.floatingConversion,
                  "Raw pointer argument read must preserve its selected "
                  "pointee type");
          break;
        }
        if (op.conversionKind == ConversionKind::AddressOf ||
            op.conversionKind == ConversionKind::RawPointerAsReference) {
          const auto& output = p.types().get(n.type);
          const auto& input = p.types().get(p.tree().node(op.value).type);
          const bool address = op.conversionKind == ConversionKind::AddressOf;
          category(op.value,
                   address ? ValueCategory::Storage : ValueCategory::Value);
          require(
              n.category == ValueCategory::Value && !op.integerConversion &&
                  !op.floatingConversion &&
                  (address ? output.kind == TypeKind::Pointer &&
                                 output.element == p.tree().node(op.value).type
                           : input.kind == TypeKind::Pointer &&
                                 output.kind == TypeKind::Reference),
              "Raw address conversion must retain its selected storage type");
          break;
        }
        if (op.conversionKind == ConversionKind::NullToPointer ||
            op.conversionKind == ConversionKind::StaticToRawPointer) {
          category(op.value, ValueCategory::Value);
          const auto& input = p.types().get(p.tree().node(op.value).type);
          const auto& output = p.types().get(n.type);
          require(n.category == ValueCategory::Value &&
                      output.kind == TypeKind::Pointer &&
                      !op.integerConversion && !op.floatingConversion &&
                      (op.conversionKind == ConversionKind::NullToPointer
                           ? input.kind == TypeKind::NullPointer
                           : input.kind == TypeKind::StaticPointer &&
                                 input.element == output.element),
                  "Raw pointer conversion must preserve its selected pointee "
                  "or null value");
          break;
        }
        if (op.conversionKind == ConversionKind::EnumToInteger) {
          category(op.value, ValueCategory::Value);
          const auto& input = p.types().get(p.tree().node(op.value).type);
          require(input.kind == TypeKind::Nominal &&
                      p.declarations().get(input.declaration).getKind() ==
                          DeclarationKind::Enum,
                  "Enum representation conversion requires an enum value");
          const auto& enumeration =
              p.declarations().get<EnumDeclarationRecord>(input.declaration);
          require(n.category == ValueCategory::Value &&
                      n.type == enumeration.underlyingType &&
                      !op.integerConversion && !op.floatingConversion,
                  "Enum representation conversion must retain its declared "
                  "integer type");
          for (auto member : nominalMembers(p, input)) {
            require(p.declarations()
                        .get<VariantDeclarationRecord>(member)
                        .payloadTypes.empty(),
                    "Enum representation conversion cannot discard payloads");
          }
          break;
        }
        const bool takesStorage =
            op.conversionKind == ConversionKind::Borrow ||
            op.conversionKind == ConversionKind::BorrowMutable ||
            op.conversionKind == ConversionKind::ArrayToView ||
            op.conversionKind == ConversionKind::BorrowInterface;
        category(op.value,
                 takesStorage ? ValueCategory::Storage : ValueCategory::Value);
        require(n.category == ValueCategory::Value,
                "Conversion result is not a value");
        if (op.conversionKind == ConversionKind::Borrow ||
            op.conversionKind == ConversionKind::BorrowMutable) {
          const auto& reference = p.types().get(n.type);
          require(reference.kind == TypeKind::Reference &&
                      (reference.element == p.tree().node(op.value).type ||
                       p.acceptsNominalBorrow(p.tree().node(op.value).type,
                                              reference.element)) &&
                      reference.isMutable ==
                          (op.conversionKind == ConversionKind::BorrowMutable),
                  "Borrow must preserve its referent type and mutability");
        }
        if (op.conversionKind == ConversionKind::BorrowInterface) {
          const auto& reference = p.types().get(n.type);
          require(reference.kind == TypeKind::Reference &&
                      isInterfaceValue(p, reference.element) &&
                      (isClassValue(p, p.tree().node(op.value).type) ||
                       isInterfaceValue(p, p.tree().node(op.value).type)) &&
                      implementsInterface(p, p.tree().node(op.value).type,
                                          reference.element),
                  ("Interface borrow requires a declared class conformance: " +
                   p.types().get(p.tree().node(op.value).type).name + " -> " +
                   (reference.element ? p.types().get(reference.element).name
                                      : reference.name))
                      .c_str());
        }
        if (op.conversionKind == ConversionKind::ArrayToView) {
          const auto& reference = p.types().get(n.type);
          require(reference.kind == TypeKind::Reference,
                  "Array view conversion requires a reference result");
          const auto& target = p.types().get(reference.element);
          const auto& source = p.types().get(p.tree().node(op.value).type);
          require(target.kind == TypeKind::Array && target.dimensions.empty() &&
                      source.kind == TypeKind::Array &&
                      !source.dimensions.empty() &&
                      source.element == target.element,
                  "Array view conversion must preserve the element type");
        }
        break;
      }
      case SemanticNodeKind::Evaluate: {
        const auto& evaluation = static_cast<const EvaluateNode&>(n);
        std::set<size_t> bindings;
        for (auto binding : evaluation.bindings) {
          require(p.tree().node(binding).category != ValueCategory::Statement &&
                      bindings.insert(binding.index()).second,
                  "Retained operands must be distinct values or storage");
        }
        if (evaluation.operation) {
          p.tree().node(evaluation.operation);
        }
        category(evaluation.result, ValueCategory::Value);
        require(n.category == ValueCategory::Value &&
                    p.tree().node(evaluation.result).type == n.type,
                "Ordered evaluation must preserve its selected result type");
        break;
      }
      case SemanticNodeKind::FunctionValue: {
        const auto& value = static_cast<const FunctionValueNode&>(n);
        const auto& selected = p.declarations().get(value.function);
        require(selected.getKind() == DeclarationKind::Function &&
                    selected.getType() == n.type &&
                    n.category == ValueCategory::Value &&
                    p.types().get(n.type).kind == TypeKind::Function,
                "Function value requires its selected callable signature");
        break;
      }
      case SemanticNodeKind::Call: {
        const auto& op = static_cast<const CallNode&>(n);
        if (op.usesIndexProtocol) {
          require(
              op.callee && !op.callable && op.arguments.size() == 2 &&
                  (p.declarations().get(op.callee).name == "__index__" ||
                   p.declarations().get(op.callee).name == "__slice__"),
              "Index protocol requires its selected getter and two arguments");
          const auto& receiver =
              p.types().get(p.tree().node(op.arguments.front()).type);
          const auto& indices =
              p.types().get(p.tree().node(op.arguments.back()).type);
          require(
              receiver.kind == TypeKind::Reference &&
                  indices.kind == TypeKind::Reference &&
                  p.types().get(indices.element).kind == TypeKind::Array,
              "Index protocol requires borrowed receiver and index storage");
        }
        if (op.callable) {
          require(!op.callee && !op.interfaceSlot,
                  "Indirect call also selects a direct callee");
          category(op.callable, ValueCategory::Value);
          require(p.tree().node(op.callable).type == op.signature,
                  "Indirect callable signature mismatch");
          const auto& signature = p.types().get(op.signature);
          require((signature.kind == TypeKind::Function ||
                   signature.kind == TypeKind::Lambda) &&
                      signature.parameters.size() == op.arguments.size(),
                  "Indirect call signature mismatch");
          for (size_t i = 0; i < op.arguments.size(); ++i) {
            category(op.arguments[i], ValueCategory::Value);
            require(
                p.tree().node(op.arguments[i]).type == signature.parameters[i],
                "Indirect argument requires an explicit conversion");
          }
        } else {
          arguments(op.callee, op.signature, op.arguments);
          require(p.declarations().get(op.callee).definition !=
                          DefinitionKind::Contract ||
                      op.interfaceSlot,
                  "Interface contracts require dynamic dispatch");
        }
        for (auto field : op.initializedFields) {
          require(
              p.declarations().get(field).getKind() == DeclarationKind::Field,
              "Call initialization effect does not select a field");
        }
        require(n.category == ValueCategory::Value &&
                    n.type == p.types().get(op.signature).result,
                "Call result type or category mismatch");
        if (op.interfaceSlot) {
          const auto& owner =
              p.declarations().get(p.declarations().get(op.callee).owner);
          const auto& members = p.types().get(owner.getType()).members;
          require(owner.getKind() == DeclarationKind::Interface &&
                      *op.interfaceSlot < members.size() &&
                      members[*op.interfaceSlot] == op.callee,
                  "Invalid interface dispatch slot");
        }
        break;
      }
      case SemanticNodeKind::Construct: {
        const auto& op = static_cast<const ConstructNode&>(n);
        const auto& constructed = p.types().get(n.type);
        if (constructed.kind == TypeKind::Array) {
          require(n.category == ValueCategory::Value && !op.constructor &&
                      !op.variant && op.fields.empty() &&
                      !constructed.dimensions.empty() &&
                      constructed.dimensions.front() == op.arguments.size(),
                  "Array construction must supply every element");
          for (auto value : op.arguments) {
            category(value, ValueCategory::Value);
            require(arraySlotType(p, constructed, p.tree().node(value).type),
                    "Array element requires an explicit conversion");
          }
          break;
        }
        require(n.category == ValueCategory::Value &&
                    constructed.kind == TypeKind::Nominal,
                "Construction requires a nominal value");
        if (op.variant) {
          require(!op.constructor && op.fields.empty(),
                  "Enum construction also selects fields or a constructor");
          const auto& variant =
              p.declarations().get<VariantDeclarationRecord>(op.variant);
          require(variant.getKind() == DeclarationKind::Variant &&
                      variant.getType() == n.type &&
                      variant.payloadTypes.size() == op.arguments.size(),
                  "Enum construction has the wrong variant or payload arity");
          for (size_t i = 0; i < op.arguments.size(); ++i) {
            category(op.arguments[i], ValueCategory::Value);
            require(
                p.tree().node(op.arguments[i]).type == variant.payloadTypes[i],
                "Enum payload requires an explicit conversion");
          }
        } else if (op.constructor) {
          require(op.fields.empty(),
                  "Constructor call also contains field literal operands");
          const auto& d = p.declarations().get(op.constructor);
          const auto& signature = p.types().get(d.getType());
          require(
              callable(d.getKind()) && signature.kind == TypeKind::Function &&
                  signature.parameters.size() == op.arguments.size() + 1 &&
                  p.types().get(signature.result).kind == TypeKind::Void,
              "Constructor requires a receiver and matching argument arity");
          const auto& receiver = p.types().get(signature.parameters.front());
          require(receiver.kind == TypeKind::Reference && receiver.isMutable &&
                      receiver.element == n.type &&
                      d.owner == constructed.declaration,
                  "Constructor receiver does not select the constructed "
                  "nominal type");
          for (size_t index = 0; index < op.arguments.size(); ++index) {
            category(op.arguments[index], ValueCategory::Value);
            require(p.tree().node(op.arguments[index]).type ==
                        signature.parameters[index + 1],
                    "Constructor argument requires an explicit conversion");
          }
        } else {
          require(p.declarations().get(constructed.declaration).getKind() ==
                      DeclarationKind::Class,
                  "Field construction requires a class");
          require(op.fields.size() == op.arguments.size(),
                  "Field literal arity mismatch");
          std::set<size_t> fields;
          for (size_t i = 0; i < op.fields.size(); ++i) {
            const auto& field = p.declarations().get(op.fields[i]);
            category(op.arguments[i], ValueCategory::Value);
            require(
                field.getKind() == DeclarationKind::Field &&
                    field.owner == constructed.declaration &&
                    std::find(nominalMembers(p, constructed).begin(),
                              nominalMembers(p, constructed).end(),
                              op.fields[i]) !=
                        nominalMembers(p, constructed).end() &&
                    field.getType() == p.tree().node(op.arguments[i]).type &&
                    fields.insert(op.fields[i].index()).second,
                "Invalid field literal operand");
          }
          for (auto member : nominalMembers(p, constructed)) {
            if (p.declarations().get(member).getKind() ==
                DeclarationKind::Field) {
              require(fields.count(member.index()),
                      "Field literal omits a field");
            }
          }
        }
        break;
      }
      case SemanticNodeKind::Closure: {
        const auto& op = static_cast<const ClosureNode&>(n);
        const auto& function =
            p.declarations().get<CallableDeclarationRecord>(op.function);
        if (op.boundMethod) {
          const auto& method = p.types().get(function.getType());
          const auto& value = p.types().get(n.type);
          require(
              function.getKind() == DeclarationKind::Function &&
                  function.owner &&
                  p.declarations().get(function.owner).getKind() ==
                      DeclarationKind::Class &&
                  method.kind == TypeKind::Function &&
                  value.kind == TypeKind::Lambda && value.hasRefEnvironment &&
                  method.parameters.size() == value.parameters.size() + 1 &&
                  method.result == value.result &&
                  method.canThrow == value.canThrow &&
                  method.requiresUnsafe == value.requiresUnsafe &&
                  std::equal(value.parameters.begin(), value.parameters.end(),
                             method.parameters.begin() + 1) &&
                  op.captures.size() == 1 && !op.environment,
              "Bound method must retain its selected signature and receiver");
          const auto& receiver = p.types().get(method.parameters.front());
          const auto& capture = op.captures.front();
          category(capture.value, ValueCategory::Storage);
          require(n.category == ValueCategory::Value &&
                      receiver.kind == TypeKind::Reference &&
                      receiver.element == p.tree().node(capture.value).type &&
                      capture.declaration == function.parameters.front() &&
                      capture.mode == (receiver.isMutable
                                           ? CaptureMode::BorrowMutable
                                           : CaptureMode::Borrow),
                  "Bound method capture must preserve receiver permissions");
          break;
        }
        require(callable(function.getKind()) &&
                    n.category == ValueCategory::Value &&
                    n.type == function.getType(),
                "Closure type does not match its selected function");
        require(op.captures.size() == function.captures.size(),
                "Closure environment arity mismatch");
        if (op.environment) {
          const auto& anchor = p.declarations().get(op.environment);
          require(anchor.getKind() == DeclarationKind::Variable &&
                      p.types().get(anchor.getType()).kind == TypeKind::Bool,
                  "Closure environment requires a local lifetime anchor");
        }

        for (size_t i = 0; i < op.captures.size(); ++i) {
          const auto& capture = op.captures[i];
          const auto& description = function.captures[i];
          require(capture.declaration == description.declaration,
                  "Closure capture order differs from its environment");
          const auto& value = p.tree().node(capture.value);
          if (capture.mode == CaptureMode::Move) {
            require(p.types().get(n.type).hasRefEnvironment,
                    "Owned capture requires a frame-bound lambda");
          }
          const bool borrowed = capture.mode == CaptureMode::Borrow ||
                                capture.mode == CaptureMode::BorrowMutable;
          category(capture.value,
                   borrowed ? ValueCategory::Storage : ValueCategory::Value);
          if (borrowed) {
            const auto& type = p.types().get(description.type);
            require(type.kind == TypeKind::Reference &&
                        type.element == value.type &&
                        type.isMutable ==
                            (capture.mode == CaptureMode::BorrowMutable) &&
                        p.types().get(n.type).hasRefEnvironment,
                    "Borrowed capture type or environment mismatch");
          } else {
            require(value.type == description.type, "Capture type mismatch");
          }
        }
        break;
      }
      case SemanticNodeKind::Block: {
        const auto& op = static_cast<const BlockNode&>(n);
        for (auto child : op.operations) {
          p.tree().node(child);
        }
        if (n.category == ValueCategory::Storage) {
          require(!op.operations.empty(), "Storage block has no result");
          const auto& result = p.tree().node(op.operations.back());
          require(result.category == ValueCategory::Storage &&
                      result.type == n.type,
                  "Storage block must retain its selected storage type");
        }
        break;
      }
      case SemanticNodeKind::Branch: {
        const auto& op = static_cast<const BranchNode&>(n);
        category(op.condition, ValueCategory::Value);
        require(p.types().get(p.tree().node(op.condition).type).kind ==
                    TypeKind::Bool,
                "Branch condition is not boolean");
        block(op.thenBlock);
        if (op.elseBlock) {
          block(op.elseBlock);
        }
        if (n.category == ValueCategory::Storage) {
          require(bool(op.elseBlock),
                  "Selected storage requires both branch arms");
          for (auto arm : {op.thenBlock, op.elseBlock}) {
            const auto& result = p.tree().node(arm);
            require(result.category == ValueCategory::Storage &&
                        result.type == n.type,
                    "Selected storage arms must preserve the storage type");
          }
        }
        break;
      }
      case SemanticNodeKind::Loop: {
        const auto& op = static_cast<const LoopNode&>(n);
        if (op.condition) {
          category(op.condition, ValueCategory::Value);
          require(p.types().get(p.tree().node(op.condition).type).kind ==
                      TypeKind::Bool,
                  "Loop condition is not boolean");
        }
        block(op.body);
        if (op.step) {
          p.tree().node(op.step);
        }
        break;
      }
      case SemanticNodeKind::Iterate: {
        const auto& op = static_cast<const IterateNode&>(n);
        const auto& protocol = op.protocol;
        const auto& iterable = p.types().get(p.tree().node(op.iterable).type);
        const auto& iterator = p.types().get(protocol.iteratorType);
        require(iterable.kind == TypeKind::Nominal &&
                    iterator.kind == TypeKind::Nominal,
                "Iteration requires nominal container and iterator types");
        if (protocol.factory) {
          const auto& factory = p.declarations().get(protocol.factory);
          const auto& signature = p.types().get(factory.getType());
          auto result = signature.result;
          if (p.types().get(result).kind == TypeKind::Reference) {
            result = p.types().get(result).element;
          }
          require(callable(factory.getKind()) &&
                      factory.owner == iterable.declaration &&
                      result == protocol.iteratorType,
                  "Iteration factory has the wrong owner or result");
        } else {
          require(p.tree().node(op.iterable).type == protocol.iteratorType,
                  "Direct iterator type mismatch");
        }
        const auto& next = p.declarations().get(protocol.next);
        const auto& signature = p.types().get(next.getType());
        require(callable(next.getKind()) &&
                    next.owner == iterator.declaration &&
                    signature.result == protocol.resultType &&
                    signature.parameters.size() == 1,
                "Iteration next method has the wrong signature");
        const auto& container = p.types().get(signature.parameters.front());
        require(container.kind == TypeKind::Reference &&
                    container.element == p.tree().node(op.iterable).type,
                "Iteration next method requires the container by reference");
        auto result = protocol.resultType;
        if (p.types().get(result).kind == TypeKind::Reference) {
          result = p.types().get(result).element;
        }
        const auto& some = p.declarations().get<VariantDeclarationRecord>(
            protocol.someVariant);
        const auto& none = p.declarations().get<VariantDeclarationRecord>(
            protocol.noneVariant);
        const auto& binding = p.declarations().get(op.binding);
        require(some.getKind() == DeclarationKind::Variant &&
                    none.getKind() == DeclarationKind::Variant &&
                    some.getType() == result && none.getType() == result &&
                    protocol.someVariant != protocol.noneVariant &&
                    some.payloadTypes.size() == 1 &&
                    none.payloadTypes.empty() &&
                    (binding.getKind() == DeclarationKind::Binding ||
                     binding.getKind() == DeclarationKind::Variable) &&
                    binding.getType() == some.payloadTypes.front(),
                "Iteration result variants or binding do not match");
        block(op.body);
        break;
      }
      case SemanticNodeKind::Match: {
        const auto& op = static_cast<const MatchNode&>(n);
        category(op.value, ValueCategory::Value);
        bool matchedTrue = false;
        bool matchedFalse = false;
        std::set<uint64_t> enumTags;
        const auto valueType = p.tree().node(op.value).type;
        for (const auto& arm : op.arms) {
          if (arm.kind == PatternKind::Wildcard) {
            break;
          }
          if (arm.kind == PatternKind::Variant ||
              arm.kind == PatternKind::Type) {
            for (auto variant : arm.variants) {
              const auto& selected =
                  p.declarations().get<VariantDeclarationRecord>(variant);
              require(selected.getType() == valueType &&
                          selected.variantTag.has_value(),
                      "Enum pattern selects a variant outside its discriminant "
                      "type");
              enumTags.insert(static_cast<uint64_t>(*selected.variantTag));
            }
          }
          if (arm.kind == PatternKind::Value) {
            const auto* pattern =
                dynamic_cast<const ConstantNode*>(&p.tree().node(arm.pattern));
            if (pattern && pattern->type == valueType &&
                pattern->constantEvalResult) {
              enumTags.insert(pattern->constantEvalResult->bits);
            }
            if (pattern &&
                p.types().get(pattern->type).kind == TypeKind::Bool &&
                pattern->constantEvalResult) {
              matchedTrue |= pattern->constantEvalResult->bits == 1;
              matchedFalse |= pattern->constantEvalResult->bits == 0;
            }
          }
        }
        bool complete = p.types().get(valueType).kind == TypeKind::Bool &&
                        matchedTrue && matchedFalse;
        const auto& discriminant = p.types().get(valueType);
        if (discriminant.kind == TypeKind::Nominal &&
            p.declarations().get(discriminant.declaration).getKind() ==
                DeclarationKind::Enum) {
          const auto& enumeration = p.declarations().get<EnumDeclarationRecord>(
              discriminant.declaration);
          const auto width = p.types().get(enumeration.underlyingType).bitWidth;
          const auto mask =
              width == 64 ? UINT64_MAX : (uint64_t(1) << width) - 1;
          complete = !discriminant.members.empty();
          for (auto member : discriminant.members) {
            const auto& variant =
                p.declarations().get<VariantDeclarationRecord>(member);
            complete &= enumTags.contains(
                static_cast<uint64_t>(*variant.variantTag) & mask);
          }
        }
        if (isClassValue(p, valueType)) {
          complete = std::any_of(
              op.arms.begin(), op.arms.end(),
              [](const auto& arm) { return arm.kind == PatternKind::Type; });
        }
        require(!op.coversAllValues || complete,
                "Finite match coverage requires every declared value");
        for (const auto& arm : op.arms) {
          if (arm.kind == PatternKind::Value) {
            category(arm.pattern, ValueCategory::Value);
            if (arm.test) {
              category(arm.test, ValueCategory::Value);
              require(p.types().get(p.tree().node(arm.test).type).kind ==
                          TypeKind::Bool,
                      "Scalar pattern test must produce a boolean");
            } else {
              require(p.tree().node(arm.pattern).type ==
                          p.tree().node(op.value).type,
                      "Value pattern type mismatch");
            }
          } else {
            origin(arm.origin);
            require(!arm.pattern && !arm.test,
                    "Resolved pattern contains an extra value operand");
          }
          if (arm.kind == PatternKind::Variant ||
              arm.kind == PatternKind::Type) {
            require(arm.kind == PatternKind::Type || !arm.variants.empty(),
                    "Resolved enum pattern has no variants");
            /** Check the reference representation selected for a typed binding.
             */
            auto acceptsBorrow = [&](TypeId source) {
              const auto& binding = p.types().get(arm.bindingType);
              if (binding.kind != TypeKind::Reference) {
                return false;
              }
              const auto& payload = p.types().get(source);
              if (payload.kind == TypeKind::Reference) {
                if (binding.isMutable && !payload.isMutable) {
                  return false;
                }
                source = payload.element;
              }
              return source == binding.element ||
                     (isInterfaceValue(p, binding.element) &&
                      implementsInterface(p, source, binding.element));
            };
            if (arm.kind == PatternKind::Type && isClassValue(p, valueType)) {
              require(arm.variants.empty() && acceptsBorrow(valueType),
                      "Typed class pattern requires a compatible borrow");
            }
            for (auto variantId : arm.variants) {
              const auto& variant =
                  p.declarations().get<VariantDeclarationRecord>(variantId);
              require(variant.getKind() == DeclarationKind::Variant &&
                          variant.getType() == p.tree().node(op.value).type,
                      "Pattern variant belongs to another enum");
              for (const auto& binding : arm.bindings) {
                origin(binding.origin);
                require(
                    binding.payloadIndex < variant.payloadTypes.size() &&
                        (arm.kind == PatternKind::Type
                             ? acceptsBorrow(
                                   variant.payloadTypes[binding.payloadIndex])
                             : variant.payloadTypes[binding.payloadIndex] ==
                                   binding.type),
                    "Pattern payload projection mismatch");
                if (binding.declaration) {
                  const auto& declaration =
                      p.declarations().get(binding.declaration);
                  require(declaration.getKind() == DeclarationKind::Binding &&
                              declaration.getType() == binding.type,
                          "Pattern binding type mismatch");
                }
              }
            }
            if (arm.kind == PatternKind::Type) {
              p.types().get(arm.bindingType);
              require(arm.bindings.size() == 1 &&
                          arm.bindings.front().type == arm.bindingType &&
                          (!arm.bindings.front().declaration ||
                           p.declarations()
                                   .get(arm.bindings.front().declaration)
                                   .getType() == arm.bindingType),
                      "Typed pattern binding mismatch");
            } else {
              require(!arm.bindingType, "Variant pattern has a type filter");
            }
          } else {
            require(arm.variants.empty() && arm.bindings.empty() &&
                        !arm.bindingType,
                    "Value or wildcard pattern has enum metadata");
          }
          block(arm.body);
        }
        break;
      }
      case SemanticNodeKind::Unsafe: {
        const auto& op = static_cast<const UnsafeNode&>(n);
        block(op.body);
        break;
      }
      case SemanticNodeKind::Return: {
        const auto& op = static_cast<const ReturnNode&>(n);
        if (op.value) {
          category(op.value, ValueCategory::Value);
        }
        break;
      }
      case SemanticNodeKind::Throw: {
        const auto& op = static_cast<const ThrowNode&>(n);
        if (op.value) {
          category(op.value, ValueCategory::Value);
          const auto& type = p.types().get(p.tree().node(op.value).type);
          require(type.kind == TypeKind::Nominal &&
                      p.declarations().get(type.declaration).getKind() ==
                          DeclarationKind::Class &&
                      p.declarations()
                          .get<ClassDeclarationRecord>(type.declaration)
                          .isException,
                  "Throw requires a resolved exception payload");
        }
        if (op.rethrowBinding) {
          p.declarations().get(op.rethrowBinding);
        }
        break;
      }
      case SemanticNodeKind::Try: {
        const auto& op = static_cast<const TryNode&>(n);
        block(op.body);
        for (const auto& handler : op.handlers) {
          if (handler.binding) {
            require(p.declarations().get(handler.binding).getKind() ==
                        DeclarationKind::Binding,
                    "Exception handler has an invalid binding");
            const auto& type =
                p.types().get(p.declarations().get(handler.binding).getType());
            require(type.kind == TypeKind::Nominal &&
                        p.declarations().get(type.declaration).getKind() ==
                            DeclarationKind::Class &&
                        p.declarations()
                            .get<ClassDeclarationRecord>(type.declaration)
                            .isException,
                    "Exception handler requires an exception payload type");
          }
          block(handler.body);
        }
        break;
      }
      case SemanticNodeKind::LoopExit: {
        const auto& op = static_cast<const LoopExitNode&>(n);
        require(p.tree().node(op.loop).kind() == SemanticNodeKind::Loop ||
                    p.tree().node(op.loop).kind() == SemanticNodeKind::Iterate,
                "Loop exit does not target a loop");
        break;
      }
    }
  }
  // Evaluation edges must be acyclic; recursive calls and loop exits refer to
  // declarations or targets instead of recursively embedding their bodies.
  std::vector<unsigned char> visited(p.tree_.records_.size(), 0);
  for (size_t root = 0; root < p.tree_.records_.size(); ++root) {
    std::vector<std::pair<size_t, bool>> pending{{root, false}};
    while (!pending.empty()) {
      auto [index, leaving] = pending.back();
      pending.pop_back();
      if (leaving) {
        visited[index] = 2;
        continue;
      }
      if (visited[index] == 2) {
        continue;
      }
      require(visited[index] == 0, "Cyclic semantic evaluation graph");
      visited[index] = 1;
      pending.emplace_back(index, true);
      for (auto child :
           p.tree().children(SemanticNodeId(p.programId_, index + 1))) {
        pending.emplace_back(
            child.checkedIndex(p.programId_, p.tree_.records_.size()), false);
      }
    }
  }
  std::set<size_t> assertions;
  for (auto assertion : p.targetAssertions_) {
    const auto* intrinsic =
        dynamic_cast<const IntrinsicNode*>(&p.tree().node(assertion));
    require(intrinsic && (intrinsic->operation ==
                              sun::intrinsics::Intrinsic::AssertCLayout ||
                          intrinsic->operation ==
                              sun::intrinsics::Intrinsic::AssertCTarget),
            "Module target assertion requires a supported target check");
    require(assertions.insert(assertion.index()).second,
            "Duplicate module target assertion");
  }
  std::set<size_t> initialized;
  for (const auto& init : p.initialization_) {
    const auto& d = p.declarations().get(init.declaration);
    require(d.getKind() == DeclarationKind::Variable &&
                d.definition != DefinitionKind::Foreign &&
                (d.definition != DefinitionKind::Imported ||
                 init.constantEvalResult.has_value()),
            "Initializer does not target a global variable");
    if (d.owner) {
      require(
          p.declarations().get(d.owner).getKind() == DeclarationKind::Module,
          "Runtime initializer targets a local");
    }
    require(bool(init.operation) != init.constantEvalResult.has_value(),
            "Global initialization requires exactly one constant value or "
            "runtime operation");
    if (init.constantEvalResult) {
      validateConstantEvalResult(p, *init.constantEvalResult, d.getType());
      require(init.startupReason.empty() && !init.refusalOrigin,
              "Constant value carries a startup refusal");
    } else {
      block(init.operation);
    }
    require(init.startupReason.empty() == !init.refusalOrigin,
            "Startup refusal lacks its message or source");
    if (init.refusalOrigin) {
      origin(*init.refusalOrigin);
    }
    for (auto dependency : init.dependencies) {
      p.declarations().get(dependency);
      require(initialized.count(dependency.index()) != 0,
              "Global initializer precedes its dependency");
    }
    require(initialized.insert(init.declaration.index()).second,
            "Global initialized more than once");
  }
}

}  // namespace sun::semantic_analysis::program
