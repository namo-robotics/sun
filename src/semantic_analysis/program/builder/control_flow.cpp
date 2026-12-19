/** @file Builds blocks, branches, loops, matches and exception control flow. */
#include <vector>

#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/block_node.h"
#include "semantic_analysis/program/nodes/branch_node.h"
#include "semantic_analysis/program/nodes/evaluate_node.h"
#include "semantic_analysis/program/nodes/handler.h"
#include "semantic_analysis/program/nodes/iterate_node.h"
#include "semantic_analysis/program/nodes/iteration_protocol.h"
#include "semantic_analysis/program/nodes/loop_exit_node.h"
#include "semantic_analysis/program/nodes/loop_node.h"
#include "semantic_analysis/program/nodes/match_arm.h"
#include "semantic_analysis/program/nodes/match_node.h"
#include "semantic_analysis/program/nodes/return_node.h"
#include "semantic_analysis/program/nodes/throw_node.h"
#include "semantic_analysis/program/nodes/try_node.h"
#include "semantic_analysis/program/nodes/unsafe_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/source.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

SemanticNodeId SemanticUnitBuilder::buildBlock(
    TypeId type, ValueCategory category, SourceOrigin origin,
    std::vector<SemanticNodeId> operations) {
  BlockNode node(type, category, origin, operations);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildBranch(TypeId type,
                                                ValueCategory category,
                                                SourceOrigin origin,
                                                SemanticNodeId condition,
                                                SemanticNodeId thenBlock,
                                                SemanticNodeId elseBlock) {
  BranchNode node(type, category, origin, condition, thenBlock, elseBlock);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildEvaluate(
    TypeId type, SourceOrigin origin, std::vector<SemanticNodeId> bindings,
    SemanticNodeId operation, SemanticNodeId result) {
  EvaluateNode node(type, origin, bindings, operation, result);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildIterate(
    TypeId type, ValueCategory category, SourceOrigin origin,
    SemanticNodeId iterable, SemanticNodeId body, DeclarationId binding,
    IterationProtocol protocol) {
  IterateNode node(type, category, origin, iterable, body, binding, protocol);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildLoopExit(TypeId type,
                                                  ValueCategory category,
                                                  SourceOrigin origin,
                                                  SemanticNodeId loop,
                                                  bool isContinue) {
  LoopExitNode node(type, category, origin, loop, isContinue);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildLoop(
    TypeId type, ValueCategory category, SourceOrigin origin,
    SemanticNodeId condition, SemanticNodeId body, SemanticNodeId step) {
  LoopNode node(type, category, origin, condition, body, step);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildMatch(
    TypeId type, ValueCategory category, SourceOrigin origin,
    SemanticNodeId value, std::vector<MatchArm> arms, bool coversAllValues) {
  MatchNode node(type, category, origin, value, arms, coversAllValues);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildReturn(TypeId type,
                                                ValueCategory category,
                                                SourceOrigin origin,
                                                SemanticNodeId value) {
  ReturnNode node(type, category, origin, value);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildThrow(TypeId type,
                                               ValueCategory category,
                                               SourceOrigin origin,
                                               SemanticNodeId value,
                                               DeclarationId rethrowBinding) {
  ThrowNode node(type, category, origin, value);
  node.rethrowBinding = rethrowBinding;
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildTry(TypeId type,
                                             ValueCategory category,
                                             SourceOrigin origin,
                                             SemanticNodeId body,
                                             std::vector<Handler> handlers) {
  TryNode node(type, category, origin, body, handlers);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildUnsafe(TypeId type,
                                                ValueCategory category,
                                                SourceOrigin origin,
                                                SemanticNodeId body) {
  UnsafeNode node(type, category, origin, body);
  return add(node);
}

void SemanticUnitBuilder::finishLoopConstruction(SemanticNodeId id, TypeId type,
                                                 SourceOrigin source,
                                                 SemanticNodeId condition,
                                                 SemanticNodeId body,
                                                 SemanticNodeId step) {
  complete(id, LoopNode(type, ValueCategory::Statement, source, condition, body,
                        step));
}

}  // namespace sun::semantic_analysis::program
