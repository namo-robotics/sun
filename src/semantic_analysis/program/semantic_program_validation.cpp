/** @file Validates completed semantic storage before publication. */
#include <algorithm>
#include <set>
#include <type_traits>

#include "semantic_analysis/program/semantic_node_visitor.h"
#include "semantic_analysis/program/semantic_program_builder.h"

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

}  // namespace

void SemanticProgramBuilder::validate() const {
  const auto& p = active();
  for (const auto* states : {&nodes_, &types_, &declarations_}) {
    for (auto state : *states) {
      require(state == RecordState::Complete,
              "Cannot publish incomplete or failed semantic records");
    }
  }
  const auto origin = [&](const SourceOrigin& o) {
    p.source(o.syntax);
    if (o.instance) {
      p.declarations().get(o.instance);
    }
  };
  const auto category = [&](NodeId id, ValueCategory expected) {
    require(p.tree().node(id).category == expected,
            "Semantic operand has the wrong value category");
  };
  const auto block = [&](NodeId id) {
    require(dynamic_cast<const BlockNode*>(&p.tree().node(id)) != nullptr,
            "Expected a structured semantic block");
  };
  const auto arguments = [&](DeclarationId callee, TypeId signature,
                             const std::vector<NodeId>& args) {
    const auto& declaration = p.declarations().get(callee);
    require(callable(declaration.kind), "Selected callee is not callable");
    require(declaration.type == signature,
            "Call signature does not match selected callee");
    const auto& type = p.types().get(signature);
    require(type.kind == TypeKind::Function &&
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
    if (t.alignment) {
      require(*t.alignment && !(*t.alignment & (*t.alignment - 1)),
              "Invalid semantic alignment");
    }
    if (t.kind == TypeKind::Nominal) {
      const auto& d = p.declarations().get(t.declaration);
      require(d.kind == DeclarationKind::Class ||
                  d.kind == DeclarationKind::Enum ||
                  d.kind == DeclarationKind::Interface,
              "Nominal type has the wrong declaration kind");
      require(d.type == p.identity_.make<TypeTag>(typeIndex + 1),
              "Nominal declaration and type disagree");
      for (auto member : t.members) {
        require(p.declarations().get(member).owner == t.declaration,
                "Nominal member has another owner");
      }
    }
    if (t.kind == TypeKind::Reference || t.kind == TypeKind::Pointer ||
        t.kind == TypeKind::Array) {
      p.types().get(t.element);
    }
    if (t.kind == TypeKind::Array) {
      require(!t.dimensions.empty(), "Array dimensions are unresolved");
    }
    if (t.kind == TypeKind::Function) {
      p.types().get(t.result);
    }
  }
  std::set<semantic_analysis::PortableDeclarationKey> portable;
  for (size_t i = 0; i < p.declarations_.records_.size(); ++i) {
    const auto& d = p.declarations_.records_[i];
    if (d.owner) {
      p.declarations().get(d.owner);
    }
    if (d.module) {
      require(p.declarations().get(d.module).kind == DeclarationKind::Module,
              "Declaration module is not a module");
    }
    if (d.type) {
      p.types().get(d.type);
    }
    if (d.body) {
      block(d.body);
    }
    for (const auto& o : d.origins) {
      origin(o);
    }
    require(!d.origins.empty() || d.definition == DefinitionKind::Imported,
            "Source declaration has no source origin");
    if (d.portableKey) {
      require(!d.portableKey->empty() && portable.insert(*d.portableKey).second,
              "Duplicate or empty portable declaration identity");
    }
    if (callable(d.kind) && d.definition != DefinitionKind::Template) {
      require(p.types().get(d.type).kind == TypeKind::Function,
              "Callable signature is incomplete");
    }
    if (d.kind != DeclarationKind::Module &&
        d.kind != DeclarationKind::LifetimeParameter &&
        d.definition != DefinitionKind::Template && !callable(d.kind)) {
      p.types().get(d.type);
    }
    if (d.definition == DefinitionKind::Executable) {
      require(callable(d.kind), "Executable declaration is not callable");
      block(d.body);
    }
    if (callable(d.kind)) {
      require(d.definition != DefinitionKind::Data,
              "Source callable lacks an executable or template definition");
    }
    require(d.generic.has_value() == (d.definition == DefinitionKind::Template),
            "Template definition and retained source disagree");
    if (d.generic) {
      require(!d.generic->serializedSyntax.empty(),
              "Generic template source is missing");
      for (auto binding : d.generic->environment) {
        p.declarations().get(binding);
      }
      require(!d.body, "Generic template cannot contain an executable body");
    }
    if (d.specialization) {
      const auto& s = *d.specialization;
      const auto& generic = p.declarations().get(s.origin);
      require(generic.definition == DefinitionKind::Template,
              "Specialization origin is not a template");
      require(s.origin != p.identity_.make<DeclarationTag>(i + 1),
              "Specialization cannot be its own origin");
      require(d.kind == generic.kind,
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
        const auto& previous = p.declarations_.records_[j].specialization;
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
    visitNode(n, [&](const auto& op) {
      /** Select validation rules for the concrete resolved operation. */
      using T = std::decay_t<decltype(op)>;
      if constexpr (std::is_same_v<T, ConstantNode>) {
        require(!op.spelling.empty(), "Constant value is missing");
        require(n.category == ValueCategory::Value, "Constant is not a value");
      } else if constexpr (std::is_same_v<T, StorageNode>) {
        const auto& d = p.declarations().get(op.declaration);
        require(d.kind == DeclarationKind::Variable ||
                    d.kind == DeclarationKind::Reference ||
                    d.kind == DeclarationKind::Parameter ||
                    d.kind == DeclarationKind::Binding,
                "Storage reference does not select storage");
        require(n.category == ValueCategory::Storage && n.type == d.type,
                "Storage type or category mismatch");
      } else if constexpr (std::is_same_v<T, LoadNode>) {
        category(op.storage, ValueCategory::Storage);
        require(n.category == ValueCategory::Value &&
                    n.type == p.tree().node(op.storage).type,
                "Load type or category mismatch");
      } else if constexpr (std::is_same_v<T, FieldNode>) {
        category(op.base, ValueCategory::Storage);
        const auto& field = p.declarations().get(op.field);
        const auto& base = p.types().get(p.tree().node(op.base).type);
        require(field.kind == DeclarationKind::Field &&
                    field.owner == base.declaration &&
                    std::find(base.members.begin(), base.members.end(),
                              op.field) != base.members.end(),
                "Selected field is not a member of its base");
        require(n.category == ValueCategory::Storage && n.type == field.type,
                "Field projection type or category mismatch");
      } else if constexpr (std::is_same_v<T, IndexNode>) {
        category(op.base, ValueCategory::Storage);
        category(op.index, ValueCategory::Value);
        require(p.types().get(p.tree().node(op.index).type).kind ==
                    TypeKind::Integer,
                "Index is not an integer");
        require(
            n.category == ValueCategory::Storage &&
                n.type == p.types().get(p.tree().node(op.base).type).element,
            "Index projection type or category mismatch");
      } else if constexpr (std::is_same_v<T, AssignNode>) {
        category(op.storage, ValueCategory::Storage);
        category(op.value, ValueCategory::Value);
        require(
            n.category == ValueCategory::Statement &&
                p.tree().node(op.storage).type == p.tree().node(op.value).type,
            "Assignment requires an explicit conversion");
      } else if constexpr (std::is_same_v<T, ConvertNode>) {
        const bool takesStorage = op.kind == ConversionKind::Borrow ||
                                  op.kind == ConversionKind::BorrowMutable ||
                                  op.kind == ConversionKind::ArrayToView;
        category(op.value,
                 takesStorage ? ValueCategory::Storage : ValueCategory::Value);
        require(n.category == ValueCategory::Value,
                "Conversion result is not a value");
      } else if constexpr (std::is_same_v<T, CallNode>) {
        arguments(op.callee, op.signature, op.arguments);
        require(n.category == ValueCategory::Value &&
                    n.type == p.types().get(op.signature).result,
                "Call result type or category mismatch");
        if (op.interfaceSlot) {
          const auto& owner =
              p.declarations().get(p.declarations().get(op.callee).owner);
          const auto& members = p.types().get(owner.type).members;
          require(owner.kind == DeclarationKind::Interface &&
                      *op.interfaceSlot < members.size() &&
                      members[*op.interfaceSlot] == op.callee,
                  "Invalid interface dispatch slot");
        }
      } else if constexpr (std::is_same_v<T, ConstructNode>) {
        const auto& d = p.declarations().get(op.constructor);
        arguments(op.constructor, d.type, op.arguments);
        const auto& constructed = p.types().get(n.type);
        require(n.category == ValueCategory::Value &&
                    constructed.kind == TypeKind::Nominal &&
                    d.owner == constructed.declaration,
                "Constructor does not belong to the constructed nominal type");
      } else if constexpr (std::is_same_v<T, ClosureNode>) {
        const auto& function = p.declarations().get(op.function);
        require(callable(function.kind) && n.category == ValueCategory::Value &&
                    n.type == function.type,
                "Closure type does not match its selected function");
        for (const auto& capture : op.captures) {
          p.declarations().get(capture.declaration);
          p.tree().node(capture.value);
        }
      } else if constexpr (std::is_same_v<T, BlockNode>) {
        for (auto child : op.operations) {
          p.tree().node(child);
        }
      } else if constexpr (std::is_same_v<T, BranchNode>) {
        category(op.condition, ValueCategory::Value);
        require(p.types().get(p.tree().node(op.condition).type).kind ==
                    TypeKind::Bool,
                "Branch condition is not boolean");
        block(op.thenBlock);
        if (op.elseBlock) {
          block(op.elseBlock);
        }
      } else if constexpr (std::is_same_v<T, LoopNode>) {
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
      } else if constexpr (std::is_same_v<T, MatchNode>) {
        category(op.value, ValueCategory::Value);
        for (const auto& arm : op.arms) {
          p.tree().node(arm.pattern);
          block(arm.body);
        }
      } else if constexpr (std::is_same_v<T, UnsafeNode>) {
        block(op.body);
      } else if constexpr (std::is_same_v<T, ReturnNode>) {
        if (op.value) {
          category(op.value, ValueCategory::Value);
        }
      } else if constexpr (std::is_same_v<T, ThrowNode>) {
        category(op.value, ValueCategory::Value);
      } else if constexpr (std::is_same_v<T, TryNode>) {
        block(op.body);
        for (const auto& handler : op.handlers) {
          require(p.declarations().get(handler.binding).kind ==
                      DeclarationKind::Binding,
                  "Exception handler lacks a binding");
          block(handler.body);
        }
      } else if constexpr (std::is_same_v<T, LoopExitNode>) {
        require(
            dynamic_cast<const LoopNode*>(&p.tree().node(op.loop)) != nullptr,
            "Loop exit does not target a loop");
      }
    });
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
           p.tree().children(p.identity_.make<NodeTag>(index + 1))) {
        pending.emplace_back(
            p.identity_.checked(child, p.tree_.records_.size()), false);
      }
    }
  }
  std::set<size_t> initialized;
  for (const auto& init : p.initialization_) {
    const auto& d = p.declarations().get(init.declaration);
    require(d.kind == DeclarationKind::Variable &&
                d.definition != DefinitionKind::Imported,
            "Runtime initializer does not target a source global");
    if (d.owner) {
      require(p.declarations().get(d.owner).kind == DeclarationKind::Module,
              "Runtime initializer targets a local");
    }
    block(init.operation);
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
