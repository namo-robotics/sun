/** @file Completes ownership effects while constructing semantic units. */
#include "semantic_analysis/program/builder/ownership_effects.h"

#include <cstddef>
#include <map>
#include <set>

#include "intrinsics/intrinsic.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declarations/records/callable_declaration_record.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/assign_node.h"
#include "semantic_analysis/program/nodes/block_node.h"
#include "semantic_analysis/program/nodes/branch_node.h"
#include "semantic_analysis/program/nodes/call_node.h"
#include "semantic_analysis/program/nodes/capture_mode.h"
#include "semantic_analysis/program/nodes/closure_node.h"
#include "semantic_analysis/program/nodes/construct_node.h"
#include "semantic_analysis/program/nodes/conversion_kind.h"
#include "semantic_analysis/program/nodes/convert_node.h"
#include "semantic_analysis/program/nodes/evaluate_node.h"
#include "semantic_analysis/program/nodes/field_node.h"
#include "semantic_analysis/program/nodes/index_node.h"
#include "semantic_analysis/program/nodes/intrinsic_node.h"
#include "semantic_analysis/program/nodes/load_node.h"
#include "semantic_analysis/program/nodes/match_node.h"
#include "semantic_analysis/program/nodes/materialize_node.h"
#include "semantic_analysis/program/nodes/raw_memory_node.h"
#include "semantic_analysis/program/nodes/return_node.h"
#include "semantic_analysis/program/nodes/semantic_node_kind.h"
#include "semantic_analysis/program/nodes/storage_node.h"
#include "semantic_analysis/program/nodes/throw_node.h"
#include "semantic_analysis/program/nodes/unsafe_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
/** Implementation details for resolving ownership uses before publication. */
namespace {
/** Resolves which aggregate results move and which calls finish cleanup.
 * For example, returning an enum payload also consumes the enclosing match's
 * input. This describes operation behavior; loan and lifetime validity remain
 * the responsibility of borrow checking.
 */
class OwnershipEffects {
  const SemanticUnit& program_;
  std::set<size_t>& transfers_;
  std::set<size_t>& cleanup_;
  std::map<size_t, SemanticNodeId> payloadInputs_;
  std::set<size_t> borrowedCaptures_;

 public:
  /** Bind construction output to its complete operation and type tables. */
  OwnershipEffects(const SemanticUnit& program, std::set<size_t>& transfers,
                   std::set<size_t>& cleanup)
      : program_(program), transfers_(transfers), cleanup_(cleanup) {}

