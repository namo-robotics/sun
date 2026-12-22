/** @file SemanticNode semantic representation. */
#pragma once

#include <memory>
#include <utility>
#include <vector>

#include "semantic_analysis/program/nodes/semantic_node_kind.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/source.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Shared type, value category and source information for a resolved node. */
class SemanticNode {
  friend struct ConstantNode;
  friend struct IntegerBinaryNode;
  friend struct FloatingNode;
  friend struct CompareNode;
  friend struct StorageNode;
  friend struct LoadNode;
  friend struct DereferenceNode;
  friend struct MaterializeNode;
  friend struct FieldNode;
  friend struct IndexNode;
  friend struct ArrayQueryNode;
  friend struct TypeQueryNode;
  friend struct TypeTestNode;
  friend struct IntrinsicNode;
  friend struct StaticPointerQueryNode;
  friend struct RawMemoryNode;
  friend struct AssignNode;
  friend struct EvaluateNode;
  friend struct ConvertNode;
  friend struct CallNode;
  friend struct FunctionValueNode;
  friend struct ConstructNode;
  friend struct ClosureNode;
  friend struct BlockNode;
  friend struct BranchNode;
  friend struct LoopNode;
  friend struct IterateNode;
  friend struct MatchNode;
  friend struct UnsafeNode;
  friend struct ReturnNode;
  friend struct ThrowNode;
  friend struct TryNode;
  friend struct LoopExitNode;

 public:
  /** Resolved result or storage type. */
  TypeId type;
  /** Whether this node denotes storage, a value or a statement. */
  ValueCategory category;
  /** Source syntax and specialization that produced this node. */
  SourceOrigin origin;

 private:
  /** Concrete type, fixed by the node constructor. */
  const SemanticNodeKind kind_;

 public:
  /** Destroy the concrete node and all of its owned fields. */
  virtual ~SemanticNode() = default;
  /** Copy this concrete node, including its owned strings and vectors. */
  virtual std::unique_ptr<SemanticNode> clone() const = 0;

  /** Return the concrete type used to select a handler and cast this node. */
  SemanticNodeKind kind() const { return kind_; }

  /** Return ordered structural children, excluding declaration and loop
   * targets. */
  virtual std::vector<SemanticNodeId> children() const = 0;

 private:
  /** Initialize common metadata for a concrete node. */
  SemanticNode(SemanticNodeKind kind, TypeId type, ValueCategory category,
               SourceOrigin origin)
      : type(type),
        category(category),
        origin(std::move(origin)),
        kind_(kind) {}

  /** Allow concrete nodes to make detached copies without slicing. */
  SemanticNode(const SemanticNode&) = default;
};

}  // namespace sun::semantic_analysis::program
