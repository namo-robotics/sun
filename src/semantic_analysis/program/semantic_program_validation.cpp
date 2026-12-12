/** @file Validates completed semantic storage before publication. */
#include <algorithm>
#include <set>

#include "semantic_analysis/program/semantic_program_builder.h"
#include "serialization/ast_deserializer.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Local publication checks. */
namespace {
/** Report a broken publication contract through the compiler diagnostic path.
 */
void require(bool condition, const char* message) {
  if (!condition) {
    support::logAndThrowError(message);
  }
}

/** Recognize declarations which may be selected as callable targets. */
bool callable(DeclarationKind kind) {
  return kind == DeclarationKind::Function || kind == DeclarationKind::Lambda;
}

/** Check lifetime references without treating names as part of type identity.
 */
void validateLifetime(const SemanticProgram& p,
                      const LifetimeContract& contract, DeclarationId context) {
  const auto use = [&](const LifetimeUse& value) {
    require(bool(value.parameter) == (value.kind == LifetimeKind::Parameter),
            "Lifetime parameter and kind disagree");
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

/** Validate exact constant bits and recursively check array shape and element
 * types. */
void validateConstantEvalResult(const SemanticProgram& p,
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
      bool found = false;
      for (auto member : type.members) {
        const auto& memberRecord = p.declarations().get(member);
        if (memberRecord.getKind() != DeclarationKind::Variant) {
          continue;
        }
        const auto& variant =
            p.declarations().get<VariantDeclarationRecord>(member);
        require(variant.payloadTypes.empty(),
                "Enum value has payload variants");
        found |= variant.variantTag &&
                 static_cast<uint32_t>(*variant.variantTag) == result.bits;
      }
      require(found, "Enum value has an unknown tag");
      width = 32;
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
        require(false, "Retained template is missing an expression operand");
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

void SemanticProgramBuilder::validate() const {
  const auto& p = active();
  for (const auto* states : {&nodes_, &types_, &declarations_}) {
    for (auto state : *states) {
      require(state == RecordState::Complete,
              "Cannot publish incomplete or failed semantic records");
    }
  }
  // Identity dependencies must terminate even when no artifact ID was supplied.
  // Nominal member recursion is allowed: members are not identity inputs.
  std::vector<unsigned char> identityVisits(
      types_.size() + declarations_.size(), 0);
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
            type.parameters.size() == args.size(),
        "Call arguments do not match resolved signature");
    for (size_t i = 0; i < args.size(); ++i) {
      category(args[i], ValueCategory::Value);
      require(p.tree().node(args[i]).type == type.parameters[i],
              "Call argument requires an explicit conversion");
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
                             !t.requiresUnsafe),
            "Noncallable type has signature metadata");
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
      std::set<int64_t> tags;
      for (auto member : t.members) {
        const auto& declaration = p.declarations().get(member);
        const auto* variant =
            dynamic_cast<const VariantDeclarationRecord*>(&declaration);
        if (variant && variant->variantTag) {
          require(tags.insert(*variant->variantTag).second,
                  "Duplicate enum variant tag");
        }
        require(p.declarations().get(member).owner == t.declaration,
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
  for (size_t i = 0; i < p.declarations_.records_.size(); ++i) {
    const auto& d = *p.declarations_.records_[i];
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
    for (const auto& o : d.origins) {
      origin(o);
    }
    require(!d.origins.empty() || d.definition == DefinitionKind::Imported,
            "Source declaration has no source origin");
    if (d.persistentId) {
      require(!d.persistentId->empty() &&
                  persistentIds.insert(*d.persistentId).second,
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
    if (callable(d.getKind())) {
      require(d.definition != DefinitionKind::Data,
              "Source callable lacks an executable or template definition");
    }
    require(d.generic.has_value() == (d.definition == DefinitionKind::Template),
            "Template definition and retained source disagree");
    if (const auto* typed = dynamic_cast<const TypedDeclarationRecord*>(&d)) {
      validateLifetime(p, typed->lifetimes, DeclarationId(p.programId_, i + 1));
    }
    if (const auto* scoped = dynamic_cast<const ScopedDeclarationRecord*>(&d)) {
      for (auto lifetime : scoped->lifetimeParameters) {
        const auto& parameter = p.declarations().get(lifetime);
        require(parameter.getKind() == DeclarationKind::LifetimeParameter &&
                    parameter.owner == DeclarationId(p.programId_, i + 1),
                "Declared lifetime has the wrong owner or kind");
      }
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
                      value.owner == DeclarationId(p.programId_, i + 1) &&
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
    if (const auto* variant =
            dynamic_cast<const VariantDeclarationRecord*>(&d)) {
      const auto& owner = p.declarations().get(d.owner);
      require(owner.getKind() == DeclarationKind::Enum &&
                  d.getType() == owner.getType() && variant->variantTag,
              "Enum variant lacks its owner, type or resolved tag");
      const auto& members = p.types().get(owner.getType()).members;
      require(std::find(members.begin(), members.end(),
                        DeclarationId(p.programId_, i + 1)) != members.end(),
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
      require(d.persistentId ==
                  readyPersistentId(DeclarationId(p.programId_, i + 1)),
              "Stored specialization persistent ID disagrees with its inputs");
      const auto& s = *d.specialization;
      const auto& generic = p.declarations().get(s.origin);
      require(generic.definition == DefinitionKind::Template,
              "Specialization origin is not a template");
      require(s.origin != DeclarationId(p.programId_, i + 1),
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
        const auto& previous = p.declarations_.records_[j]->specialization;
        require(!previous || *previous != s,
                "Duplicate semantic specialization");
      }
    }
    std::set<size_t> owners{i + 1};
    for (auto owner = d.owner; owner;
         owner = p.declarations().get(owner).owner) {
      require(owners.insert(owner.index()).second,
              "Cyclic declaration ownership");
    }
  }
  for (const auto& stored : p.tree_.records_) {
    const auto& n = *stored;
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
                    std::find(base.members.begin(), base.members.end(),
                              op.field) != base.members.end(),
                "Selected field is not a member of its base");
        require(
            n.category == ValueCategory::Storage && n.type == field.getType(),
            "Field projection type or category mismatch");
        break;
      }
      case SemanticNodeKind::Index: {
        const auto& op = static_cast<const IndexNode&>(n);
        category(op.base, ValueCategory::Storage);
        category(op.index, ValueCategory::Value);
        require(p.types().get(p.tree().node(op.index).type).kind ==
                    TypeKind::Integer,
                "Index is not an integer");
        require(
            n.category == ValueCategory::Storage &&
                n.type == p.types().get(p.tree().node(op.base).type).element,
            "Index projection type or category mismatch");
        break;
      }
      case SemanticNodeKind::Assign: {
        const auto& op = static_cast<const AssignNode&>(n);
        category(op.storage, ValueCategory::Storage);
        category(op.value, ValueCategory::Value);
        require(
            n.category == ValueCategory::Statement &&
                p.tree().node(op.storage).type == p.tree().node(op.value).type,
            "Assignment requires an explicit conversion");
        break;
      }
      case SemanticNodeKind::Convert: {
        const auto& op = static_cast<const ConvertNode&>(n);
        const bool takesStorage =
            op.conversionKind == ConversionKind::Borrow ||
            op.conversionKind == ConversionKind::BorrowMutable ||
            op.conversionKind == ConversionKind::ArrayToView;
        category(op.value,
                 takesStorage ? ValueCategory::Storage : ValueCategory::Value);
        require(n.category == ValueCategory::Value,
                "Conversion result is not a value");
        break;
      }
      case SemanticNodeKind::Call: {
        const auto& op = static_cast<const CallNode&>(n);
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
          arguments(op.constructor, d.getType(), op.arguments);
          require(
              d.owner == constructed.declaration,
              "Constructor does not belong to the constructed nominal type");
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
                    std::find(constructed.members.begin(),
                              constructed.members.end(),
                              op.fields[i]) != constructed.members.end() &&
                    field.getType() == p.tree().node(op.arguments[i]).type &&
                    fields.insert(op.fields[i].index()).second,
                "Invalid field literal operand");
          }
          for (auto member : constructed.members) {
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
        require(callable(function.getKind()) &&
                    n.category == ValueCategory::Value &&
                    n.type == function.getType(),
                "Closure type does not match its selected function");
        require(op.captures.size() == function.captures.size(),
                "Closure environment arity mismatch");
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
          require(
              callable(factory.getKind()) &&
                  factory.owner == iterable.declaration &&
                  std::find(iterable.members.begin(), iterable.members.end(),
                            protocol.factory) != iterable.members.end() &&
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
                    std::find(iterator.members.begin(), iterator.members.end(),
                              protocol.next) != iterator.members.end() &&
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
        for (const auto& arm : op.arms) {
          if (arm.kind == PatternKind::Value) {
            category(arm.pattern, ValueCategory::Value);
            require(
                p.tree().node(arm.pattern).type == p.tree().node(op.value).type,
                "Value pattern type mismatch");
          } else {
            origin(arm.origin);
            require(!arm.pattern,
                    "Resolved pattern contains an extra value operand");
          }
          if (arm.kind == PatternKind::Variant ||
              arm.kind == PatternKind::Type) {
            require(!arm.variants.empty(),
                    "Resolved enum pattern has no variants");
            for (auto variantId : arm.variants) {
              const auto& variant =
                  p.declarations().get<VariantDeclarationRecord>(variantId);
              require(variant.getKind() == DeclarationKind::Variant &&
                          variant.getType() == p.tree().node(op.value).type,
                      "Pattern variant belongs to another enum");
              for (const auto& binding : arm.bindings) {
                origin(binding.origin);
                require(binding.payloadIndex < variant.payloadTypes.size() &&
                            variant.payloadTypes[binding.payloadIndex] ==
                                binding.type,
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
                          arm.bindings.front().type == arm.bindingType,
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
        category(op.value, ValueCategory::Value);
        break;
      }
      case SemanticNodeKind::Try: {
        const auto& op = static_cast<const TryNode&>(n);
        block(op.body);
        for (const auto& handler : op.handlers) {
          require(p.declarations().get(handler.binding).getKind() ==
                      DeclarationKind::Binding,
                  "Exception handler lacks a binding");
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
  std::set<size_t> initialized;
  for (const auto& init : p.initialization_) {
    const auto& d = p.declarations().get(init.declaration);
    require(d.getKind() == DeclarationKind::Variable &&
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