  /** Resolve effects from explicit consuming operands and payload uses.
   * For example, passing an owned array transfers it to the callee; moving a
   * match payload also transfers the matched value. Only construction metadata
   * changes; this method does not validate loans or lifetimes.
   */
  void complete() {
    for (auto id : program_.declarations().ids()) {
      const auto* callable = dynamic_cast<const CallableDeclarationRecord*>(
          &program_.declarations().getDefinedRecord(id));
      if (!callable) {
        continue;
      }
      const auto body = program_.getCallableBody(id);
      if (!body) {
        continue;
      }
      std::set<size_t> captures;
      for (const auto& capture : callable->captures) {
        if (program_.types().getTypeRecord(capture.type).kind ==
                TypeKind::Reference &&
            program_.types()
                    .getTypeRecord(program_.declarations()
                                       .getDefinedRecord(capture.declaration)
                                       .getType())
                    .kind != TypeKind::Reference) {
          captures.insert(capture.declaration.index());
        }
      }
      if (!captures.empty()) {
        std::set<size_t> visited;
        retainBorrowedCaptures(body, captures, visited);
      }
    }
    for (auto id : program_.tree().ids()) {
      if (const auto* match =
              dynamic_cast<const MatchNode*>(&program_.tree().node(id))) {
        for (const auto& arm : match->arms) {
          for (const auto& binding : arm.bindings) {
            if (binding.declaration && owns(binding.type)) {
              payloadInputs_.emplace(binding.declaration.index(), match->value);
            }
          }
        }
      }
    }
    for (auto id : program_.tree().ids()) {
      const auto& node = program_.tree().node(id);
      switch (node.kind()) {
        case SemanticNodeKind::Materialize:
          consume(static_cast<const MaterializeNode&>(node).value);
          break;
        case SemanticNodeKind::Assign:
          consume(static_cast<const AssignNode&>(node).value);
          break;
        case SemanticNodeKind::Return:
          consume(static_cast<const ReturnNode&>(node).value);
          break;
        case SemanticNodeKind::Throw:
          consume(static_cast<const ThrowNode&>(node).value);
          break;
        case SemanticNodeKind::RawMemory: {
          const auto& access = static_cast<const RawMemoryNode&>(node);
          if (access.storedValue && !borrowedStorage(access.storedValue)) {
            consume(access.storedValue);
          }
          break;
        }
        case SemanticNodeKind::Intrinsic: {
          const auto& intrinsic = static_cast<const IntrinsicNode&>(node);
          if (intrinsic.operation == sun::intrinsics::Intrinsic::Spawn) {
            for (auto argument : intrinsic.operands) {
              consume(argument);
            }
          }
          break;
        }
        case SemanticNodeKind::Convert: {
          const auto& conversion = static_cast<const ConvertNode&>(node);
          if (conversion.conversionKind == ConversionKind::UpcastInterface) {
            consume(conversion.value);
          }
          break;
        }
        case SemanticNodeKind::Construct:
          for (auto argument :
               static_cast<const ConstructNode&>(node).arguments) {
            consume(argument);
          }
          break;
        case SemanticNodeKind::Closure:
          for (const auto& capture :
               static_cast<const ClosureNode&>(node).captures) {
            if (capture.mode == CaptureMode::Move) {
              consume(capture.value);
            }
          }
          break;
        case SemanticNodeKind::Call: {
          const auto& call = static_cast<const CallNode&>(node);
          for (auto argument : call.arguments) {
            consume(argument);
          }
          if (call.callee) {
            const auto& callee =
                program_.declarations().getDefinedRecord(call.callee);
            if (callee.owner &&
                program_.declarations()
                        .getDefinedRecord(callee.owner)
                        .getKind() == DeclarationKind::Class &&
                program_.declarations()
                        .getDefinedRecord<ClassDeclarationRecord>(callee.owner)
                        .destructor == call.callee) {
              cleanup_.insert(id.index());
            }
          }
          break;
        }
        case SemanticNodeKind::Branch: {
          const auto& branch = static_cast<const BranchNode&>(node);
          if (node.category == ValueCategory::Value) {
            consume(branch.thenBlock);
            consume(branch.elseBlock);
          }
          break;
        }
        case SemanticNodeKind::Match:
          if (node.category == ValueCategory::Value) {
            for (const auto& arm : static_cast<const MatchNode&>(node).arms) {
              consume(arm.body);
            }
          }
          break;
        default:
          break;
      }
    }
  }

 private:
  /** Identify storage nodes that access an enclosing owner by borrowed capture.
   */
  void retainBorrowedCaptures(SemanticNodeId id,
                              const std::set<size_t>& captures,
                              std::set<size_t>& visited) {
    if (!id || !visited.insert(id.index()).second) {
      return;
    }
    const auto& node = program_.tree().node(id);
    if (const auto* storage = dynamic_cast<const StorageNode*>(&node);
        storage && captures.contains(storage->declaration.index())) {
      borrowedCaptures_.insert(id.index());
    }
    for (auto child : node.children()) {
      retainBorrowedCaptures(child, captures, visited);
    }
  }

  /** Report whether a result owns aggregate storage rather than an array view.
   */
  bool owns(TypeId type) const {
    const auto& record = program_.types().getTypeRecord(type);
    return isAggregateValue(program_, type) &&
           (record.kind != TypeKind::Array || !record.dimensions.empty());
  }

