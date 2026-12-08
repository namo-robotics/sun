/** @file Polymorphic semantic nodes and their named operands. */
#pragma once
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "semantic_analysis/program/source.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Distinguishes assignable storage from computed values and statements. */
enum class ValueCategory { Storage, Value, Statement };

/** Identifies the concrete node type for explicit dispatch during a tree walk.
 */
enum class SemanticNodeKind {
  Constant,
  Storage,
  Load,
  Field,
  Index,
  Assign,
  Convert,
  Call,
  Construct,
  Closure,
  Block,
  Branch,
  Loop,
  Match,
  Unsafe,
  Return,
  Throw,
  Try,
  LoopExit
};

/** Shared type, value category and source information for a resolved node. */
class SemanticNode {
  friend struct ConstantNode;
  friend struct StorageNode;
  friend struct LoadNode;
  friend struct FieldNode;
  friend struct IndexNode;
  friend struct AssignNode;
  friend struct ConvertNode;
  friend struct CallNode;
  friend struct ConstructNode;
  friend struct ClosureNode;
  friend struct BlockNode;
  friend struct BranchNode;
  friend struct LoopNode;
  friend struct MatchNode;
  friend struct UnsafeNode;
  friend struct ReturnNode;
  friend struct ThrowNode;
  friend struct TryNode;
  friend struct LoopExitNode;

  /** Concrete type, fixed by the node constructor. */
  const SemanticNodeKind kind_;

  /** Initialize common metadata for a concrete node. */
  SemanticNode(SemanticNodeKind kind, TypeId type, ValueCategory category,
               SourceOrigin origin)
      : kind_(kind),
        type(type),
        category(category),
        origin(std::move(origin)) {}

  /** Allow concrete nodes to make detached copies without slicing. */
  SemanticNode(const SemanticNode&) = default;

 public:
  /** Destroy the concrete node and all of its owned fields. */
  virtual ~SemanticNode() = default;
  /** Resolved result or storage type. */
  TypeId type;
  /** Whether this node denotes storage, a value or a statement. */
  ValueCategory category;
  /** Source syntax and specialization that produced this node. */
  SourceOrigin origin;
  /** Copy this concrete node, including its owned strings and vectors. */
  virtual std::unique_ptr<SemanticNode> clone() const = 0;

  /** Return the concrete type used to select a handler and cast this node. */
  SemanticNodeKind kind() const { return kind_; }

  /** Return ordered structural children, excluding declaration and loop
   * targets. */
  virtual std::vector<NodeId> children() const = 0;
};

/** A typed literal's exact language spelling, retained without host rounding.
 */
struct ConstantNode final : SemanticNode {
  std::string spelling;

