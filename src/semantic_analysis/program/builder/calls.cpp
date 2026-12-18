/** @file Builds calls, compiler operations and callable closure environments.
 */
#include "intrinsics/intrinsic.h"
#include "semantic_analysis/program/builder/call_inputs.h"
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/declarations/function_declaration_record.h"
#include "semantic_analysis/program/declarations/lambda_declaration_record.h"
#include "semantic_analysis/program/declarations/variable_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/call_node.h"
#include "semantic_analysis/program/nodes/capture.h"
#include "semantic_analysis/program/nodes/capture_mode.h"
#include "semantic_analysis/program/nodes/closure_node.h"
#include "semantic_analysis/program/nodes/function_value_node.h"
#include "semantic_analysis/program/nodes/intrinsic_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/program/type.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

SemanticNodeId SemanticUnitBuilder::buildCall(
    TypeId type, ValueCategory category, SourceOrigin origin,
    DeclarationId callee, TypeId signature,
    std::vector<SemanticNodeId> arguments, std::optional<size_t> interfaceSlot,
    CallOptions options) {
  CallNode node(type, category, origin, callee, signature, arguments,
                interfaceSlot);
  node.callable = std::move(options.callable);
  node.usesIndexProtocol = std::move(options.usesIndexProtocol);
  node.initializedFields = std::move(options.initializedFields);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildClosure(TypeId type,
                                                 ValueCategory category,
                                                 SourceOrigin origin,
                                                 DeclarationId function,
                                                 std::vector<Capture> captures,
                                                 ClosureOptions options) {
  ClosureNode node(type, category, origin, function, captures);
  node.environment = std::move(options.environment);
  node.boundMethod = std::move(options.boundMethod);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildFunctionValue(TypeId type,
                                                       SourceOrigin origin,
                                                       DeclarationId function) {
  FunctionValueNode node(type, origin, function);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildIntrinsic(
    TypeId type, ValueCategory category, SourceOrigin origin,
    sun::intrinsics::Intrinsic operation, std::vector<SemanticNodeId> operands,
    IntrinsicOptions options) {
  IntrinsicNode node(type, category, origin, operation, operands);
  node.exceptionBinding = std::move(options.exceptionBinding);
  node.typeArgument = std::move(options.typeArgument);
  node.successVariant = std::move(options.successVariant);
  node.failureVariant = std::move(options.failureVariant);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildIntrinsic(
    const ResolvedIntrinsic& input) {
  return buildIntrinsic(input.type, input.category, input.origin,
                        input.operation, input.operands,
                        {input.exceptionBinding, input.typeArgument,
                         input.successVariant, input.failureVariant});
}

LambdaConstruction SemanticUnitBuilder::beginLambdaConstruction(
    DeclarationId id, FunctionDeclarationRecord& record,
    const std::vector<ResolvedCapture>& captures, DeclarationId anchor) {
  LambdaConstruction construction;
  construction.declaration = id;
  const auto source = record.origins.front();
  for (const auto& capture : captures) {
    auto captureType = capture.type;
    auto value = capture.storage;
    if (capture.mode == CaptureMode::Borrow ||
        capture.mode == CaptureMode::BorrowMutable) {
      TypeRecord reference;
      reference.kind = TypeKind::Reference;
      reference.element = getNode(capture.storage)->type;
      reference.isMutable = capture.mode == CaptureMode::BorrowMutable;
      captureType = internType(reference);
    } else {
      value =
          buildLoad(captureType, ValueCategory::Value, source, capture.storage);
    }
    record.captures.push_back(
        {capture.declaration, captureType, capture.isConst});
    construction.captures.push_back({capture.declaration, value, capture.mode});
  }
  if (!captures.empty()) {
    if (!anchor) {
      support::logAndThrowError(
          "Captured lambda requires a reserved environment declaration");
    }
    VariableDeclarationRecord environment;
    environment.name = "lambda.environment";
    TypeRecord boolean;
    boolean.kind = TypeKind::Bool;
    boolean.name = "bool";
    environment.type = internType(boolean);
    environment.owner = record.owner;
    environment.module = record.module;
    environment.origins = record.origins;
    complete(reserveDeclaration(anchor), environment);
    construction.environment = anchor;
    construction.initialization =
        buildAssign(internType(TypeRecord{}), ValueCategory::Statement, source,
                    storage(anchor, environment.type, source),
                    constant(environment.type, source, 0), true);
  }
  return construction;
}

SemanticNodeId SemanticUnitBuilder::finishLambdaConstruction(
    const LambdaConstruction& construction, FunctionDeclarationRecord& record,
    SemanticNodeId body) {
  record.body = body;
  LambdaDeclarationRecord published;
  static_cast<CallableDeclarationRecord&>(published) = record;
  complete(construction.declaration, published);
  const auto source = record.origins.front();
  const auto closure = buildClosure(
      record.type, ValueCategory::Value, source, construction.declaration,
      construction.captures, {construction.environment, false});
  return construction.initialization
             ? buildEvaluate(record.type, source, {},
                             construction.initialization, closure)
             : closure;
}

void SemanticUnitBuilder::finishFunctionConstruction(
    DeclarationId id, FunctionDeclarationRecord& record, SemanticNodeId body) {
  record.body = body;
  complete(id, record);
}

}  // namespace sun::semantic_analysis::program