  /** Find the declaration projected by a storage expression, if any.
   * For example, a field projection retains its containing local's identity.
   * @param id Storage operation to follow through projections.
   * @return The root declaration, or an absent ID for temporary storage.
   */
  DeclarationId storageRoot(SemanticNodeId id) const {
    const auto& node = program_.tree().node(id);
    switch (node.kind()) {
      case SemanticNodeKind::Storage:
        return static_cast<const StorageNode&>(node).declaration;
      case SemanticNodeKind::Field:
        return storageRoot(static_cast<const FieldNode&>(node).base);
      case SemanticNodeKind::Index:
        return storageRoot(static_cast<const IndexNode&>(node).base);
      case SemanticNodeKind::Unsafe:
        return storageRoot(static_cast<const UnsafeNode&>(node).body);
      default:
        return {};
    }
  }

  /** Report whether an unsafe store reads aggregate bytes through a reference.
   * For example, storing an array read through a reference copies borrowed
   * bytes.
   * @param id Storage or transparent value wrapper to inspect.
   * @return Whether access passes through a reference or borrowed capture.
   */
  bool borrowedStorage(SemanticNodeId id) const {
    const auto& node = program_.tree().node(id);
    switch (node.kind()) {
      case SemanticNodeKind::Storage:
        return borrowedCaptures_.contains(id.index());
      case SemanticNodeKind::Load:
        return borrowedStorage(static_cast<const LoadNode&>(node).storage);
      case SemanticNodeKind::Evaluate:
        return borrowedStorage(static_cast<const EvaluateNode&>(node).result);
      case SemanticNodeKind::Block: {
        const auto& operations = static_cast<const BlockNode&>(node).operations;
        return !operations.empty() && borrowedStorage(operations.back());
      }
      case SemanticNodeKind::Dereference:
        return true;
      case SemanticNodeKind::Field:
        return borrowedStorage(static_cast<const FieldNode&>(node).base);
      case SemanticNodeKind::Index:
        return borrowedStorage(static_cast<const IndexNode&>(node).base);
      case SemanticNodeKind::Unsafe:
        return borrowedStorage(static_cast<const UnsafeNode&>(node).body);
      default:
        return false;
    }
  }

  /** Mark a consumed result and propagate through transparent result wrappers.
   * For example, returning a payload binding also consumes its match input.
   * @param id Result consumed by a semantic use, or an absent ID for no value.
   */
  void consume(SemanticNodeId id) {
    if (!id) {
      return;
    }
    const auto& node = program_.tree().node(id);
    if (!owns(node.type) || !transfers_.insert(id.index()).second) {
      return;
    }
    switch (node.kind()) {
      case SemanticNodeKind::Load: {
        const auto root =
            storageRoot(static_cast<const LoadNode&>(node).storage);
        if (root) {
          if (auto match = payloadInputs_.find(root.index());
              match != payloadInputs_.end()) {
            consume(match->second);
          }
        }
        break;
      }
      case SemanticNodeKind::Convert: {
        const auto& conversion = static_cast<const ConvertNode&>(node);
        if (conversion.conversionKind == ConversionKind::MethodResultView) {
          consume(conversion.value);
        }
        break;
      }
      case SemanticNodeKind::Evaluate:
        consume(static_cast<const EvaluateNode&>(node).result);
        break;
      case SemanticNodeKind::Block: {
        const auto& operations = static_cast<const BlockNode&>(node).operations;
        if (!operations.empty()) {
          consume(operations.back());
        }
        break;
      }
      case SemanticNodeKind::Unsafe:
        consume(static_cast<const UnsafeNode&>(node).body);
        break;
      default:
        break;
    }
  }
};
}  // namespace

void builder_detail::completeOwnershipEffects(const SemanticUnit& program,
                                              std::set<size_t>& transfers,
                                              std::set<size_t>& cleanup) {
  OwnershipEffects(program, transfers, cleanup).complete();
}

}  // namespace sun::semantic_analysis::program