  /** Construct a resolved node with its metadata and named operands. */
  ConstantNode(TypeId type, ValueCategory category, SourceOrigin origin,
               std::string spelling = {})
      : SemanticNode(SemanticNodeKind::Constant, type, category,
                     std::move(origin)),
        spelling(std::move(spelling)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** A reference to a selected declaration's storage. */
struct StorageNode final : SemanticNode {
  DeclarationId declaration;

  /** Construct a resolved node with its metadata and named operands. */
  StorageNode(TypeId type, ValueCategory category, SourceOrigin origin,
              DeclarationId declaration = {})
      : SemanticNode(SemanticNodeKind::Storage, type, category,
                     std::move(origin)),
        declaration(std::move(declaration)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** Loads a value from a resolved storage operation. */
struct LoadNode final : SemanticNode {
  NodeId storage;

  /** Construct a resolved node with its metadata and named operands. */
  LoadNode(TypeId type, ValueCategory category, SourceOrigin origin,
           NodeId storage = {})
      : SemanticNode(SemanticNodeKind::Load, type, category, std::move(origin)),
        storage(std::move(storage)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** Projects a selected field from storage. */
struct FieldNode final : SemanticNode {
  NodeId base;
  DeclarationId field;

  /** Construct a resolved node with its metadata and named operands. */
  FieldNode(TypeId type, ValueCategory category, SourceOrigin origin,
            NodeId base = {}, DeclarationId field = {})
      : SemanticNode(SemanticNodeKind::Field, type, category,
                     std::move(origin)),
        base(std::move(base)),
        field(std::move(field)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** Projects an element using an already resolved index value. */
struct IndexNode final : SemanticNode {
  NodeId base;
  NodeId index;

  /** Construct a resolved node with its metadata and named operands. */
  IndexNode(TypeId type, ValueCategory category, SourceOrigin origin,
            NodeId base = {}, NodeId index = {})
      : SemanticNode(SemanticNodeKind::Index, type, category,
                     std::move(origin)),
        base(std::move(base)),
        index(std::move(index)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** Writes a value, distinguishing initialization from replacement. */
struct AssignNode final : SemanticNode {
  NodeId storage;
  NodeId value;
  bool initializes = false;

  /** Construct a resolved node with its metadata and named operands. */
  AssignNode(TypeId type, ValueCategory category, SourceOrigin origin,
             NodeId storage = {}, NodeId value = {}, bool initializes = false)
      : SemanticNode(SemanticNodeKind::Assign, type, category,
                     std::move(origin)),
        storage(std::move(storage)),
        value(std::move(value)),
        initializes(initializes) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** Resolved value and storage conversions, selected during analysis. */
enum class ConversionKind {
  PassValue,
  Move,
  Copy,
  Borrow,
  BorrowMutable,
  ArrayToView,
  RawPointerAsReference,
  BorrowInterface,
  WidenNumeric,
  StaticToRawPointer,
  DereferenceRawPointer,
  CVariadicPromotion,
  ExplicitCast
};

/** A selected semantic conversion, not a request for overload resolution. */
struct ConvertNode final : SemanticNode {
  NodeId value;
  ConversionKind conversionKind = ConversionKind::PassValue;

  /** Construct a resolved node with its metadata and named operands. */
  ConvertNode(TypeId type, ValueCategory category, SourceOrigin origin,
              NodeId value = {},
              ConversionKind conversionKind = ConversionKind::PassValue)
      : SemanticNode(SemanticNodeKind::Convert, type, category,
                     std::move(origin)),
        value(std::move(value)),
        conversionKind(conversionKind) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** A resolved call; arguments include explicit conversions in evaluation order.
 */
struct CallNode final : SemanticNode {
  DeclarationId callee;
  TypeId signature;
  std::vector<NodeId> arguments;
  std::optional<size_t> interfaceSlot;

  /** Construct a resolved node with its metadata and named operands. */
  CallNode(TypeId type, ValueCategory category, SourceOrigin origin,
           DeclarationId callee = {}, TypeId signature = {},
           std::vector<NodeId> arguments = {},
           std::optional<size_t> interfaceSlot = {})
      : SemanticNode(SemanticNodeKind::Call, type, category, std::move(origin)),
        callee(std::move(callee)),
        signature(std::move(signature)),
        arguments(std::move(arguments)),
        interfaceSlot(std::move(interfaceSlot)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** Constructs a value using its selected constructor and ordered arguments. */
struct ConstructNode final : SemanticNode {
  DeclarationId constructor;
  std::vector<NodeId> arguments;

  /** Construct a resolved node with its metadata and named operands. */
  ConstructNode(TypeId type, ValueCategory category, SourceOrigin origin,
                DeclarationId constructor = {},
                std::vector<NodeId> arguments = {})
      : SemanticNode(SemanticNodeKind::Construct, type, category,
                     std::move(origin)),
        constructor(std::move(constructor)),
        arguments(std::move(arguments)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};
/** Records capture behavior independently of mutable syntax annotations. */
enum class CaptureMode { Move, Copy, Borrow, BorrowMutable };

/** One environment entry in the analyzer's chosen capture order. */
struct Capture {
  DeclarationId declaration;
  NodeId value;
  CaptureMode mode;
};

/** A resolved closure and its ordered environment. */
struct ClosureNode final : SemanticNode {
  DeclarationId function;
  std::vector<Capture> captures;

  /** Construct a resolved node with its metadata and named operands. */
  ClosureNode(TypeId type, ValueCategory category, SourceOrigin origin,
              DeclarationId function = {}, std::vector<Capture> captures = {})
      : SemanticNode(SemanticNodeKind::Closure, type, category,
                     std::move(origin)),
        function(std::move(function)),
        captures(std::move(captures)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** An ordered sequence of operations with lexical cleanup scope. */
struct BlockNode final : SemanticNode {
  std::vector<NodeId> operations;

  /** Construct a resolved node with its metadata and named operands. */
  BlockNode(TypeId type, ValueCategory category, SourceOrigin origin,
            std::vector<NodeId> operations = {})
      : SemanticNode(SemanticNodeKind::Block, type, category,
                     std::move(origin)),
        operations(std::move(operations)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** A structured conditional, also used to preserve short-circuit evaluation. */
struct BranchNode final : SemanticNode {
  NodeId condition;
  NodeId thenBlock;
  NodeId elseBlock;

  /** Construct a resolved node with its metadata and named operands. */
  BranchNode(TypeId type, ValueCategory category, SourceOrigin origin,
             NodeId condition = {}, NodeId thenBlock = {},
             NodeId elseBlock = {})
      : SemanticNode(SemanticNodeKind::Branch, type, category,
                     std::move(origin)),
        condition(std::move(condition)),
        thenBlock(std::move(thenBlock)),
        elseBlock(std::move(elseBlock)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** A structured loop with explicit condition, body and optional step. */
struct LoopNode final : SemanticNode {
  NodeId condition;
  NodeId body;
  NodeId step;

  /** Construct a resolved node with its metadata and named operands. */
  LoopNode(TypeId type, ValueCategory category, SourceOrigin origin,
           NodeId condition = {}, NodeId body = {}, NodeId step = {})
      : SemanticNode(SemanticNodeKind::Loop, type, category, std::move(origin)),
        condition(std::move(condition)),
        body(std::move(body)),
        step(std::move(step)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** A selected match case and its structured body. */
struct MatchArm {
  NodeId pattern;
  NodeId body;
};

/** A structured match whose arms retain source ordering. */
struct MatchNode final : SemanticNode {
  NodeId value;
  std::vector<MatchArm> arms;

  /** Construct a resolved node with its metadata and named operands. */
  MatchNode(TypeId type, ValueCategory category, SourceOrigin origin,
            NodeId value = {}, std::vector<MatchArm> arms = {})
      : SemanticNode(SemanticNodeKind::Match, type, category,
                     std::move(origin)),
        value(std::move(value)),
        arms(std::move(arms)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** An explicit unsafe boundary around a structured block. */
struct UnsafeNode final : SemanticNode {
  NodeId body;

  /** Construct a resolved node with its metadata and named operands. */
  UnsafeNode(TypeId type, ValueCategory category, SourceOrigin origin,
             NodeId body = {})
      : SemanticNode(SemanticNodeKind::Unsafe, type, category,
                     std::move(origin)),
        body(std::move(body)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** Returns an optional converted value. */
struct ReturnNode final : SemanticNode {
  NodeId value;

  /** Construct a resolved node with its metadata and named operands. */
  ReturnNode(TypeId type, ValueCategory category, SourceOrigin origin,
             NodeId value = {})
      : SemanticNode(SemanticNodeKind::Return, type, category,
                     std::move(origin)),
        value(std::move(value)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** Raises an already resolved exception value. */
struct ThrowNode final : SemanticNode {
  NodeId value;

  /** Construct a resolved node with its metadata and named operands. */
  ThrowNode(TypeId type, ValueCategory category, SourceOrigin origin,
            NodeId value = {})
      : SemanticNode(SemanticNodeKind::Throw, type, category,
                     std::move(origin)),
        value(std::move(value)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** A typed exception handler with a selected local binding. */
struct Handler {
  DeclarationId binding;
  NodeId body;
};

/** A protected block and its ordered exception handlers. */
struct TryNode final : SemanticNode {
  NodeId body;
  std::vector<Handler> handlers;

  /** Construct a resolved node with its metadata and named operands. */
  TryNode(TypeId type, ValueCategory category, SourceOrigin origin,
          NodeId body = {}, std::vector<Handler> handlers = {})
      : SemanticNode(SemanticNodeKind::Try, type, category, std::move(origin)),
        body(std::move(body)),
        handlers(std::move(handlers)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

/** Structured loop exits retain their resolved target loop. */
struct LoopExitNode final : SemanticNode {
  NodeId loop;
  bool isContinue = false;

  /** Construct a resolved node with its metadata and named operands. */
  LoopExitNode(TypeId type, ValueCategory category, SourceOrigin origin,
               NodeId loop = {}, bool isContinue = false)
      : SemanticNode(SemanticNodeKind::LoopExit, type, category,
                     std::move(origin)),
        loop(std::move(loop)),
        isContinue(isContinue) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<NodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
