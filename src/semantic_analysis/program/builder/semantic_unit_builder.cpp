/** @file Constructs, validates, and publishes semantic units. */
#include "semantic_analysis/program/builder/semantic_unit_builder.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "ast.pb.h"
#include "ast/array_literal_ast.h"
#include "ast/ast_common.h"
#include "ast/binary_expr_ast.h"
#include "ast/block_expr_ast.h"
#include "ast/bool_literal_ast.h"
#include "ast/call_expr_ast.h"
#include "ast/char_literal_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/compound_assignment_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/exception_ast.h"
#include "ast/expr_ast.h"
#include "ast/for_in_expr_ast.h"
#include "ast/function_ast.h"
#include "ast/generic_call_ast.h"
#include "ast/index_ast.h"
#include "ast/indexed_assignment_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/lambda_ast.h"
#include "ast/match_expr_ast.h"
#include "ast/member_access_ast.h"
#include "ast/member_assignment_ast.h"
#include "ast/null_literal_ast.h"
#include "ast/number_expr_ast.h"
#include "ast/prototype_ast.h"
#include "ast/reference_creation_ast.h"
#include "ast/return_expr_ast.h"
#include "ast/string_literal_ast.h"
#include "ast/struct_literal_ast.h"
#include "ast/unary_expr_ast.h"
#include "ast/unsafe_block_ast.h"
#include "ast/variable_assignment_ast.h"
#include "ast/variable_creation_ast.h"
#include "construction_checks.h"
#include "google/protobuf/message.h"
#include "intrinsics/intrinsic.h"
#include "llvm/ADT/ScopeExit.h"
#include "ownership_effects.h"
#include "parsing/lexer.h"
#include "semantic_analysis/capture.h"
#include "semantic_analysis/constants/constant_value.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declarations/definition_kind.h"
#include "semantic_analysis/declarations/lifetime_contract.h"
#include "semantic_analysis/declarations/lifetime_kind.h"
#include "semantic_analysis/declarations/lifetime_use.h"
#include "semantic_analysis/declarations/records/alias_declaration_record.h"
#include "semantic_analysis/declarations/records/binding_declaration_record.h"
#include "semantic_analysis/declarations/records/callable_declaration_record.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/declarations/records/declaration_record.h"
#include "semantic_analysis/declarations/records/enum_declaration_record.h"
#include "semantic_analysis/declarations/records/field_declaration_record.h"
#include "semantic_analysis/declarations/records/function_declaration_record.h"
#include "semantic_analysis/declarations/records/interface_declaration_record.h"
#include "semantic_analysis/declarations/records/lambda_declaration_record.h"
#include "semantic_analysis/declarations/records/lifetime_parameter_declaration_record.h"
#include "semantic_analysis/declarations/records/module_declaration_record.h"
#include "semantic_analysis/declarations/records/parameter_declaration_record.h"
#include "semantic_analysis/declarations/records/variable_declaration_record.h"
#include "semantic_analysis/declarations/records/variant_declaration_record.h"
#include "semantic_analysis/declarations/template_record.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/builder/call_inputs.h"
#include "semantic_analysis/program/builder/expression_inputs.h"
#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/initialization.h"
#include "semantic_analysis/program/nodes/array_query_node.h"
#include "semantic_analysis/program/nodes/assign_node.h"
#include "semantic_analysis/program/nodes/block_node.h"
#include "semantic_analysis/program/nodes/branch_node.h"
#include "semantic_analysis/program/nodes/call_node.h"
#include "semantic_analysis/program/nodes/capture.h"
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
#include "semantic_analysis/program/nodes/handler.h"
#include "semantic_analysis/program/nodes/index_node.h"
#include "semantic_analysis/program/nodes/integer_binary_node.h"
#include "semantic_analysis/program/nodes/intrinsic_node.h"
#include "semantic_analysis/program/nodes/iterate_node.h"
#include "semantic_analysis/program/nodes/iteration_protocol.h"
#include "semantic_analysis/program/nodes/load_node.h"
#include "semantic_analysis/program/nodes/loop_exit_node.h"
#include "semantic_analysis/program/nodes/loop_node.h"
#include "semantic_analysis/program/nodes/match_arm.h"
#include "semantic_analysis/program/nodes/match_node.h"
#include "semantic_analysis/program/nodes/materialize_node.h"
#include "semantic_analysis/program/nodes/pattern_binding.h"
#include "semantic_analysis/program/nodes/pattern_kind.h"
#include "semantic_analysis/program/nodes/raw_memory_node.h"
#include "semantic_analysis/program/nodes/return_node.h"
#include "semantic_analysis/program/nodes/semantic_node.h"
#include "semantic_analysis/program/nodes/semantic_node_kind.h"
#include "semantic_analysis/program/nodes/static_pointer_query_node.h"
#include "semantic_analysis/program/nodes/storage_node.h"
#include "semantic_analysis/program/nodes/throw_node.h"
#include "semantic_analysis/program/nodes/try_node.h"
#include "semantic_analysis/program/nodes/type_query_node.h"
#include "semantic_analysis/program/nodes/type_test_node.h"
#include "semantic_analysis/program/nodes/unsafe_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/program_id.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"
#include "semantic_analysis/semantic_context.h"
#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/specialization/specialization.h"
#include "semantic_analysis/type_analysis/generic_type_arguments.h"
#include "serialization/ast_deserializer.h"
#include "serialization/ast_serializer.h"
#include "support/error.h"
#include "support/source_location.h"
#include "types/argument_compatibility.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/function_type.h"
#include "types/interface_type.h"
#include "types/lambda_type.h"
#include "types/reference_type.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

/** Constructs, validates, and publishes semantic units. */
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
    DeclarationId id, LambdaDeclarationRecord& record,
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
        {capture.declaration, captureType, capture.isConst, capture.mode});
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
    defineDeclaration(reserveDeclaration(anchor), environment);
    construction.environment = anchor;
    construction.initialization =
        buildAssign(internType(TypeRecord{}), ValueCategory::Statement, source,
                    storage(anchor, environment.type, source),
                    constant(environment.type, source, 0), true);
  }
  return construction;
}

SemanticNodeId SemanticUnitBuilder::finishLambdaConstruction(
    const LambdaConstruction& construction,
    const LambdaDeclarationRecord& record, SemanticNodeId body) {
  finishFunctionConstruction(construction.declaration, record, body);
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
    DeclarationId id, const CallableDeclarationRecord& record,
    SemanticNodeId body) {
  builder_detail::require(
      !contractOnly_, "Cannot construct a body during contract preparation");
  defineDeclaration(id, record);
  active().callableBodies_.emplace(id, body);
}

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

using builder_detail::require;

void SemanticUnitBuilder::authorizeNominalBorrow(TypeId source, TypeId target) {
  const auto& from = type(source);
  const auto& to = type(target);
  require(from.kind == TypeKind::Nominal && to.kind == TypeKind::Nominal &&
              source != target,
          "Compatible library borrows require distinct nominal types");
  if (!active().acceptsNominalBorrow(source, target)) {
    active().nominalBorrows_.emplace_back(source, target);
  }
}

SemanticNodeId SemanticUnitBuilder::buildConvert(TypeId type,
                                                 ValueCategory category,
                                                 SourceOrigin origin,
                                                 SemanticNodeId value,
                                                 ConversionKind conversionKind,
                                                 ConvertOptions options) {
  ConvertNode node(type, category, origin, value, conversionKind);
  node.method = std::move(options.method);
  node.integerConversion = std::move(options.integerConversion);
  node.floatingConversion = std::move(options.floatingConversion);
  node.retainPointerLifetime = std::move(options.retainPointerLifetime);
  return add(node);
}

bool SemanticUnitBuilder::booleanSign(SemanticNodeId value) const {
  state(value);
  const auto selected = logicalSignedness_.find(value.index());
  return selected == logicalSignedness_.end() || selected->second;
}

SemanticNodeId SemanticUnitBuilder::convert(SemanticNodeId value, TypeId target,
                                            SourceOrigin source,
                                            bool signedReturn) {
  const auto from = this->getNode(value)->type;
  if (from == target) {
    return value;
  }
  if (auto found = enumRepresentations_.find(from.index());
      found != enumRepresentations_.end()) {
    const auto representation =
        add(ConvertNode(found->second, ValueCategory::Value, source, value,
                        ConversionKind::EnumToInteger));
    return convert(representation, target, source, signedReturn);
  }
  auto input = this->type(from);
  if (auto sign = logicalSignedness_.find(value.index());
      sign != logicalSignedness_.end()) {
    input.isSigned = sign->second;
  }
  const auto output = this->type(target);
  if (input.kind == TypeKind::Nominal && output.kind == TypeKind::Nominal) {
    auto ancestor = from;
    while (ancestor != target && !this->type(ancestor).interfaces.empty()) {
      ancestor = this->type(ancestor).interfaces.front();
    }
    if (ancestor == target) {
      return add(ConvertNode(target, ValueCategory::Value, source, value,
                             ConversionKind::UpcastInterface));
    }
  }

  if (input.kind == TypeKind::Lambda && output.kind == TypeKind::Lambda &&
      input.result == output.result && input.parameters == output.parameters &&
      input.canThrow == output.canThrow &&
      input.requiresUnsafe == output.requiresUnsafe &&
      (!input.hasRefEnvironment || output.hasRefEnvironment)) {
    return add(ConvertNode(target, ValueCategory::Value, source, value,
                           ConversionKind::PassValue));
  }
  if (output.kind == TypeKind::Pointer &&
      (input.kind == TypeKind::NullPointer ||
       (input.kind == TypeKind::StaticPointer &&
        input.element == output.element))) {
    return add(ConvertNode(target, ValueCategory::Value, source, value,
                           input.kind == TypeKind::NullPointer
                               ? ConversionKind::NullToPointer
                               : ConversionKind::StaticToRawPointer));
  }
  if (input.kind == TypeKind::Pointer && output.kind == TypeKind::Pointer) {
    return add(ConvertNode(target, ValueCategory::Value, source, value,
                           ConversionKind::Bitcast));
  }
  if (input.kind == TypeKind::Float || output.kind == TypeKind::Float) {
    ConvertNode converted(target, ValueCategory::Value, source, value,
                          ConversionKind::ExplicitCast);
    if (input.kind == TypeKind::Float && output.kind == TypeKind::Float) {
      converted.floatingConversion = input.bitWidth < output.bitWidth
                                         ? FloatingConversion::Extend
                                         : FloatingConversion::Truncate;
    } else if (input.kind == TypeKind::Float) {
      converted.floatingConversion = signedReturn || output.isSigned
                                         ? FloatingConversion::ToSigned
                                         : FloatingConversion::ToUnsigned;
    } else {
      converted.floatingConversion = signedReturn || input.isSigned
                                         ? FloatingConversion::FromSigned
                                         : FloatingConversion::FromUnsigned;
    }
    return add(converted);
  }
  if ((input.kind != TypeKind::Integer && input.kind != TypeKind::Bool &&
       input.kind != TypeKind::Char) ||
      (output.kind != TypeKind::Integer && output.kind != TypeKind::Bool &&
       output.kind != TypeKind::Char)) {
    support::logAndThrowError(
        "Scalar return or conversion requires an integer value");
  }

  ConvertNode converted(target, ValueCategory::Value, source, value,
                        ConversionKind::ExplicitCast);
  if (scalarWidth(from) == scalarWidth(target)) {
    converted.integerConversion = IntegerConversion::PreserveBits;
  } else if (scalarWidth(from) > scalarWidth(target)) {
    converted.integerConversion = IntegerConversion::Truncate;
  } else {
    converted.conversionKind =
        signedReturn
            ? (input.kind == TypeKind::Bool ? ConversionKind::SignExtendBoolean
                                            : ConversionKind::SignExtendInteger)
            : ConversionKind::WidenNumeric;
    converted.integerConversion = signedReturn || input.isSigned
                                      ? IntegerConversion::SignExtend
                                      : IntegerConversion::ZeroExtend;
  }
  return add(converted);
}

void SemanticUnitBuilder::setBooleanSign(SemanticNodeId id, bool isSigned) {
  state(id);
  logicalSignedness_.insert_or_assign(id.index(), isSigned);
}

SemanticNodeId SemanticUnitBuilder::completeVariable(
    DeclarationId id, const VariableDeclarationRecord& record,
    SemanticNodeId initializer, bool global) {
  const auto source = record.origins.front();
  const auto unit = internType(TypeRecord{});
  auto operation =
      buildAssign(unit, ValueCategory::Statement, source,
                  storage(id, record.type, source), initializer, true);
  if (global) {
    operation = buildBlock(unit, ValueCategory::Statement, source, {operation});
  }
  defineDeclaration(id, record);
  if (global) {
    active().globalInitializers_.emplace(id, operation);
  }
  return operation;
}

const std::optional<Specialization>&
SemanticUnitBuilder::getDeclarationSpecialization(DeclarationId id) const {
  auto& p = active();
  auto index = p.declarations_.getDeclarationPosition(id);
  if (p.declarations_.entries_[index].declaration) {
    return p.declarations_.entries_[index].declaration->getSpecialization();
  }
  return pendingSpecializations_[index];
}

std::unique_ptr<DeclarationRecord> SemanticUnitBuilder::getDeclaration(
    DeclarationId id) const {
  if (contractOnly_) {
    return registry_->getDeclarationRecord(id).clone();
  }
  require(state(id) == RecordState::Complete,
          "Semantic declaration is incomplete");
  return active().declarations().getDefinedRecord(id).clone();
}

DeclarationId SemanticUnitBuilder::findSpecialization(
    const Specialization& key) const {
  const auto& p = active();
  state(key.origin);
  if (key.enclosing) {
    state(key.enclosing);
  }
  for (auto arg : key.arguments) {
    p.types().get(arg);
  }
  if (key.variadic) {
    for (auto arg : *key.variadic) {
      p.types().get(arg);
    }
  }
  for (size_t i = 0; i < p.declarations_.entries_.size(); ++i) {
    const auto& s = getDeclarationSpecialization(p.declarations_.ids_[i]);
    if (s && *s == key) {
      return p.declarations_.ids_[i];
    }
  }
  return {};
}

DeclarationId SemanticUnitBuilder::reserveSpecialization(
    const Specialization& key, DeclarationId identity) {
  if (auto existing = findSpecialization(key)) {
    require(!identity || identity == existing,
            "Specialization already has another declaration identity");
    return existing;
  }
  auto id = identity ? reserveDeclaration(identity) : reserveDeclaration();
  auto& declarations = active().declarations_;
  auto index = declarations.getDeclarationPosition(id);
  if (declarations.entries_[index].declaration) {
    declarations.getMutableDeclarationRecord<GenericDeclarationRecord>(id)
        .specialization = key;
  } else {
    pendingSpecializations_[index] = key;
  }
  trackPersistentIdDependencies(id);
  resolvePersistentIds(
      {true, active().declarations_.getDeclarationPosition(id)});
  return id;
}

DeclarationId SemanticUnitBuilder::reserveDeclaration(
    std::optional<semantic_analysis::PersistentDeclarationId> persistentId) {
  return reserveDeclaration(
      persistentId ? registry_->importPersistentIdentity(*persistentId)
                   : registry_->allocateDeclarationId());
}

DeclarationId SemanticUnitBuilder::reserveDeclaration(
    DeclarationId id,
    std::optional<semantic_analysis::PersistentDeclarationId> persistentId) {
  auto& p = active();
  require(bool(id), "Cannot reserve an absent declaration identity");
  registry_->reserveDeclarationId(id);
  if (p.declarations_.contains(id)) {
    if (persistentId) {
      bindPersistentId(id, *persistentId);
    }
    return id;
  }
  p.declarations_.reserveDeclarationId(id);
  pendingSpecializations_.emplace_back();
  declarationIdDependents_.emplace_back();
  if (persistentId) {
    bindPersistentId(id, *persistentId);
  }
  return id;
}

SemanticNodeId SemanticUnitBuilder::getCallableBody(DeclarationId id) const {
  require(dynamic_cast<const CallableDeclarationRecord*>(
              &registry_->getDeclarationRecord(id)) != nullptr,
          "Body lookup requires a callable declaration");
  const auto& bodies = active().callableBodies_;
  const auto found = bodies.find(id);
  return found == bodies.end() ? SemanticNodeId{} : found->second;
}

SemanticNodeId SemanticUnitBuilder::getGlobalInitializer(
    DeclarationId id) const {
  require(dynamic_cast<const VariableDeclarationRecord*>(
              &registry_->getDeclarationRecord(id)) != nullptr,
          "Initializer lookup requires a variable declaration");
  const auto& initializers = active().globalInitializers_;
  const auto found = initializers.find(id);
  return found == initializers.end() ? SemanticNodeId{} : found->second;
}

void SemanticUnitBuilder::defineDeclaration(DeclarationId id,
                                            const DeclarationRecord& record) {
  if (contractOnly_) {
    registry_->defineDeclaration(id, record);
    return;
  }
  auto& p = active();
  auto index = p.declarations_.getDeclarationPosition(id);
  require(p.declarations_.entries_[index].state == DeclarationState::Registered,
          ("Semantic record is not reserved: " + record.name).c_str());
  const auto reserved = getDeclarationSpecialization(id);
  require(!reserved || record.getSpecialization() == reserved,
          "Specialization completion changed its reserved identity");
  registry_->defineDeclaration(id, record);
  auto& canonical = registry_->getMutableDeclarationRecord(id);
  if (canonical.origins.empty() && canonical.owner &&
      (canonical.getKind() == DeclarationKind::Parameter ||
       canonical.getKind() == DeclarationKind::TypeParameter ||
       canonical.getKind() == DeclarationKind::LifetimeParameter)) {
    canonical.origins =
        registry_->getDeclarationRecord(canonical.owner).origins;
  }
  auto binders = canonical.getTypeParameters();
  binders.insert(binders.end(), canonical.getLifetimeParameters().begin(),
                 canonical.getLifetimeParameters().end());
  if (const auto* callable =
          dynamic_cast<const CallableDeclarationRecord*>(&canonical)) {
    if (callable->receiver) {
      binders.push_back(callable->receiver);
    }
    binders.insert(binders.end(), callable->parameters.begin(),
                   callable->parameters.end());
    if (callable->variadicParameter) {
      binders.push_back(callable->variadicParameter);
    }
  }
  for (auto binder : binders) {
    reserveDeclaration(binder);
    if (state(binder) == RecordState::Complete) {
      continue;
    }
    defineDeclaration(binder, registry_->getDeclarationRecord(binder));
  }
  auto description = registry_->getDeclarationRecord(id).clone();
  description->persistentId.reset();
  const bool tracked = reserved.has_value();
  p.declarations_.entries_[index].declaration = std::move(description);
  p.declarations_.entries_[index].state = DeclarationState::Defined;
  pendingSpecializations_[index] = {};
  if (!tracked) {
    trackPersistentIdDependencies(id);
  }
  resolvePersistentIds({true, index});
}

void SemanticUnitBuilder::fail(DeclarationId id) {
  auto& entry =
      active()
          .declarations_
          .entries_[active().declarations_.getDeclarationPosition(id)];
  require(entry.state == DeclarationState::Registered,
          "Semantic record is not reserved");
  entry.state = DeclarationState::Failed;
  registry_->entries_[registry_->getDeclarationPosition(id)].state =
      DeclarationState::Failed;
}

RecordState SemanticUnitBuilder::state(DeclarationId id) const {
  switch (active().declarations_.getDeclarationState(id)) {
    case DeclarationState::Pending:
    case DeclarationState::Resolving:
    case DeclarationState::Defining:
    case DeclarationState::Declared:
    case DeclarationState::Registered:
      return RecordState::Reserved;
    case DeclarationState::Defined:
      return RecordState::Complete;
    case DeclarationState::Failed:
      return RecordState::Failed;
  }
  support::logAndThrowError("Unknown declaration state");
}

DeclarationId SemanticUnitBuilder::module(const std::string& name,
                                          DeclarationId owner,
                                          const SourceOrigin& fragment) {
  auto& p = active();
  p.source(fragment.syntax);
  if (owner) {
    require(state(owner) == RecordState::Complete &&
                p.declarations().getDefinedRecord(owner).getKind() ==
                    DeclarationKind::Module,
            "Module owner must be a completed module");
  }
  for (size_t i = 0; i < p.declarations_.entries_.size(); ++i) {
    auto* d = p.declarations_.entries_[i].declaration.get();
    if (p.declarations_.entries_[i].state == DeclarationState::Defined &&
        d->getKind() == DeclarationKind::Module && d->name == name &&
        d->owner == owner) {
      d->origins.push_back(fragment);
      return p.declarations_.ids_[i];
    }
  }
  auto id = reserveDeclaration();
  ModuleDeclarationRecord record;
  record.name = name;
  record.owner = owner;
  record.module = owner;
  record.origins.push_back(fragment);
  defineDeclaration(id, record);
  return id;
}

/** Implementation details for identity dependency tracking. */
namespace {
/** Recognize a local reference without changing publication's validation
 * timing. */
template <typename Id>
bool local(Id id, ProgramId program, size_t size) {
  return id && id.index() <= size && id == Id(program, id.index());
}

}  // namespace

void SemanticUnitBuilder::trackPersistentIdDependencies(TypeId id) {
  auto& p = active();
  const auto& type = p.types().get(id);
  PersistentIdTarget target{false, id.index() - 1};
  if (type.kind == TypeKind::Nominal) {
    if (p.declarations_.contains(type.declaration)) {
      declarationIdDependents_[active().declarations_.getDeclarationPosition(
                                   type.declaration)]
          .push_back(target);
    }
  } else {
    auto inputs = type.parameters;
    if (type.receiver) {
      inputs.push_back(type.receiver);
    }
    if (type.element) {
      inputs.push_back(type.element);
    }
    if (type.result) {
      inputs.push_back(type.result);
    }
    for (auto input : inputs) {
      if (local(input, p.programId_, types_.size())) {
        typeIdDependents_[input.index() - 1].push_back(target);
      }
    }
  }
}

void SemanticUnitBuilder::trackPersistentIdDependencies(DeclarationId id) {
  auto& p = active();
  const auto& specialization = getDeclarationSpecialization(id);
  if (!specialization) {
    return;
  }
  const auto& s = *specialization;
  PersistentIdTarget target{true,
                            active().declarations_.getDeclarationPosition(id)};
  for (auto input : {s.origin, s.enclosing}) {
    if (p.declarations_.contains(input)) {
      declarationIdDependents_[active().declarations_.getDeclarationPosition(
                                   input)]
          .push_back(target);
    }
  }
  auto arguments = s.arguments;
  if (s.variadic) {
    arguments.insert(arguments.end(), s.variadic->begin(), s.variadic->end());
  }
  for (auto input : arguments) {
    if (local(input, p.programId_, types_.size())) {
      typeIdDependents_[input.index() - 1].push_back(target);
    }
  }
}

std::optional<semantic_analysis::PersistentTypeId>
SemanticUnitBuilder::readyPersistentId(TypeId id) const {
  const auto& p = active();
  if (state(id) != RecordState::Complete) {
    return {};
  }
  const auto& t = p.types().get(id);
  /** Structural identity constructors shared with artifact serialization. */
  using Id = semantic_analysis::PersistentTypeId;
  const auto input = [&](TypeId child) -> std::optional<Id> {
    if (!local(child, p.programId_, types_.size()) ||
        state(child) != RecordState::Complete) {
      return {};
    }
    return p.types().get(child).persistentId;
  };
  switch (t.kind) {
    case TypeKind::Void:
      return Id::primitive("void");
    case TypeKind::Bool:
      return Id::primitive("bool");
    case TypeKind::Char:
      return Id::primitive("char");
    case TypeKind::Slice:
      return Id::primitive("slice");
    case TypeKind::NullPointer:
      return Id::primitive("null");
    case TypeKind::Integer:
      if (t.bitWidth != 8 && t.bitWidth != 16 && t.bitWidth != 32 &&
          t.bitWidth != 64) {
        return {};
      }
      return Id::primitive(std::string(t.isSigned ? "i" : "u") +
                           std::to_string(t.bitWidth));
    case TypeKind::Float:
      if (t.bitWidth != 32 && t.bitWidth != 64) {
        return {};
      }
      return Id::primitive("f" + std::to_string(t.bitWidth));
    case TypeKind::Nominal:
      if (p.declarations_.contains(t.declaration)) {
        const auto& key = registry_->getPersistentId(t.declaration);
        if (key) {
          return Id::nominal(*key);
        }
      }
      return {};
    case TypeKind::Reference:
    case TypeKind::Pointer:
    case TypeKind::StaticPointer:
    case TypeKind::Array: {
      auto element = input(t.element);
      if (!element) {
        return {};
      }
      if (t.kind == TypeKind::Reference) {
        return Id::reference(*element, t.isMutable);
      }
      if (t.kind == TypeKind::Array) {
        return Id::array(*element, t.dimensions);
      }
      return Id::pointer(*element, t.kind == TypeKind::StaticPointer);
    }
    case TypeKind::Function:
    case TypeKind::Lambda: {
      auto result = input(t.result);
      if (!result) {
        return {};
      }
      std::vector<Id> parameters;
      for (size_t i = 0; i < t.getCallOperandCount(); ++i) {
        auto value = input(t.getCallOperandType(i));
        if (!value) {
          return {};
        }
        parameters.push_back(*value);
      }
      return Id::function(*result, parameters, t.canThrow,
                          t.kind == TypeKind::Lambda, t.hasRefEnvironment,
                          t.requiresUnsafe, t.isCVariadic);
    }
    case TypeKind::Module:
    case TypeKind::TypeParameter:
      return {};
  }
  return {};
}

void SemanticUnitBuilder::registerIdentity(DeclarationId id) {
  const auto& p = active();
  const auto& specialization = getDeclarationSpecialization(id);
  if (!specialization || registry_->hasPersistentIdentityInputs(id)) {
    return;
  }
  const auto& s = *specialization;
  if (!p.declarations_.contains(s.origin) ||
      (s.enclosing && !p.declarations_.contains(s.enclosing))) {
    return;
  }
  std::vector<IdentityType> arguments;
  std::optional<std::vector<IdentityType>> variadic;
  if (s.variadic) {
    variadic.emplace();
  }
  for (auto [inputs, outputs] : {std::pair{&s.arguments, &arguments},
                                 std::pair{s.variadic ? &*s.variadic : nullptr,
                                           variadic ? &*variadic : nullptr}}) {
    if (!inputs) {
      continue;
    }
    for (auto input : *inputs) {
      if (!local(input, p.programId_, types_.size()) ||
          state(input) != RecordState::Complete) {
        return;
      }
      const auto& type = p.types().get(input);
      IdentityType recipe;
      if (type.kind == TypeKind::Nominal) {
        recipe.kind = IdentityType::Kind::Nominal;
        recipe.declaration = type.declaration;
      } else {
        if (!type.persistentId) {
          return;
        }
        recipe.kind = IdentityType::Kind::Exact;
        recipe.exact = type.persistentId;
      }
      outputs->push_back(std::move(recipe));
    }
  }
  auto canonical = registry_->registerSpecialization(
      id, s.origin, s.enclosing, std::move(arguments), std::move(variadic));
  if (canonical != id) {
    support::logAndThrowError(
        "Specialization already has another declaration identity");
  }
}

void SemanticUnitBuilder::resolvePersistentIds(PersistentIdTarget target) {
  auto& p = active();
  std::vector<PersistentIdTarget> pending{target};
  bool initial = true;
  while (!pending.empty()) {
    auto [declaration, index] = pending.back();
    pending.pop_back();
    bool changed = false;
    if (declaration) {
      auto id = p.declarations_.ids_[index];
      registerIdentity(id);
      if (registry_->getPersistentId(id)) {
        changed = resolvedDeclarations_.insert(id).second;
      }
    } else {
      auto value = readyPersistentId(TypeId(p.programId_, index + 1));
      auto& stored = p.types_->records_[index].persistentId;
      if (value) {
        changed = !stored;
        stored = std::move(value);
      }
    }
    if (initial || changed) {
      const auto& dependents = declaration ? declarationIdDependents_[index]
                                           : typeIdDependents_[index];
      pending.insert(pending.end(), dependents.begin(), dependents.end());
    }
    initial = false;
  }
}

void SemanticUnitBuilder::bindPersistentId(
    DeclarationId id,
    const semantic_analysis::PersistentDeclarationId& persistentId) {
  auto& p = active();
  auto index = p.declarations_.getDeclarationPosition(id);
  if (getDeclarationSpecialization(id)) {
    support::logAndThrowError(
        "Specialization persistent IDs are assigned from their inputs");
  }
  registry_->bindPersistentId(id, persistentId);
  resolvePersistentIds({true, index});
}

semantic_analysis::PersistentTypeId SemanticUnitBuilder::persistentId(
    TypeId id) const {
  return active().persistentId(id);
}

semantic_analysis::PersistentDeclarationId SemanticUnitBuilder::persistentId(
    DeclarationId id) const {
  getDeclarationSpecialization(id);
  return registry_->requirePersistentId(id);
}

void SemanticUnitBuilder::resolveFieldInitialization(SemanticNodeId id,
                                                     bool startsLife) {
  auto& program = active();
  const auto index = id.checkedIndex(program.programId_, nodes_.size());
  require(nodes_[index] == RecordState::Complete,
          "Field initialization requires a completed store");
  const auto* assignment =
      dynamic_cast<const AssignNode*>(program.tree_.records_[index].get());
  require(assignment && program.tree().node(assignment->storage).kind() ==
                            SemanticNodeKind::Field,
          "Only a field assignment has constructor initialization behavior");
  auto resolved = std::make_unique<AssignNode>(*assignment);
  resolved->initializes = startsLife;
  program.tree_.records_[index] = std::move(resolved);
}

SemanticNodeId SemanticUnitBuilder::buildArrayQuery(TypeId type,
                                                    SourceOrigin origin,
                                                    SemanticNodeId array,
                                                    SemanticNodeId dimension) {
  ArrayQueryNode node(type, origin, array, dimension);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildAssign(
    TypeId type, ValueCategory category, SourceOrigin origin,
    SemanticNodeId storage, SemanticNodeId value, bool initializes,
    SemanticNodeId resultValue) {
  AssignNode node(type, category, origin, storage, value, initializes,
                  resultValue);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildDereference(TypeId type,
                                                     SourceOrigin origin,
                                                     SemanticNodeId reference) {
  DereferenceNode node(type, origin, reference);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildField(TypeId type,
                                               ValueCategory category,
                                               SourceOrigin origin,
                                               SemanticNodeId base,
                                               DeclarationId field) {
  FieldNode node(type, category, origin, base, field);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildIndex(
    TypeId type, ValueCategory category, SourceOrigin origin,
    SemanticNodeId base, SemanticNodeId index,
    std::vector<SemanticNodeId> additionalIndices) {
  IndexNode node(type, category, origin, base, index);
  node.additionalIndices = std::move(additionalIndices);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildLoad(TypeId type,
                                              ValueCategory category,
                                              SourceOrigin origin,
                                              SemanticNodeId storage) {
  LoadNode node(type, category, origin, storage);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildMaterialize(TypeId type,
                                                     SourceOrigin origin,
                                                     SemanticNodeId value) {
  MaterializeNode node(type, origin, value);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildRawMemory(
    TypeId type, SourceOrigin origin, TypeId elementType,
    SemanticNodeId pointer, SemanticNodeId index, SemanticNodeId storedValue,
    bool destroysValue) {
  RawMemoryNode node(type, origin, elementType, pointer, index, storedValue);
  node.destroysValue = destroysValue;
  if (destroysValue) {
    node.category = ValueCategory::Statement;
  }
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildStaticPointerQuery(
    TypeId type, SourceOrigin origin, SemanticNodeId pointer, bool raw) {
  StaticPointerQueryNode node(type, origin, pointer, raw);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildStorage(TypeId type,
                                                 ValueCategory category,
                                                 SourceOrigin origin,
                                                 DeclarationId declaration) {
  StorageNode node(type, category, origin, declaration);
  return add(node);
}

bool SemanticUnitBuilder::referenceResult(SemanticNodeId id) const {
  const auto node = this->getNode(id);
  if (const auto* block = dynamic_cast<const BlockNode*>(node.get())) {
    return !block->operations.empty() &&
           referenceResult(block->operations.back());
  }
  if (const auto* unsafe = dynamic_cast<const UnsafeNode*>(node.get())) {
    return referenceResult(unsafe->body);
  }
  return node->kind() == SemanticNodeKind::Dereference;
}

SemanticNodeId SemanticUnitBuilder::storage(DeclarationId declaration,
                                            TypeId type, SourceOrigin source) {
  return buildStorage(type, ValueCategory::Storage, source, declaration);
}

SemanticNodeId SemanticUnitBuilder::place(SemanticNodeId storage,
                                          SourceOrigin source) {
  const auto id = getNode(storage)->type;
  const auto selected = type(id);
  if (selected.kind != TypeKind::Reference) {
    return storage;
  }
  return buildDereference(selected.element, source,
                          buildLoad(id, ValueCategory::Value, source, storage));
}

SemanticUnit& SemanticUnitBuilder::active() const {
  require(bool(program_), "Semantic builder has already published");
  return *program_;
}

void SemanticUnitBuilder::retainDeclarationIdentities() {
  auto& p = active();
  for (auto id : p.declarations_.ids()) {
    auto& record =
        p.declarations_.entries_[p.declarations_.getDeclarationPosition(id)]
            .declaration;
    if (record) {
      if (const auto& key = registry_->getPersistentId(id)) {
        p.declarations_.assignPersistentId(id, *key);
      }
    }
  }
}

std::unique_ptr<const SemanticSnapshot> SemanticUnitBuilder::takeSnapshot() {
  retainDeclarationIdentities();
  auto types = std::shared_ptr<TypeTable>(new TypeTable(active().programId_));
  types->records_ = active().types_->records_;
  types->retained_ = active().types_->retained_;
  active().types_ = std::move(types);
  return std::unique_ptr<const SemanticSnapshot>(new SemanticSnapshot(
      std::move(program_), std::move(nodes_), std::move(types_)));
}

void SemanticUnitBuilder::addInitialization(
    const Initialization& initialization) {
  active().initialization_.push_back(initialization);
}

void SemanticUnitBuilder::addTargetAssertion(SemanticNodeId assertion) {
  active().targetAssertions_.push_back(assertion);
}

void SemanticUnitBuilder::selectPublishedTypes() {
  auto& program = active();
  auto selected = std::shared_ptr<TypeTable>(new TypeTable(program.programId_));
  selected->records_ = program.types_->records_;
  selected->retained_.assign(selected->records_.size(), true);
  bool changed;
  do {
    changed = false;
    for (size_t i = 0; i < selected->records_.size(); ++i) {
      if (!selected->retained_[i]) {
        continue;
      }
      const auto& type = selected->records_[i];
      bool retain =
          !type.declaration || program.declarations_.contains(type.declaration);
      for (auto declaration : type.members) {
        retain = retain && program.declarations_.contains(declaration);
      }
      auto inputs = type.parameters;
      if (type.receiver) {
        inputs.push_back(type.receiver);
      }
      inputs.insert(inputs.end(), type.interfaces.begin(),
                    type.interfaces.end());
      inputs.push_back(type.element);
      inputs.push_back(type.result);
      for (auto input : inputs) {
        if (input) {
          retain =
              retain && selected->retained_[input.checkedIndex(
                            program.programId_, selected->records_.size())];
        }
      }
      if (!retain) {
        selected->retained_[i] = false;
        changed = true;
      }
    }
  } while (changed);
  for (size_t i = 0; i < selected->records_.size(); ++i) {
    if (!selected->retained_[i]) {
      selected->records_[i] = {};
    }
  }
  program.types_ = std::move(selected);
}

std::unique_ptr<const SemanticUnit> SemanticUnitBuilder::publish() {
  for (size_t i = 0; i < types_.size(); ++i) {
    const TypeId id(active().programId_, i + 1);
    if (active().types().get(id).kind == TypeKind::Nominal) {
      trackPersistentIdDependencies(id);
      resolvePersistentIds({false, i});
    }
  }
  // Frontend assignments use the same registry. Refresh structural type caches
  // before validating the published records.
  for (size_t index = 0; index < active().declarations_.size(); ++index) {
    resolvePersistentIds({true, index});
  }
  selectPublishedTypes();
  validate();
  completeOwnershipEffects();
  retainDeclarationIdentities();
  active().declarations_.buildIndexes();
  return std::move(program_);
}

using ast::ExprAST;

void SemanticUnitBuilder::constructResult(const ExprAST& expression,
                                          program::SemanticNodeId result,
                                          program::TypeId resultType) {
  const auto type = this->type(resultType);
  if (type.kind == program::TypeKind::Reference) {
    construction_.places.insert_or_assign(
        &expression,
        this->buildDereference(type.element, origin(expression), result));
  } else {
    construction_.nodes.insert_or_assign(&expression, result);
  }
}

void SemanticUnitBuilder::constructStaticPointerQuery(
    const ast::CallExprAST& call, const ast::MemberAccessAST& member,
    sun::types::TypePtr resultType) {
  if (!constructionEnabled()) {
    return;
  }
  construction_.nodes.insert_or_assign(
      &call,
      this->buildStaticPointerQuery(this->type(resultType), this->origin(call),
                                    this->node(*member.getObject()),
                                    member.getMemberName() == "raw"));
}

void SemanticUnitBuilder::constructRawReference(
    const ast::GenericCallAST& call, sun::types::TypePtr resultType) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto source = this->origin(call);
  const auto type = this->type(resultType);
  const auto& argument = *call.getArgs().at(0);
  if (call.getFunctionName() == "_address_of") {
    const auto place = construction_.places.find(&argument);
    if (place == construction_.places.end()) {
      support::logAndThrowError(
          "_address_of<T>() requires an addressable expression (variable, "
          "field, array element, or this)",
          call.getLocation());
    }
    construction_.nodes.insert_or_assign(
        &call, this->buildConvert(type, ValueCategory::Value, source,
                                  place->second, ConversionKind::AddressOf));
    return;
  }
  TypeRecord pointer;
  pointer.kind = TypeKind::Pointer;
  pointer.element = this->type(type).element;
  auto value = this->node(argument);
  if (this->type(this->getNode(value)->type).kind == TypeKind::NullPointer) {
    value = this->convertCheckedValue(value, this->internType(pointer), source);
  }
  const auto converted = this->buildConvert(
      type, ValueCategory::Value, source, value,
      ConversionKind::RawPointerAsReference,
      {.retainPointerLifetime =
           argument.getType() == ast::ASTNodeType::VARIABLE_REFERENCE});
  construction_.places.insert_or_assign(
      &call,
      this->buildDereference(this->type(type).element, source, converted));
}

void SemanticUnitBuilder::constructRawMemory(const ast::GenericCallAST& call,
                                             sun::types::TypePtr resultType,
                                             sun::types::TypePtr elementType) {
  if (!constructionEnabled()) {
    return;
  }
  const auto source = this->origin(call);
  const auto element = this->type(elementType);
  const auto pointer = this->node(*call.getArgs().at(0));
  const auto index = this->convertCheckedValue(
      this->node(*call.getArgs().at(1)), this->type(sun::types::Types::Int64()),
      source, true);
  const auto value =
      call.getFunctionName() == "_store"
          ? this->convertCheckedValue(this->node(*call.getArgs().at(2)),
                                      element, source)
          : program::SemanticNodeId{};
  construction_.nodes.insert_or_assign(
      &call, this->buildRawMemory(this->type(resultType), source, element,
                                  pointer, index, value));
}

void SemanticUnitBuilder::constructScalarLifetime(
    const ast::GenericCallAST& call, sun::types::TypePtr storageType,
    DeclarationId constructor) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto source = this->origin(call);
  const auto unit = this->type(sun::types::Types::Void());
  auto pointer = this->node(*call.getArgs().front());
  const auto element = this->type(storageType);
  pointer = this->convertCheckedValue(
      pointer, this->type(sun::types::Types::RawPointer(storageType)), source);
  if (call.getFunctionName() == "_deinit") {
    construction_.nodes.insert_or_assign(
        &call,
        this->buildRawMemory(
            unit, source, element, pointer,
            this->constant(this->type(sun::types::Types::Int64()), source, 0),
            {}, true));
    return;
  }
  if (constructor) {
    const auto& function = semanticFunction(constructor);
    const auto signature = this->type(function.type);
    std::vector<SemanticNodeId> arguments;
    arguments.push_back(
        this->buildConvert(signature.receiver, ValueCategory::Value, source,
                           pointer, ConversionKind::RawPointerAsReference));
    for (size_t index = 1; index < call.getArgs().size(); ++index) {
      arguments.push_back(this->argument(
          *call.getArgs()[index], signature.parameters.at(index - 1), source));
    }
    construction_.nodes.insert_or_assign(
        &call, this->buildCall(unit, ValueCategory::Value, source,
                               this->reserveSemanticDeclaration(constructor),
                               function.type, arguments));
    return;
  }
  if (storageType->isClass() && call.getArgs().size() > 1) {
    support::logAndThrowError(
        "Raw class initialization has no selected constructor for these "
        "arguments",
        call.getLocation());
  }
  SemanticNodeId value;
  if (call.getArgs().size() == 2) {
    value = this->argument(*call.getArgs()[1], element, source);
  } else {
    value = this->buildConstant(
        element, ValueCategory::Value, source, {},
        ConstantEvalResult{element, ConstantEvalResultKind::Zero});
  }
  construction_.nodes.insert_or_assign(
      &call,
      this->buildRawMemory(
          unit, source, element, pointer,
          this->constant(this->type(sun::types::Types::Int64()), source, 0),
          value));
}

void SemanticUnitBuilder::constructAlignedAllocation(
    const ast::GenericCallAST& call, sun::types::TypePtr resultType,
    sun::types::TypePtr storageType) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto source = this->origin(call);
  const auto integer = this->type(sun::types::Types::Int64());
  const auto bytes = this->convertCheckedValue(
      this->node(*call.getArgs().front()), integer, source, true);
  const auto alignment =
      this->buildTypeQuery(integer, source, this->type(storageType), true);
  construction_.nodes.insert_or_assign(
      &call, this->buildIntrinsic(
                 this->type(resultType), ValueCategory::Value, source,
                 sun::intrinsics::Intrinsic::AlignedAlloc, {bytes, alignment}));
}

void SemanticUnitBuilder::constructRuntimeOperation(
    const ast::GenericCallAST& call, sun::types::TypePtr resultType,
    sun::types::TypePtr selectedType) {
  if (!constructionEnabled()) {
    return;
  }
  const auto operation = sun::intrinsics::getIntrinsic(call.getFunctionName());
  const auto selected = this->type(selectedType);
  std::vector<program::SemanticNodeId> operands;
  const auto source = this->origin(call);
  if (operation == sun::intrinsics::Intrinsic::Spawn) {
    const auto signature = this->type(selected);
    for (size_t index = 0; index < call.getArgs().size(); ++index) {
      operands.push_back(this->argument(
          *call.getArgs()[index],
          index ? signature.parameters.at(index - 1) : selected, source));
    }
  } else if (operation == sun::intrinsics::Intrinsic::CreateInterface ||
             operation == sun::intrinsics::Intrinsic::AssertCLayout) {
    for (const auto& argument : call.getArgs()) {
      operands.push_back(this->node(*argument));
    }
  } else if (operation == sun::intrinsics::Intrinsic::EnumFromInt) {
    const auto& argument = *call.getArgs().front();
    operands.push_back(
        this->argument(argument,
                       this->type(sun::types::unwrapRef(
                           sourceContext().expressionFacts().get(argument))),
                       source));
  } else {
    if (call.getArgs().size() != 1) {
      support::logAndThrowError(
          "Generic runtime operation requires one operand", call.getLocation());
    }
    operands.push_back(this->node(*call.getArgs().front()));
  }
  program::ResolvedIntrinsic node{this->type(resultType),
                                  resultType->isVoid()
                                      ? program::ValueCategory::Statement
                                      : program::ValueCategory::Value,
                                  source, operation, std::move(operands)};
  node.typeArgument = selected;
  if (operation == sun::intrinsics::Intrinsic::EnumFromInt) {
    const auto& option = static_cast<const sun::types::EnumType&>(*resultType);
    node.successVariant = this->reserveSemanticDeclaration(
        option.getVariant("Some")->declarationId);
    node.failureVariant = this->reserveSemanticDeclaration(
        option.getVariant("None")->declarationId);
  }
  const auto result = this->buildIntrinsic(node);
  if (operation == sun::intrinsics::Intrinsic::AssertCLayout) {
    this->addTargetAssertion(result);
  }
  constructResult(call, result, node.type);
}

void SemanticUnitBuilder::constructIntrinsic(const ast::ExprAST& call,
                                             sun::types::TypePtr signature) {
  if (!constructionEnabled()) {
    return;
  }
  const auto& function =
      static_cast<const sun::types::FunctionType&>(*signature);
  const auto* ordinary = dynamic_cast<const ast::CallExprAST*>(&call);
  const auto* generic = dynamic_cast<const ast::GenericCallAST*>(&call);
  const auto& arguments = ordinary ? ordinary->getArgs() : generic->getArgs();
  const auto& name = ordinary ? static_cast<const ast::VariableReferenceAST&>(
                                    *ordinary->getCallee())
                                    .getName()
                              : generic->getFunctionName();
  std::vector<program::SemanticNodeId> operands;
  for (size_t index = 0; index < arguments.size(); ++index) {
    operands.push_back(this->argument(
        *arguments[index], this->type(function.getParamTypes().at(index)),
        this->origin(call)));
  }
  program::ResolvedIntrinsic node{
      this->type(function.getReturnType()),
      function.getReturnType()->isVoid() ? program::ValueCategory::Statement
                                         : program::ValueCategory::Value,
      this->origin(call), sun::intrinsics::getIntrinsic(name),
      std::move(operands)};
  if (node.operation == sun::intrinsics::Intrinsic::ExceptionTraceFrames ||
      node.operation == sun::intrinsics::Intrinsic::ExceptionTraceStatus) {
    const ast::ExprAST* operand = arguments.front().get();
    while (operand->getType() == ast::ASTNodeType::PAREN_EXPR) {
      operand = static_cast<const ast::ParenExprAST*>(operand)->getInner();
    }
    if (operand->getType() != ast::ASTNodeType::VARIABLE_REFERENCE) {
      support::logAndThrowError(
          "Exception trace extraction requires a direct active catch binding",
          call.getLocation());
    }
    node.exceptionBinding = this->reserveSemanticDeclaration(
        sourceContext().expressionFacts().target(*(operand)));
  }
  const auto result = this->buildIntrinsic(node);
  if (node.operation == sun::intrinsics::Intrinsic::AssertCTarget) {
    this->addTargetAssertion(result);
  }
  constructResult(call, result, node.type);
}

void SemanticUnitBuilder::constructDivisionOverflow(
    const ast::CallExprAST& call, sun::types::TypePtr operandType) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto source = this->origin(call);
  const auto integer = this->type(operandType);
  const auto boolean = this->type(sun::types::Types::Bool());
  const auto left = this->convertCheckedValue(this->node(*call.getArgs().at(0)),
                                              integer, source);
  const auto right = this->convertCheckedValue(
      this->node(*call.getArgs().at(1)), integer, source);
  SemanticNodeId result;
  if (operandType->isUnsigned()) {
    result =
        this->buildBlock(boolean, ValueCategory::Value, source,
                         {left, right, this->constant(boolean, source, 0)});
  } else {
    const auto minimum = this->constant(
        integer, source, uint64_t{1} << (operandType->numericBitWidth() - 1));
    const auto minusOne = this->constant(integer, source, UINT64_MAX);
    const auto minimumLeft = this->buildCompare(
        boolean, source, ComparisonOperation::Equal, false, left, minimum);
    const auto negativeRight = this->buildCompare(
        boolean, source, ComparisonOperation::Equal, false, right, minusOne);
    result =
        this->buildIntegerBinary(boolean, source, IntegerBinaryOperation::And,
                                 minimumLeft, negativeRight);
  }
  construction_.nodes.insert_or_assign(&call, result);
}

void SemanticUnitBuilder::constructTypeTest(const ast::GenericCallAST& call,
                                            bool matches) {
  if (!constructionEnabled()) {
    return;
  }
  construction_.nodes.insert_or_assign(
      &call, this->buildTypeTest(this->type(sun::types::Types::Bool()),
                                 this->origin(call),
                                 this->node(*call.getArgs().front()), matches));
}

void SemanticUnitBuilder::constructTypeQuery(const ast::GenericCallAST& call,
                                             sun::types::TypePtr resultType,
                                             sun::types::TypePtr queriedType) {
  if (!constructionEnabled()) {
    return;
  }
  construction_.nodes.insert_or_assign(
      &call, this->buildTypeQuery(this->type(resultType), this->origin(call),
                                  this->type(queriedType),
                                  call.getFunctionName() == "_alignof"));
}

void SemanticUnitBuilder::constructValue(const ast::GenericCallAST& call,
                                         sun::types::TypePtr resultType) {
  if (!constructionEnabled()) {
    return;
  }
  const ExprAST& expression = call;
  if (construction_.nodes.contains(&call) ||
      construction_.places.contains(&call)) {
    return;
  }
  using namespace program;
  const auto source = this->origin(expression);
  SemanticNodeId result;

  const auto value = this->node(*call.getArgs().front());
  const auto target = this->type(resultType);
  result = call.getFunctionName() == "_bitcast"
               ? this->buildConvert(target, ValueCategory::Value, source, value,
                                    ConversionKind::Bitcast)
               : this->convertCheckedValue(value, target, source);

  construction_.nodes.insert_or_assign(&expression, result);
}

void SemanticUnitBuilder::constructValue(const ast::CallExprAST& call,
                                         DeclarationId target,
                                         sun::types::TypePtr resultType) {
  if (!constructionEnabled()) {
    return;
  }
  const ExprAST& expression = call;
  if (construction_.nodes.contains(&call) ||
      construction_.places.contains(&call)) {
    return;
  }
  using namespace program;
  const auto source = this->origin(expression);
  SemanticNodeId result;

  const auto& function = semanticFunction(target);
  const auto signature = this->type(function.type);
  std::vector<SemanticNodeId> arguments;
  auto calleeSignature = signature;
  calleeSignature.receiver = {};
  this->addSourceValue({this->origin(*call.getCallee()),
                        this->internType(calleeSignature),
                        this->reserveSemanticDeclaration(target)});
  if (function.receiver) {
    const auto* member =
        dynamic_cast<const ast::MemberAccessAST*>(call.getCallee());
    if (!member) {
      support::logAndThrowError("Method call requires its selected receiver",
                                call.getLocation());
    }
    arguments.push_back(
        this->argument(*member->getObject(), signature.receiver, source));
  }
  for (size_t i = 0; i < call.getArgs().size(); ++i) {
    if (i < signature.parameters.size()) {
      arguments.push_back(this->argument(*call.getArgs()[i],
                                         signature.parameters.at(i), source));
      continue;
    }
    if (!signature.isCVariadic) {
      support::logAndThrowError(
          "Call has more operands than its selected signature",
          call.getLocation());
    }
    auto value = this->node(*call.getArgs()[i]);
    if (auto representation =
            this->enumRepresentation(this->getNode(value)->type)) {
      value = this->convertCheckedValue(value, representation, source);
    }
    auto type = this->type(this->getNode(value)->type);
    if (type.kind == TypeKind::StaticPointer) {
      type.kind = TypeKind::Pointer;
      value = this->convertCheckedValue(value, this->internType(type), source);
    } else if (type.kind == TypeKind::Float && type.bitWidth < 64) {
      type.bitWidth = 64;
      value = this->convertCheckedValue(value, this->internType(type), source);
    } else if ((type.kind == TypeKind::Integer && type.bitWidth < 32) ||
               type.kind == TypeKind::Bool) {
      value = this->convertCheckedValue(value,
                                        this->type(sun::types::Types::Int32()),
                                        source, type.kind == TypeKind::Bool);
    }
    arguments.push_back(value);
  }
  std::optional<size_t> interfaceSlot;
  if (function.definition == DefinitionKind::Contract) {
    const auto& members =
        this->type(this->type(signature.receiver).element).members;
    interfaceSlot = std::find(members.begin(), members.end(),
                              this->reserveSemanticDeclaration(target)) -
                    members.begin();
  }
  result = this->buildCall(signature.result, ValueCategory::Value, source,
                           this->reserveSemanticDeclaration(target),
                           function.type, arguments, interfaceSlot);

  const auto selectedResult =
      resultType ? this->type(resultType) : signature.result;
  if (selectedResult != signature.result) {
    result = this->buildConvert(
        selectedResult, ValueCategory::Value, source, result,
        ConversionKind::MethodResultView,
        {.method = this->reserveSemanticDeclaration(target)});
  }
  constructResult(expression, result, selectedResult);
}

void SemanticUnitBuilder::constructValue(const ast::GenericCallAST& call,
                                         DeclarationId target) {
  if (!constructionEnabled()) {
    return;
  }
  if (construction_.nodes.contains(&call) ||
      construction_.places.contains(&call)) {
    return;
  }
  const auto& function = semanticFunction(target);
  const auto signature = this->type(function.type);
  const auto source = this->origin(call);
  std::vector<program::SemanticNodeId> arguments;
  for (size_t i = 0; i < call.getArgs().size(); ++i) {
    arguments.push_back(
        this->argument(*call.getArgs()[i], signature.parameters.at(i), source));
  }
  const auto result = this->buildCall(
      signature.result, program::ValueCategory::Value, source,
      this->reserveSemanticDeclaration(target), function.type, arguments);
  constructResult(call, result, signature.result);
}

void SemanticUnitBuilder::constructIndirectCall(const ast::CallExprAST& call,
                                                sun::types::TypePtr resolved) {
  if (!constructionEnabled()) {
    return;
  }
  if (construction_.nodes.contains(&call) ||
      construction_.places.contains(&call)) {
    return;
  }
  using namespace program;
  const auto signatureId = this->type(sun::types::unwrapRef(resolved));
  const auto signature = this->type(signatureId);
  const auto source = this->origin(call);
  const auto callable = this->node(*call.getCallee());
  std::vector<SemanticNodeId> arguments;
  for (size_t i = 0; i < call.getArgs().size(); ++i) {
    arguments.push_back(
        this->argument(*call.getArgs()[i], signature.parameters.at(i), source));
  }
  const auto result =
      this->buildCall(signature.result, ValueCategory::Value, source, {},
                      signatureId, arguments, {}, {.callable = callable});
  constructResult(call, result, signature.result);
}

void SemanticUnitBuilder::beginLoopConstruction() {
  if (constructionEnabled()) {
    construction_.loops.push_back(this->reserveNode());
  }
}

void SemanticUnitBuilder::finishLoopConstruction(const ExprAST& expression,
                                                 const ExprAST* condition,
                                                 const ExprAST& body,
                                                 const ExprAST* step,
                                                 const ExprAST* initializer) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto id = construction_.loops.back();
  construction_.loops.pop_back();
  const auto source = this->origin(expression);
  const auto unit = this->type(sun::types::Types::Void());
  SemanticNodeId test;
  if (condition) {
    test = this->node(*condition);
    const auto type = this->getNode(test)->type;
    if (this->type(type).kind != TypeKind::Bool) {
      test = this->buildCompare(
          this->type(sun::types::Types::Bool()), source,
          this->comparison(ComparisonOperation::NotEqual, type), false, test,
          this->constant(type, source, 0));
    }
  }
  auto bodyId = this->node(body);
  if (this->getNode(bodyId)->kind() != SemanticNodeKind::Block) {
    bodyId = this->buildBlock(unit, ValueCategory::Statement,
                              this->origin(body), {bodyId});
  }
  this->finishLoopConstruction(id, unit, source, test, bodyId,
                               step ? this->node(*step) : SemanticNodeId{});
  construction_.nodes.insert_or_assign(
      &expression,
      initializer ? this->buildBlock(unit, ValueCategory::Statement, source,
                                     {this->node(*initializer), id})
                  : id);
}

void SemanticUnitBuilder::beginIterationConstruction(
    const ast::ForInExprAST& loop, sun::types::TypePtr bindingType) {
  if (!constructionEnabled()) {
    return;
  }
  BindingDeclarationRecord binding;
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(
          sourceContext().declarationRegistry().getDeclarationId(loop));
  binding.name = loop.getLoopVar();
  binding.type = this->type(bindingType);
  binding.owner = this->reserveSemanticDeclaration(identity.owner);
  binding.module = identity.module
                       ? this->reserveSemanticDeclaration(identity.module)
                       : DeclarationId{};
  binding.origins = {this->origin(loop)};
  construction_.declarationTypes.emplace(
      sourceContext().declarationRegistry().getDeclarationId(loop),
      binding.type);
  this->defineDeclaration(
      this->reserveSemanticDeclaration(
          sourceContext().declarationRegistry().getDeclarationId(loop)),
      binding);
  beginLoopConstruction();
}

void SemanticUnitBuilder::finishIterationConstruction(
    const ast::ForInExprAST& loop, const sun::types::ClassMethod* factory,
    const sun::types::ClassMethod& next) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto source = this->origin(loop);
  const auto unit = this->type(sun::types::Types::Void());
  const auto id = construction_.loops.back();
  construction_.loops.pop_back();
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(
          sourceContext().declarationRegistry().getDeclarationId(loop));
  std::vector<SemanticNodeId> operations;
  /** Retain one computed owner until the enclosing iteration scope exits. */
  auto retain = [&](SemanticNodeId value, const std::string& name) {
    const auto local =
        sourceContext().state().declarationRegistry.registerDeclaration(
            semantic_analysis::DeclarationKind::Variable, name, identity.owner,
            identity.module, {},
            sourceContext().declarationRegistry().getDeclarationId(loop), name);
    VariableDeclarationRecord record;
    record.name = name;
    record.type = this->getNode(value)->type;
    record.owner = this->reserveSemanticDeclaration(identity.owner);
    record.module = identity.module
                        ? this->reserveSemanticDeclaration(identity.module)
                        : DeclarationId{};
    record.origins = {source};
    this->defineDeclaration(this->reserveSemanticDeclaration(local), record);
    construction_.declarationTypes.emplace(local, record.type);
    const auto storage = this->storage(local, source);
    operations.push_back(this->buildAssign(unit, ValueCategory::Statement,
                                           source, storage, value, true));
    return storage;
  };
  const auto existing = construction_.places.find(loop.getIterable());
  const auto container =
      existing != construction_.places.end()
          ? existing->second
          : retain(this->node(*loop.getIterable()), "iteration.container");
  /** Borrow the selected protocol storage with its declared receiver
   * permissions. */
  auto borrow = [&](SemanticNodeId storage, TypeId type) {
    return this->buildConvert(type, ValueCategory::Value, source, storage,
                              this->type(type).isMutable
                                  ? ConversionKind::BorrowMutable
                                  : ConversionKind::Borrow);
  };
  auto iterator = container;
  if (factory) {
    const auto& function = semanticFunction(factory->declarationId);
    const auto signature = this->type(function.type);
    if (this->type(signature.result).kind != TypeKind::Nominal) {
      support::logAndThrowError(
          "iter() must return a class type with a next() method",
          loop.getLocation());
    }
    const auto call = this->buildCall(
        signature.result, ValueCategory::Value, source,
        this->reserveSemanticDeclaration(factory->declarationId), function.type,
        {borrow(container, signature.receiver)});
    iterator = retain(call, "iteration.iterator");
  }
  const auto& function = semanticFunction(next.declarationId);
  const auto signature = this->type(function.type);
  auto value = this->buildCall(
      signature.result, ValueCategory::Value, source,
      this->reserveSemanticDeclaration(next.declarationId), function.type,
      {borrow(iterator, signature.receiver),
       borrow(container, signature.parameters.at(0))});
  if (this->type(signature.result).kind == TypeKind::Reference) {
    const auto element = this->type(signature.result).element;
    value = this->buildLoad(element, ValueCategory::Value, source,
                            this->buildDereference(element, source, value));
  }
  const auto& option = static_cast<const sun::types::EnumType&>(
      *sun::types::unwrapRef(next.returnType));
  MatchArm some;
  some.kind = PatternKind::Variant;
  some.origin = source;
  some.variants = {this->reserveSemanticDeclaration(
      option.getVariant("Some")->declarationId)};
  some.bindings = {
      {this->reserveSemanticDeclaration(
           sourceContext().declarationRegistry().getDeclarationId(loop)),
       0,
       construction_.declarationTypes.at(
           sourceContext().declarationRegistry().getDeclarationId(loop)),
       source}};
  some.body = this->node(*loop.getBody());
  if (this->getNode(some.body)->kind() != SemanticNodeKind::Block) {
    some.body =
        this->buildBlock(unit, ValueCategory::Statement, source, {some.body});
  }
  MatchArm none;
  none.kind = PatternKind::Wildcard;
  none.origin = source;
  none.body = this->buildBlock(
      unit, ValueCategory::Statement, source,
      {this->buildLoopExit(unit, ValueCategory::Statement, source, id, false)});
  const auto match = this->buildMatch(unit, ValueCategory::Statement, source,
                                      value, {some, none});
  const auto body =
      this->buildBlock(unit, ValueCategory::Statement, source, {match});
  this->finishLoopConstruction(id, unit, source, {}, body);
  operations.push_back(id);
  const auto result = this->type(sun::types::Types::Float64());
  operations.push_back(this->constant(result, source, 0));
  construction_.nodes.insert_or_assign(
      &loop,
      this->buildBlock(result, ValueCategory::Value, source, operations));
}

void SemanticUnitBuilder::constructLoopExit(const ExprAST& expression,
                                            bool isContinue) {
  if (!constructionEnabled()) {
    return;
  }
  if (construction_.loops.empty()) {
    support::logAndThrowError(isContinue
                                  ? "'continue' statement not within a loop"
                                  : "'break' statement not within a loop");
  }
  construction_.nodes.insert_or_assign(
      &expression, this->buildLoopExit(this->type(sun::types::Types::Void()),
                                       program::ValueCategory::Statement,
                                       this->origin(expression),
                                       construction_.loops.back(), isContinue));
}

void SemanticUnitBuilder::constructBlock(const ast::BlockExprAST& block) {
  if (!constructionEnabled()) {
    return;
  }
  if (construction_.activeFunctions.empty() &&
      sourceContext().currentFunctionScope() &&
      sourceContext().isInMoonScope()) {
    return;
  }
  if (block.producesValue() && !block.getBody().empty()) {
    const auto place = construction_.places.find(block.getBody().back().get());
    if (place != construction_.places.end()) {
      std::vector<program::SemanticNodeId> operations;
      for (size_t i = 0; i + 1 < block.getBody().size(); ++i) {
        operations.push_back(this->node(*block.getBody()[i]));
      }
      operations.push_back(place->second);
      construction_.places.insert_or_assign(
          &block, this->buildBlock(this->getNode(place->second)->type,
                                   program::ValueCategory::Storage,
                                   this->origin(block), operations));
      return;
    }
  }
  std::vector<program::SemanticNodeId> operations;
  for (const auto& statement : block.getBody()) {
    operations.push_back(this->node(*statement));
  }
  auto type = this->type(sun::types::Types::Void());
  auto category = program::ValueCategory::Statement;
  if (block.producesValue() && !operations.empty()) {
    const auto lastKind = block.getBody().back()->getType();
    if (lastKind == ast::ASTNodeType::VARIABLE_CREATION ||
        lastKind == ast::ASTNodeType::VARIABLE_ASSIGNMENT) {
      auto assigned = this->getNode(operations.back());
      if (assigned->kind() == program::SemanticNodeKind::Block) {
        assigned =
            this->getNode(static_cast<const program::BlockNode&>(*assigned)
                              .operations.back());
      }
      const auto storage =
          static_cast<const program::AssignNode&>(*assigned).storage;
      operations.push_back(this->buildLoad(
          this->getNode(storage)->type, program::ValueCategory::Value,
          this->origin(*block.getBody().back()), storage));
    }
    const auto last = this->getNode(operations.back());
    if (last->category == program::ValueCategory::Value &&
        this->type(last->type).kind != program::TypeKind::Void) {
      type = last->type;
      category = last->category;
    }
  }
  construction_.nodes.insert_or_assign(
      &block,
      this->buildBlock(type, category, this->origin(block), operations));
}

void SemanticUnitBuilder::constructMatch(const ast::MatchExprAST& match,
                                         sun::types::TypePtr resultType) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  if (match.getArms().empty()) {
    support::logAndThrowError("Match expression must have at least one arm",
                              match.getLocation());
  }
  const auto source = this->origin(match);
  const auto value = this->node(*match.getDiscriminant());
  auto comparisonValue = value;
  auto comparisonType = this->getNode(value)->type;
  auto result = this->type(resultType);
  auto category =
      resultType->isVoid() ? ValueCategory::Statement : ValueCategory::Value;
  // Preserve the existing zero result when arm representations differ.
  std::optional<program::TypeId> firstValue;
  bool mismatchedValues = false;
  for (const auto& arm : match.getArms()) {
    if (this->type(result).kind == TypeKind::Reference) {
      break;
    }
    const auto body = this->getNode(this->node(*arm.body));
    if (body->category == ValueCategory::Value &&
        (arm.isWildcard || this->type(body->type).kind != TypeKind::Void)) {
      if (firstValue) {
        mismatchedValues |=
            this->scalarWidth(*firstValue) != this->scalarWidth(body->type) ||
            (this->type(*firstValue).kind == TypeKind::Float) !=
                (this->type(body->type).kind == TypeKind::Float);
      } else {
        firstValue = body->type;
      }
    }
    if (arm.isWildcard) {
      break;
    }
  }
  const bool payloadMatch = std::any_of(
      match.getArms().begin(), match.getArms().end(), [&](const auto& arm) {
        return construction_.enumPatterns.contains(arm.pattern.get());
      });
  if (mismatchedValues && !payloadMatch) {
    result = this->type(sun::types::Types::Void());
    category = ValueCategory::Statement;
  }
  std::vector<program::MatchArm> arms;
  bool matchedTrue = false;
  bool matchedFalse = false;
  for (const auto& syntax : match.getArms()) {
    program::MatchArm arm;
    arm.origin = this->origin(syntax.pattern ? *syntax.pattern : *syntax.body);
    arm.kind = syntax.isWildcard ? PatternKind::Wildcard : PatternKind::Value;
    if (auto selected = construction_.enumPatterns.find(syntax.pattern.get());
        selected != construction_.enumPatterns.end()) {
      arm = selected->second;
    }
    if (this->type(this->getNode(value)->type).kind == TypeKind::Bool &&
        syntax.pattern &&
        syntax.pattern->getType() == ast::ASTNodeType::BOOL_LITERAL) {
      const bool pattern =
          static_cast<const ast::BoolLiteralAST&>(*syntax.pattern).getValue();
      matchedTrue |= pattern;
      matchedFalse |= !pattern;
    }
    if (arm.kind == PatternKind::Value) {
      arm.pattern = this->node(*syntax.pattern);
      const auto patternType = this->getNode(arm.pattern)->type;
      if ((this->type(patternType).kind == TypeKind::Float) !=
          (this->type(comparisonType).kind == TypeKind::Float)) {
        support::logAndThrowError(
            "Match expression: unsupported type for pattern matching",
            syntax.pattern->getLocation());
      }
      if (this->scalarWidth(patternType) > this->scalarWidth(comparisonType)) {
        comparisonValue = this->convertCheckedValue(
            comparisonValue, patternType, arm.origin,
            this->type(comparisonType).kind == TypeKind::Bool);
        comparisonType = patternType;
      }
      const auto pattern = this->convertCheckedValue(
          arm.pattern, comparisonType, arm.origin,
          this->type(patternType).kind == TypeKind::Bool);
      arm.test = this->buildCompare(
          this->type(sun::types::Types::Bool()), arm.origin,
          this->comparison(ComparisonOperation::Equal, comparisonType), false,
          comparisonValue, pattern);
    }
    auto body =
        this->type(result).kind == TypeKind::Reference
            ? this->argument(*syntax.body, result, this->origin(*syntax.body))
            : this->node(*syntax.body);
    const auto bodyNode = this->getNode(body);
    if (bodyNode->category == ValueCategory::Value &&
        this->type(bodyNode->type).kind != TypeKind::Void &&
        category == ValueCategory::Value) {
      body =
          this->convertCheckedValue(body, result, this->origin(*syntax.body));
    }
    if (this->getNode(body)->kind() != SemanticNodeKind::Block) {
      const auto completed = this->getNode(body);
      body = this->buildBlock(completed->type,
                              this->type(completed->type).kind == TypeKind::Void
                                  ? ValueCategory::Statement
                                  : completed->category,
                              this->origin(*syntax.body), {body});
    }
    arm.body = body;
    arms.push_back(arm);
  }
  bool complete = matchedTrue && matchedFalse;
  if (this->enumRepresentation(this->getNode(value)->type)) {
    std::set<uint64_t> covered;
    for (const auto& arm : arms) {
      if (arm.kind == PatternKind::Value) {
        const auto pattern = this->getNode(arm.pattern);
        if (const auto* constant =
                dynamic_cast<const ConstantNode*>(pattern.get())) {
          covered.insert(constant->constantEvalResult->bits);
        }
      }
    }
    complete =
        covered.size() == this->type(this->getNode(value)->type).members.size();
  }
  if (this->type(this->getNode(value)->type).kind == TypeKind::Nominal &&
      !this->enumRepresentation(this->getNode(value)->type)) {
    std::set<size_t> covered;
    for (const auto& arm : arms) {
      for (auto variant : arm.variants) {
        covered.insert(variant.index());
      }
    }
    complete =
        covered.size() == this->type(this->getNode(value)->type).members.size();
  }
  auto operation = this->buildMatch(
      result, category, source, value, arms,
      complete && std::none_of(arms.begin(), arms.end(), [](const auto& arm) {
        return arm.kind == PatternKind::Wildcard;
      }));
  if (mismatchedValues && !payloadMatch) {
    const auto integer = this->type(sun::types::Types::Int32());
    operation =
        this->buildBlock(integer, ValueCategory::Value, source,
                         {operation, this->constant(integer, source, 0)});
  }
  if (this->type(result).kind == TypeKind::Reference) {
    construction_.places.insert_or_assign(
        &match,
        this->buildDereference(this->type(result).element, source, operation));
  } else {
    construction_.nodes.insert_or_assign(&match, operation);
  }
}

void SemanticUnitBuilder::constructUnsafe(const ast::UnsafeBlockAST& block) {
  if (!constructionEnabled()) {
    return;
  }
  if (auto place = construction_.places.find(&block.getBody());
      place != construction_.places.end()) {
    construction_.places.insert_or_assign(
        &block, this->buildUnsafe(this->getNode(place->second)->type,
                                  program::ValueCategory::Storage,
                                  this->origin(block), place->second));
    return;
  }
  const auto body = this->node(block.getBody());
  const auto completed = this->getNode(body);
  construction_.nodes.insert_or_assign(
      &block, this->buildUnsafe(completed->type, completed->category,
                                this->origin(block), body));
}

void SemanticUnitBuilder::constructBranch(const ExprAST& expression,
                                          const ExprAST& condition,
                                          const ExprAST& thenArm,
                                          const ExprAST* elseArm,
                                          sun::types::TypePtr resultType) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto source = this->origin(expression);
  auto result = this->type(resultType ? resultType : sun::types::Types::Void());
  auto category = resultType && !resultType->isVoid()
                      ? ValueCategory::Value
                      : ValueCategory::Statement;
  if (!resultType && elseArm) {
    const auto thenValue = this->getNode(this->node(thenArm));
    const auto elseValue = this->getNode(this->node(*elseArm));
    // Existing if lowering forwards matching branch values into a surrounding
    // block.
    if (thenValue->category == ValueCategory::Value &&
        elseValue->category == ValueCategory::Value &&
        thenValue->type == elseValue->type &&
        this->type(thenValue->type).kind != TypeKind::Void) {
      result = thenValue->type;
      category = ValueCategory::Value;
    }
  }
  auto test = this->node(condition);
  const auto conditionType = this->getNode(test)->type;
  if (this->type(conditionType).kind != TypeKind::Bool) {
    test = this->buildCompare(
        this->type(sun::types::Types::Bool()), source,
        this->comparison(ComparisonOperation::NotEqual, conditionType), false,
        test, this->constant(conditionType, source, 0));
  }
  // Keep matching lvalue arms as selected storage until a parent needs a value.
  if (expression.getType() == ast::ASTNodeType::TERNARY && elseArm &&
      construction_.places.contains(&thenArm) &&
      construction_.places.contains(elseArm) &&
      this->getNode(construction_.places.at(&thenArm))->type == result &&
      this->getNode(construction_.places.at(elseArm))->type == result) {
    const auto selectedThen =
        this->buildBlock(result, ValueCategory::Storage, this->origin(thenArm),
                         {construction_.places.at(&thenArm)});
    const auto selectedElse =
        this->buildBlock(result, ValueCategory::Storage, this->origin(*elseArm),
                         {construction_.places.at(elseArm)});
    construction_.places.insert_or_assign(
        &expression, this->buildBranch(result, ValueCategory::Storage, source,
                                       test, selectedThen, selectedElse));
    return;
  }
  /** Wrap a selected value or statement in the branch's structured block. */
  auto arm = [&](const ExprAST& syntax) {
    auto id = this->node(syntax);
    if (category == ValueCategory::Value) {
      id = this->convertCheckedValue(id, result, this->origin(syntax));
    } else if (this->getNode(id)->kind() == SemanticNodeKind::Block) {
      return id;
    }
    return this->buildBlock(result, category, this->origin(syntax), {id});
  };
  auto thenBlock = arm(thenArm);
  auto elseBlock = elseArm ? arm(*elseArm) : SemanticNodeId{};
  construction_.nodes.insert_or_assign(
      &expression,
      this->buildBranch(result, category, source, test, thenBlock, elseBlock));
}

void SemanticUnitBuilder::constructEnumPattern(
    const ast::MatchArm& arm, sun::types::TypePtr type,
    const sun::types::EnumVariant& variant) {
  if (!constructionEnabled()) {
    return;
  }
  this->type(type);
  program::MatchArm selected;
  selected.kind = program::PatternKind::Variant;
  selected.variants = {this->reserveSemanticDeclaration(variant.declarationId)};
  selected.origin = this->origin(*arm.pattern);
  for (size_t index = 0; index < arm.bindings.size(); ++index) {
    const auto& binding = arm.bindings[index];
    program::PatternBinding payload;
    payload.payloadIndex = index;
    payload.type = this->type(variant.payloadTypes[index]);
    payload.origin = this->origin(binding.location);
    if (!binding.isWildcard) {
      const auto local = sourceContext().declarationRegistry().getDeclarationId(
          binding.declaration);
      const auto& identity =
          sourceContext().declarationRegistry().getDeclarationRecord(local);
      BindingDeclarationRecord record;
      record.name = binding.name;
      record.owner = this->reserveSemanticDeclaration(identity.owner);
      record.module = identity.module
                          ? this->reserveSemanticDeclaration(identity.module)
                          : DeclarationId{};
      record.origins = {payload.origin};
      record.type = payload.type;
      payload.declaration = this->reserveSemanticDeclaration(local);
      construction_.declarationTypes.emplace(local, payload.type);
      this->defineDeclaration(payload.declaration, record);
    }
    selected.bindings.push_back(payload);
  }
  construction_.enumPatterns.insert_or_assign(arm.pattern.get(), selected);
}

void SemanticUnitBuilder::constructTypedPattern(
    const ast::MatchArm& arm, sun::types::TypePtr discriminant,
    sun::types::TypePtr bindingType) {
  if (!constructionEnabled()) {
    return;
  }
  program::MatchArm selected;
  selected.kind = program::PatternKind::Type;
  selected.origin = this->origin(*arm.pattern);
  selected.bindingType = this->type(bindingType);
  this->type(discriminant);
  if (discriminant->isEnum()) {
    for (const auto& variant :
         static_cast<const sun::types::EnumType&>(*discriminant)
             .getVariants()) {
      if (std::find(
              sourceContext().expressionFacts().matchedTags(*arm.body).begin(),
              sourceContext().expressionFacts().matchedTags(*arm.body).end(),
              variant.value) !=
          sourceContext().expressionFacts().matchedTags(*arm.body).end()) {
        selected.variants.push_back(
            this->reserveSemanticDeclaration(variant.declarationId));
      }
    }
  }
  const auto& binding = arm.bindings.front();
  program::PatternBinding payload;
  payload.type = selected.bindingType;
  payload.origin = this->origin(binding.location);
  if (!binding.isWildcard) {
    const auto local = sourceContext().declarationRegistry().getDeclarationId(
        binding.declaration);
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(local);
    BindingDeclarationRecord record;
    record.name = binding.name;
    record.owner = this->reserveSemanticDeclaration(identity.owner);
    record.module = identity.module
                        ? this->reserveSemanticDeclaration(identity.module)
                        : DeclarationId{};
    record.origins = {payload.origin};
    record.type = payload.type;
    payload.declaration = this->reserveSemanticDeclaration(local);
    construction_.declarationTypes.emplace(local, payload.type);
    this->defineDeclaration(payload.declaration, record);
  }
  selected.bindings.push_back(payload);
  construction_.enumPatterns.insert_or_assign(arm.pattern.get(), selected);
}

void SemanticUnitBuilder::beginCatchConstruction(
    const ast::VariableCreationAST& binding, sun::types::TypePtr type) {
  if (!constructionEnabled()) {
    return;
  }
  const auto local =
      sourceContext().declarationRegistry().getDeclarationId(binding);
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(local);
  BindingDeclarationRecord record;
  record.name = binding.getName();
  record.type = this->type(type);
  record.owner = this->reserveSemanticDeclaration(identity.owner);
  record.module = identity.module
                      ? this->reserveSemanticDeclaration(identity.module)
                      : DeclarationId{};
  record.origins = {this->origin(binding)};
  construction_.declarationTypes.emplace(local, record.type);
  this->defineDeclaration(this->reserveSemanticDeclaration(local), record);
}

void SemanticUnitBuilder::constructThrow(const ast::ThrowAST& statement) {
  if (!constructionEnabled()) {
    return;
  }
  const auto unit = this->type(sun::types::Types::Void());
  const auto source = this->origin(statement);
  const auto value = statement.value ? this->node(*statement.value)
                                     : program::SemanticNodeId{};
  DeclarationId rethrowBinding;
  const ast::ExprAST* operand = statement.value.get();
  while (operand && operand->getType() == ast::ASTNodeType::PAREN_EXPR) {
    operand = static_cast<const ast::ParenExprAST*>(operand)->getInner();
  }
  if (operand && operand->getType() == ast::ASTNodeType::VARIABLE_REFERENCE) {
    rethrowBinding = this->reserveSemanticDeclaration(
        sourceContext().expressionFacts().target(*(operand)));
  }
  construction_.nodes.insert_or_assign(
      &statement, this->buildThrow(unit, program::ValueCategory::Statement,
                                   source, value, rethrowBinding));
}

void SemanticUnitBuilder::constructTry(const ast::TryCatchAST& statement) {
  if (!constructionEnabled()) {
    return;
  }
  std::vector<program::Handler> handlers;
  for (const auto& handler : statement.handlers) {
    handlers.push_back(
        {handler.binding
             ? this->reserveSemanticDeclaration(
                   sourceContext().declarationRegistry().getDeclarationId(
                       *(handler.binding)))
             : DeclarationId{},
         this->node(*handler.body)});
  }
  construction_.nodes.insert_or_assign(
      &statement,
      this->buildTry(this->type(sun::types::Types::Void()),
                     program::ValueCategory::Statement, this->origin(statement),
                     this->node(*statement.body), std::move(handlers)));
}

void SemanticUnitBuilder::constructReturn(const ast::ReturnExprAST& returned,
                                          sun::types::TypePtr resultType) {
  if (!constructionEnabled()) {
    return;
  }
  const ExprAST& expression = returned;
  using namespace program;
  const auto source = this->origin(expression);
  const auto unit = this->type(sun::types::Types::Void());
  SemanticNodeId result;

  SemanticNodeId value;
  if (returned.hasValue() && resultType->isVoid()) {
    const auto effect = this->node(*returned.getValue());
    const auto exit = this->buildReturn(unit, ValueCategory::Statement, source);
    construction_.nodes.insert_or_assign(
        &expression, this->buildBlock(unit, ValueCategory::Statement, source,
                                      {effect, exit}));
    return;
  }
  if (returned.hasValue()) {
    const auto target = this->type(resultType);
    const auto type = this->type(target);
    if (type.kind == TypeKind::Reference &&
        returned.getValue()->getType() == ast::ASTNodeType::TERNARY) {
      /** A direct conditional return retains the existing temporary lifetime.
       */
      const auto temporary = this->buildMaterialize(
          type.element, source, this->node(*returned.getValue()));
      value =
          this->buildConvert(target, ValueCategory::Value, source, temporary,
                             type.isMutable ? ConversionKind::BorrowMutable
                                            : ConversionKind::Borrow);
    } else {
      value = type.kind == TypeKind::Reference
                  ? this->argument(*returned.getValue(), target, source)
                  : this->convertCheckedValue(this->node(*returned.getValue()),
                                              target, source, true);
    }
  }
  if (value && !construction_.activeFunctions.empty()) {
    const auto active = construction_.activeFunctions.back();
    const auto& function = semanticFunction(active);
    const auto declared = this->type(function.type).result;
    if (const auto* method =
            dynamic_cast<const FunctionDeclarationRecord*>(&function);
        method && method->isConstMethod &&
        this->getNode(value)->type != declared) {
      value = this->buildConvert(
          declared, ValueCategory::Value, source, value,
          ConversionKind::MethodResultView,
          {.method = this->reserveSemanticDeclaration(active)});
    }
  }
  result = this->buildReturn(unit, ValueCategory::Statement, source, value);

  construction_.nodes.insert_or_assign(&expression, result);
}

DeclarationId SemanticUnitBuilder::reserveSemanticDeclaration(
    DeclarationId id) {
  if (contractOnly_) {
    sourceContext().declarationRegistry().getDeclarationRecord(id);
    return id;
  }
  const bool inserted = construction_.declarations.insert(id).second;
  if (inserted) {
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(id);
    const auto specialization =
        sourceContext().state().specializer.getSpecialization(id);
    // Recursive type arguments may refer to this declaration while its
    // specialization metadata is still being constructed.
    this->reserveDeclaration(id);
    if (specialization) {
      const auto& selected = *specialization;
      Specialization key;
      ensureImportedDeclaration(selected.source);
      key.origin = reserveSemanticDeclaration(selected.source);
      key.enclosing = selected.enclosing
                          ? reserveSemanticDeclaration(selected.enclosing)
                          : DeclarationId{};
      for (const auto& argument : selected.arguments) {
        key.arguments.push_back(type(argument));
      }
      if (selected.variadic) {
        key.variadic.emplace();
        for (const auto& argument : *selected.variadic) {
          key.variadic->push_back(type(argument));
        }
      }
      this->reserveSpecialization(key, id);
    } else {
      this->reserveDeclaration(id);
    }
    if (sourceContext().declarationRegistry().getSourceKind(id) ==
        semantic_analysis::DeclarationKind::Module) {
      // An imported nested module can retain a canonical parent that is not
      // present in the syntax exposed under the caller's import alias.
      auto& record =
          selectDeclaration<ModuleDeclarationRecord>(construction_.modules, id);
      record.name = identity.name;
      record.bundleHash = identity.bundleHash;
      record.owner = identity.owner ? reserveSemanticDeclaration(identity.owner)
                                    : DeclarationId{};
      record.module = identity.module
                          ? reserveSemanticDeclaration(identity.module)
                          : DeclarationId{};
      if (sourceContext().state().getDeclarationSyntax(id)) {
        record.origins = {origin(
            sourceContext().state().getDeclarationSyntax(id)->getLocation())};
      } else {
        record.definition = DefinitionKind::Imported;
      }
    }
  }
  return id;
}

void SemanticUnitBuilder::selectCallableForOutput(DeclarationId id) {
  reserveSemanticDeclaration(id);
  const auto& record = mutableDeclaration<CallableDeclarationRecord>(id);
  if (record.owner) {
    reserveSemanticDeclaration(record.owner);
  }
  if (record.module) {
    reserveSemanticDeclaration(record.module);
  }
  auto dependencies = record.parameters;
  if (record.receiver) {
    dependencies.push_back(record.receiver);
  }
  dependencies.insert(dependencies.end(), record.lifetimeParameters.begin(),
                      record.lifetimeParameters.end());
  for (auto dependency : dependencies) {
    reserveSemanticDeclaration(dependency);
    if (state(dependency) != RecordState::Complete) {
      defineDeclaration(dependency,
                        registry_->getDeclarationRecord(dependency));
    }
  }
  std::set<size_t> visited;
  /** Select nominal dependencies only when their callable is needed for output.
   */
  const auto selectType = [&](auto&& self, TypeId id) -> void {
    if (!id || !visited.insert(id.index()).second) {
      return;
    }
    const auto description = type(id);
    if (description.declaration) {
      reserveSemanticDeclaration(description.declaration);
      ensureImportedDeclaration(description.declaration);
    }
    for (auto member : description.members) {
      reserveSemanticDeclaration(member);
      ensureImportedDeclaration(member);
    }
    self(self, description.element);
    self(self, description.result);
    self(self, description.receiver);
    for (auto parameter : description.parameters) {
      self(self, parameter);
    }
    for (auto interface : description.interfaces) {
      self(self, interface);
    }
    trackPersistentIdDependencies(id);
    resolvePersistentIds({false, id.index() - 1});
  };
  selectType(selectType, record.type);
  if (record.specialization) {
    for (auto argument : record.specialization->arguments) {
      selectType(selectType, argument);
    }
    if (record.specialization->variadic) {
      for (auto argument : *record.specialization->variadic) {
        selectType(selectType, argument);
      }
    }
  }
}

void SemanticUnitBuilder::prepareLifetimeParameters(
    GenericDeclarationRecord& record, DeclarationId owner) {
  record.lifetimeParameters =
      registry_->getDeclarationRecord(owner).getLifetimeParameters();
  for (auto parameterId : record.getLifetimeParameters()) {
    reserveSemanticDeclaration(parameterId);
    if (!contractOnly_ && state(parameterId) == RecordState::Complete) {
      continue;
    }
    auto& parameter = registry_->getMutableDeclarationRecord(parameterId);
    parameter.origins = record.origins;
    defineDeclaration(parameterId, parameter);
  }
}

void SemanticUnitBuilder::beginDeclarationConstruction(const ExprAST& syntax,
                                                       bool imported) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto* expression = &syntax;
  if (expression->getType() == ast::ASTNodeType::MOON_SCOPE ||
      expression->getType() == ast::ASTNodeType::MODULE) {
    const auto localId =
        sourceContext().declarationRegistry().getDeclarationId(syntax);
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(localId);
    this->reserveSemanticDeclaration(localId);
    auto& record = selectDeclaration<ModuleDeclarationRecord>(
        construction_.modules, localId);
    record.definition =
        imported ? DefinitionKind::Imported : DefinitionKind::Data;
    record.name = identity.name;
    record.owner = identity.owner
                       ? this->reserveSemanticDeclaration(identity.owner)
                       : DeclarationId{};
    record.module = identity.module
                        ? this->reserveSemanticDeclaration(identity.module)
                        : DeclarationId{};
    record.bundleHash = identity.bundleHash;
    record.origins.push_back(this->origin(syntax));
    return;
  }
  if (const auto* definition =
          dynamic_cast<const ast::ClassDefinitionAST*>(expression)) {
    if (definition->isPartial()) {
      return;
    }
    if (definition->isGeneric()) {
      const auto local =
          sourceContext().declarationRegistry().getDeclarationId(*(definition));
      const auto& identity =
          sourceContext().declarationRegistry().getDeclarationRecord(local);
      this->reserveSemanticDeclaration(local);
      auto& record = selectDeclaration<ClassDeclarationRecord>(
          construction_.classTemplates, local);
      record.name = definition->getName();
      record.definition = DefinitionKind::Template;
      record.owner = identity.owner
                         ? this->reserveSemanticDeclaration(identity.owner)
                         : DeclarationId{};
      record.module = identity.module
                          ? this->reserveSemanticDeclaration(identity.module)
                          : DeclarationId{};
      record.bundleHash = identity.bundleHash;
      record.origins = {this->origin(*definition)};
      this->prepareLifetimeParameters(record,
                                      this->reserveSemanticDeclaration(local));
      record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                          .serialize(*definition)
                                          .SerializeAsString(),
                                      {}};
      for (const auto& method : definition->getMethods()) {
        if (sourceContext().state().isTemplate(method.function->getProto())) {
          beginFunctionDeclarationConstruction(
              sourceContext().declarationRegistry().getDeclarationId(
                  *method.function));
        }
      }
      if (!imported) {
        for (const auto& [instance, syntax] :
             sourceContext().state().specializer.getClassInstances(
                 sourceContext().declarationRegistry().getDeclarationId(
                     *(definition)))) {
          if (syntax->isPrecompiled()) {
            constructClassDefinition(
                sourceContext().types()->getClass(instance), syntax.get());
          }
        }
      }
      return;
    }
    const auto selected = sourceContext().lookupClass(definition->getName());
    constructClassDefinition(selected, definition);
    return;
  }
  if (const auto* definition =
          dynamic_cast<const ast::InterfaceDefinitionAST*>(expression);
      definition && definition->isGeneric()) {
    const auto local =
        sourceContext().declarationRegistry().getDeclarationId(*(definition));
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(local);
    auto& record = selectDeclaration<InterfaceDeclarationRecord>(
        construction_.interfaceTemplates, local);
    record.name = definition->getName();
    record.definition = DefinitionKind::Template;
    record.owner = identity.owner
                       ? this->reserveSemanticDeclaration(identity.owner)
                       : DeclarationId{};
    record.module = identity.module
                        ? this->reserveSemanticDeclaration(identity.module)
                        : DeclarationId{};
    record.bundleHash = identity.bundleHash;
    record.origins = {this->origin(*definition)};
    this->prepareLifetimeParameters(record,
                                    this->reserveSemanticDeclaration(local));
    record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                        .serialize(*definition)
                                        .SerializeAsString(),
                                    {}};
    return;
  }
  if (const auto* enumeration =
          dynamic_cast<const ast::EnumDefinitionAST*>(expression);
      enumeration && enumeration->isGeneric()) {
    const auto local =
        sourceContext().declarationRegistry().getDeclarationId(*(enumeration));
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(local);
    this->reserveSemanticDeclaration(local);
    auto& record = selectDeclaration<EnumDeclarationRecord>(
        construction_.enumTemplates, local);
    record.name = enumeration->getName();
    record.definition = DefinitionKind::Template;
    record.owner = identity.owner
                       ? this->reserveSemanticDeclaration(identity.owner)
                       : DeclarationId{};
    record.module = identity.module
                        ? this->reserveSemanticDeclaration(identity.module)
                        : DeclarationId{};
    record.bundleHash = identity.bundleHash;
    record.origins = {this->origin(*enumeration)};
    record.underlyingType = this->type(
        sun::types::Types::fromString(enumeration->getUnderlyingTypeName()));
    record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                        .serialize(*enumeration)
                                        .SerializeAsString(),
                                    {}};
    return;
  }
  if (const auto* function = dynamic_cast<const ast::FunctionAST*>(expression);
      function && sourceContext().state().isTemplate(function->getProto())) {
    if (!function->isExtern() || function->isCExtern()) {
      beginFunctionDeclarationConstruction(
          sourceContext().declarationRegistry().getDeclarationId(*function));
    }
    return;
  }
  support::logAndThrowError(
      "Unexpected declaration construction request: " + syntax.toString(),
      syntax.getLocation());
}

void SemanticUnitBuilder::beginFunctionDeclarationConstruction(
    DeclarationId localId) {
  const auto& function =
      *sourceContext().state().getDeclarationSyntax<ast::FunctionAST>(localId);
  const auto owner = registry_->getDeclarationRecord(localId).owner;
  const bool member =
      owner && (registry_->getSourceKind(owner) ==
                    semantic_analysis::DeclarationKind::Class ||
                registry_->getSourceKind(owner) ==
                    semantic_analysis::DeclarationKind::Interface);
  const bool forward = !member && function.isExtern() &&
                       !function.isCExtern() && !function.isPrecompiled();
  const auto previousContractOnly = contractOnly_;
  contractOnly_ = contractOnly_ || !constructionEnabled() || forward;
  auto restoreContractMode =
      llvm::make_scope_exit([&] { contractOnly_ = previousContractOnly; });
  if (construction_.functions.contains(localId)) {
    if (!contractOnly_) {
      selectCallableForOutput(localId);
    }
    auto& record = mutableDeclaration<FunctionDeclarationRecord>(localId);
    if (record.externalSymbol.empty() &&
        sourceContext().declarationRegistry().getPersistentId(localId)) {
      record.externalSymbol =
          sourceContext().declarationRegistry().getLinkerSymbol(localId,
                                                                "function");
    }
    return;
  }
  using namespace program;
  const auto& proto = function.getProto();
  const auto resolved =
      sourceContext().state().isTemplate(proto)
          ? CallableInputs{}
          : sourceContext().state().getCallableSignature(localId);
  const auto id = this->reserveSemanticDeclaration(localId);
  auto& record = selectDeclaration<FunctionDeclarationRecord>(
      construction_.functions, localId);
  record.name = proto.getName();
  record.qualifiedName = sourceContext().state().getDeclarationName(localId);
  record.visibility = function.getVisibility();
  record.isForwardDeclaration = forward;
  record.definition = forward                    ? DefinitionKind::Contract
                      : function.isCExtern()     ? DefinitionKind::Foreign
                      : function.isPrecompiled() ? DefinitionKind::Imported
                                                 : DefinitionKind::Executable;
  record.origins = {this->origin(function)};
  if (sourceContext().state().specializer.getSpecialization(localId)) {
    record.origins.front() = this->origin(function.getLocation(), true);
    record.origins.front().instance = id;
  }
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(localId);
  const auto specialization =
      sourceContext().state().specializer.getSpecialization(localId);
  record.bundleHash = identity.bundleHash;
  const auto* ownerSyntax =
      identity.owner
          ? dynamic_cast<const ast::ClassDefinitionAST*>(
                sourceContext().state().getDeclarationSyntax(identity.owner))
          : nullptr;
  if (ownerSyntax && ownerSyntax->isPrecompiled() && !function.isCExtern() &&
      !specialization &&
      !sourceContext().state().specializer.getSpecialization(identity.owner)) {
    record.definition = DefinitionKind::Imported;
  }
  const auto methodOwner =
      ownerSyntax && ownerSyntax->isPartial() &&
              sourceContext().getCurrentClass()
          ? sourceContext().getCurrentClass()->getDeclarationId()
          : identity.owner;
  record.owner = methodOwner ? this->reserveSemanticDeclaration(methodOwner)
                             : DeclarationId{};
  record.module = identity.module
                      ? this->reserveSemanticDeclaration(identity.module)
                      : DeclarationId{};
  record.externalSymbol =
      function.isCExtern()                           ? proto.getLinkName()
      : proto.getName() == "main" && !identity.owner ? "main"
      : sourceContext().declarationRegistry().getPersistentId(id)
          ? sourceContext().declarationRegistry().getLinkerSymbol(id,
                                                                  "function")
          : std::string{};
  if (methodOwner &&
      sourceContext().declarationRegistry().getSourceKind(methodOwner) ==
          semantic_analysis::DeclarationKind::Class) {
    for (const auto& member :
         sourceContext().types()->getClass(methodOwner)->getMethods()) {
      if (member.declarationId == localId) {
        record.isInheritedDefault = bool(member.defaultImplementation);
        break;
      }
    }
  }
  if (sourceContext().state().isTemplate(proto)) {
    record.definition = DefinitionKind::Template;
    record.templateCanThrow = proto.canThrow();
    record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                        .serialize(function)
                                        .SerializeAsString(),
                                    {}};
    this->prepareLifetimeParameters(record, id);
    return;
  }
  if (!resolved.returnType) {
    support::logAndThrowError(
        "Missing resolved function signature for '" + proto.getName() + "'",
        function.getLocation());
  }
  auto ownerClass =
      identity.owner &&
              sourceContext().declarationRegistry().getSourceKind(
                  identity.owner) == semantic_analysis::DeclarationKind::Class
          ? sourceContext().types()->getClass(methodOwner)
          : nullptr;
  if (ownerClass) {
    record.owner =
        this->reserveSemanticDeclaration(ownerClass->getDeclarationId());
  }
  auto ownerInterface =
      identity.owner && sourceContext().declarationRegistry().getSourceKind(
                            identity.owner) ==
                            semantic_analysis::DeclarationKind::Interface
          ? sourceContext().types()->getInterface(identity.owner)
          : nullptr;
  if (ownerInterface) {
    record.definition = DefinitionKind::Contract;
  }
  record.isConstMethod = proto.isConstMethod();
  record.isConstructor =
      identity.owner &&
      sourceContext().declarationRegistry().getSourceKind(identity.owner) ==
          semantic_analysis::DeclarationKind::Class &&
      proto.getName() == "init";
  this->prepareLifetimeParameters(record, id);
  record.lifetimes.results.push_back(
      this->lifetimeContract(resolved.returnType, record));
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.requiresUnsafe = resolved.isCExtern || proto.isUnsafeMethod();
  signature.isCVariadic = proto.isCVariadic();
  signature.canThrow = resolved.canThrow;
  signature.result = this->type(resolved.returnType);
  if (ownerClass || ownerInterface) {
    const auto receiver =
        sourceContext().state().declarationRegistry.registerDeclaration(
            semantic_analysis::DeclarationKind::Parameter, "this", localId,
            identity.module, {}, {}, "receiver", 0);
    TypeRecord reference;
    reference.kind = TypeKind::Reference;
    reference.element =
        this->type(ownerClass ? sun::types::TypePtr(ownerClass)
                              : sun::types::TypePtr(ownerInterface));
    reference.isMutable = !proto.isConstMethod();
    ParameterDeclarationRecord parameter;
    parameter.name = "this";
    parameter.owner = id;
    parameter.module = record.module;
    parameter.type = this->internType(reference);
    parameter.origins = record.origins;
    const auto published = this->reserveSemanticDeclaration(receiver);
    this->defineDeclaration(published, parameter);
    construction_.declarationTypes.emplace(receiver, parameter.type);
    record.receiver = published;
    signature.receiver = parameter.type;
  }
  for (size_t i = 0; i < resolved.paramTypes.size(); ++i) {
    const bool packed = i >= proto.getArgs().size();
    const auto packIndex = i - proto.getArgs().size();
    const auto parameterId = packed ? sourceContext()
                                          .declarationRegistry()
                                          .getVariadicParameters(proto)
                                          .at(packIndex)
                                    : sourceContext()
                                          .declarationRegistry()
                                          .getSourceParameters(proto)
                                          .at(i);
    ParameterDeclarationRecord parameter;
    parameter.name = packed ? proto.getVariadicParam().elementName(packIndex)
                            : proto.getArgs()[i].first;
    parameter.owner = id;
    parameter.module = record.module;
    parameter.type = this->type(resolved.paramTypes.at(i));
    parameter.lifetimes =
        this->lifetimeContract(resolved.paramTypes.at(i), record);
    if (ownerClass && !packed && !proto.getArgs()[i].second.isLambda() &&
        resolved.paramTypes[i]->isLambda() &&
        static_cast<const sun::types::LambdaType&>(*resolved.paramTypes[i])
            .hasRefCaptures()) {
      parameter.lifetimes.lifetime = {LifetimeKind::Receiver, {}};
    }
    record.lifetimes.parameters.push_back(parameter.lifetimes);
    parameter.origins = record.origins;
    const auto parameterOutput = this->reserveSemanticDeclaration(parameterId);
    this->defineDeclaration(parameterOutput, parameter);
    construction_.declarationTypes.emplace(parameterId, parameter.type);
    require(record.parameters.at(i) == parameterOutput,
            "Parameter construction changed its registered identity");
    signature.parameters.push_back(parameter.type);
  }
  record.type = this->internType(signature);
  if (specialization) {
    const auto& selected = *specialization;
    Specialization key;
    key.origin = this->reserveSemanticDeclaration(selected.source);
    key.enclosing = selected.enclosing
                        ? this->reserveSemanticDeclaration(selected.enclosing)
                        : DeclarationId{};
    for (const auto& argument : selected.arguments) {
      key.arguments.push_back(this->type(argument));
    }
    if (selected.variadic) {
      key.variadic.emplace();
      for (const auto& argument : *selected.variadic) {
        key.variadic->push_back(this->type(argument));
      }
    }
    record.specialization = key;
  }
  sourceContext().state().pendingCallables.erase(localId);
  sourceContext().declarationRegistry().setDeclarationState(
      localId, semantic_analysis::DeclarationState::Declared);
}

program::LambdaConstruction SemanticUnitBuilder::beginLambdaConstruction(
    DeclarationId local, sun::types::TypePtr type) {
  const auto& lambda =
      *sourceContext().state().getDeclarationSyntax<ast::LambdaAST>(local);
  const auto signature = sourceContext().state().getCallableSignature(local);
  if (!constructionEnabled()) {
    bool dependent = type_analysis::mentionsTypeParameter(type);
    for (const auto& capture : signature.captures) {
      dependent =
          dependent || type_analysis::mentionsTypeParameter(capture.type);
    }
    if (dependent) {
      return {};
    }
  }
  const auto previousContractOnly = contractOnly_;
  contractOnly_ = contractOnly_ || !constructionEnabled();
  auto restoreContractMode =
      llvm::make_scope_exit([&] { contractOnly_ = previousContractOnly; });
  const auto id = this->reserveSemanticDeclaration(local);
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(local);
  auto& record = selectDeclaration<LambdaDeclarationRecord>(
      construction_.functions, local);
  record.name = lambda.getProto().getName();
  record.qualifiedName = signature.qualifiedName;
  record.type = this->type(type);
  record.definition = DefinitionKind::Executable;
  record.owner = identity.owner
                     ? this->reserveSemanticDeclaration(identity.owner)
                     : DeclarationId{};
  record.module = identity.module
                      ? this->reserveSemanticDeclaration(identity.module)
                      : DeclarationId{};
  record.origins = {this->origin(lambda)};
  record.externalSymbol =
      sourceContext().state().declarationRegistry.getLinkerSymbol(id, "lambda");
  this->prepareLifetimeParameters(record, id);
  record.lifetimes.results.push_back(
      this->lifetimeContract(signature.returnType, record));
  std::vector<program::ResolvedCapture> captures;
  for (const auto& capture : signature.captures) {
    const auto mode =
        capture.kind == CaptureKind::Owned ? program::CaptureMode::Move
        : capture.kind == CaptureKind::Borrow
            ? (capture.isConst ? program::CaptureMode::Borrow
                               : program::CaptureMode::BorrowMutable)
            : program::CaptureMode::Copy;
    const auto source =
        contractOnly_ ? SemanticNodeId{}
        : capture.kind == CaptureKind::Borrow
            ? this->place(capture.declarationId, this->origin(lambda))
            : this->storage(capture.declarationId, this->origin(lambda));
    captures.push_back({this->reserveSemanticDeclaration(capture.declarationId),
                        this->type(capture.type), source, mode,
                        capture.isConst});
  }
  DeclarationId environment;
  if (!contractOnly_ && !captures.empty()) {
    environment = this->reserveSemanticDeclaration(
        sourceContext().state().declarationRegistry.registerDeclaration(
            DeclarationKind::Variable, "lambda.environment", identity.owner,
            identity.module, {}, local, "environment"));
  }
  LambdaConstruction pending;
  if (contractOnly_) {
    for (const auto& capture : captures) {
      auto captureType = capture.type;
      if (capture.mode == CaptureMode::Borrow ||
          capture.mode == CaptureMode::BorrowMutable) {
        TypeRecord reference;
        reference.kind = TypeKind::Reference;
        reference.element = capture.type;
        reference.isMutable = capture.mode == CaptureMode::BorrowMutable;
        captureType = internType(reference);
      }
      record.captures.push_back(
          {capture.declaration, captureType, capture.isConst, capture.mode});
    }
  } else {
    pending = this->beginLambdaConstruction(id, record, captures, environment);
  }
  for (size_t i = 0; i < signature.paramTypes.size(); ++i) {
    const auto parameterId = sourceContext()
                                 .declarationRegistry()
                                 .getSourceParameters(lambda.getProto())
                                 .at(i);
    ParameterDeclarationRecord parameter;
    parameter.name = lambda.getProto().getArgs()[i].first;
    parameter.owner = id;
    parameter.module = record.module;
    parameter.type = this->type(signature.paramTypes[i]);
    parameter.origins = record.origins;
    parameter.lifetimes =
        this->lifetimeContract(signature.paramTypes[i], record);
    record.lifetimes.parameters.push_back(parameter.lifetimes);
    const auto published = this->reserveSemanticDeclaration(parameterId);
    this->defineDeclaration(published, parameter);
    construction_.declarationTypes.emplace(parameterId, parameter.type);
    require(record.parameters.at(i) == published,
            "Lambda parameter construction changed its registered identity");
  }
  sourceContext().state().pendingCallables.erase(local);
  sourceContext().declarationRegistry().setDeclarationState(
      local, semantic_analysis::DeclarationState::Declared);
  if (!contractOnly_) {
    construction_.activeFunctions.push_back(local);
  }
  return pending;
}

void SemanticUnitBuilder::finishLambdaConstruction(
    const ast::LambdaAST& lambda, const program::LambdaConstruction& pending) {
  if (!constructionEnabled()) {
    return;
  }
  auto& record =
      mutableDeclaration<LambdaDeclarationRecord>(pending.declaration);
  const auto value = this->finishLambdaConstruction(
      pending, record, this->node(lambda.getBody()));
  construction_.activeFunctions.pop_back();
  construction_.nodes.insert_or_assign(&lambda, value);
}

void SemanticUnitBuilder::constructBoundMethod(
    const ast::MemberAccessAST& member, const sun::types::ClassMethod& method,
    sun::types::TypePtr type) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto& function = semanticFunction(method.declarationId);
  const auto signature = this->type(function.type);
  const auto receiverType = signature.receiver;
  const auto source = this->origin(member);
  const auto receiver =
      this->argument(*member.getObject(), receiverType, source);
  const auto storage = this->buildDereference(this->type(receiverType).element,
                                              source, receiver);
  const auto closure = this->buildClosure(
      this->type(type), ValueCategory::Value, source,
      this->reserveSemanticDeclaration(method.declarationId),
      {{function.receiver, storage,
        method.isConst ? CaptureMode::Borrow : CaptureMode::BorrowMutable}},
      {{}, true});
  construction_.nodes.insert_or_assign(&member, closure);
}

DeclarationId SemanticUnitBuilder::semanticReceiver(
    const ast::FunctionAST& function) const {
  if (!constructionEnabled()) {
    return {};
  }
  return static_cast<const FunctionDeclarationRecord&>(
             registry_->getSourceDeclaration(function))
      .receiver;
}

void SemanticUnitBuilder::beginFunctionConstruction(
    const ast::FunctionAST& function) {
  if (constructionEnabled() && !function.isPrecompiled() &&
      !function.isExtern()) {
    const auto found = construction_.functions.find(
        sourceContext().declarationRegistry().getDeclarationId(function));
    if (found != construction_.functions.end() &&
        mutableDeclaration<FunctionDeclarationRecord>(*found).definition ==
            DefinitionKind::Imported) {
      return;
    }
    construction_.activeFunctions.push_back(
        sourceContext().declarationRegistry().getDeclarationId(function));
    construction_.currentInstance =
        sourceContext().state().specializer.getSpecialization(
            sourceContext().declarationRegistry().getDeclarationId(function))
            ? reserveSemanticDeclaration(
                  sourceContext().declarationRegistry().getDeclarationId(
                      function))
            : DeclarationId{};
  }
}

void SemanticUnitBuilder::constructInterfaceDefinition(
    sun::types::TypePtr type, const ast::InterfaceDefinitionAST& definition) {
  if (!constructionEnabled() || type_analysis::mentionsTypeParameter(type)) {
    return;
  }
  using namespace program;
  const auto& selected = static_cast<const sun::types::InterfaceType&>(*type);
  const auto local = selected.getDeclarationId();
  if (!construction_.completedInterfaces.insert(local).second) {
    return;
  }
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(local);
  const auto specialization =
      sourceContext().state().specializer.getSpecialization(local);
  const auto owner = this->reserveSemanticDeclaration(local);
  InterfaceDeclarationRecord record;
  record.name = definition.getName();
  record.type = this->type(type);
  record.owner = identity.owner
                     ? this->reserveSemanticDeclaration(identity.owner)
                     : DeclarationId{};
  record.module = identity.module
                      ? this->reserveSemanticDeclaration(identity.module)
                      : DeclarationId{};
  record.bundleHash = identity.bundleHash;
  record.origins = {this->origin(definition)};
  if (specialization) {
    const auto& instance = *specialization;
    Specialization key;
    key.origin = this->reserveSemanticDeclaration(instance.source);
    key.enclosing = instance.enclosing
                        ? this->reserveSemanticDeclaration(instance.enclosing)
                        : DeclarationId{};
    for (const auto& argument : instance.arguments) {
      key.arguments.push_back(this->type(argument));
    }
    record.specialization = key;
    record.origins.front().instance = owner;
    for (size_t index = 0; index < definition.getLifetimeParameters().size();
         ++index) {
      const auto& name = definition.getLifetimeParameters()[index].name;
      const auto generated =
          sourceContext().state().declarationRegistry.registerDeclaration(
              semantic_analysis::DeclarationKind::LifetimeParameter, name,
              local, identity.module, {},
              sourceContext()
                  .declarationRegistry()
                  .getSourceDeclaration(definition)
                  .getLifetimeParameters()
                  .at(index));
      LifetimeParameterDeclarationRecord parameter;
      parameter.name = name;
      parameter.owner = owner;
      parameter.module = record.module;
      parameter.origins = record.origins;
      const auto id = this->reserveSemanticDeclaration(generated);
      this->defineDeclaration(id, parameter);
      record.lifetimeParameters.push_back(id);
    }
    registry_->getMutableDeclarationRecord<GenericDeclarationRecord>(local)
        .lifetimeParameters = record.lifetimeParameters;
  } else {
    this->prepareLifetimeParameters(record, owner);
  }
  for (const auto& field : selected.getFields()) {
    record.fields.push_back(
        this->reserveSemanticDeclaration(field.declarationId));
    if (sourceContext()
            .declarationRegistry()
            .getDeclarationRecord(field.declarationId)
            .owner != local) {
      continue;
    }
    FieldDeclarationRecord requirement;
    requirement.name = field.name;
    requirement.type = this->type(field.type);
    requirement.owner = owner;
    requirement.module = record.module;
    requirement.origins = record.origins;
    requirement.lifetimes = this->lifetimeContract(field.type, record);
    this->defineDeclaration(
        this->reserveSemanticDeclaration(field.declarationId), requirement);
  }
  this->defineDeclaration(owner, record);
  for (const auto& member : selected.getMethods()) {
    if (sourceContext()
            .declarationRegistry()
            .getDeclarationRecord(member.declarationId)
            .owner != local) {
      continue;
    }
    const auto* function = dynamic_cast<const ast::FunctionAST*>(
        sourceContext().state().getDeclarationSyntax(member.declarationId));
    if (!function) {
      support::logAndThrowError(
          "Interface method has no prepared source signature",
          definition.getLocation());
    }
    beginFunctionDeclarationConstruction(
        sourceContext().declarationRegistry().getDeclarationId(*function));
  }
}

void SemanticUnitBuilder::constructClassDefinition(
    sun::types::TypePtr type, const ast::ClassDefinitionAST* definition) {
  if (!constructionEnabled() || type_analysis::mentionsTypeParameter(type)) {
    return;
  }
  const auto& selected = static_cast<const sun::types::ClassType&>(*type);
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(
          selected.getDeclarationId());
  const auto specialization =
      sourceContext().state().specializer.getSpecialization(
          selected.getDeclarationId());
  const auto local = selected.getDeclarationId();
  const bool entered = construction_.completingImports.insert(local).second;
  auto restoreCompletion = llvm::make_scope_exit([&] {
    if (entered) {
      construction_.completingImports.erase(local);
    }
  });
  /** Retain method signatures, including defaults added after initial
   * collection.
   */
  auto constructMethodSignatures = [&] {
    if (!definition) {
      return;
    }
    for (const auto& method : definition->getMethods()) {
      const auto& proto = method.function->getProto();
      beginFunctionDeclarationConstruction(
          sourceContext().declarationRegistry().getDeclarationId(
              *method.function));
      if (definition->isPrecompiled() &&
          !sourceContext().state().isTemplate(proto)) {
        semanticFunction(sourceContext().declarationRegistry().getDeclarationId(
                             *(method.function)))
            .definition = DefinitionKind::Imported;
      }
    }
  };
  if (auto found =
          construction_.classDefinitions.find(selected.getDeclarationId());
      found != construction_.classDefinitions.end()) {
    constructMethodSignatures();
    return;
  }
  auto& record = mutableDeclaration<ClassDeclarationRecord>(local);
  record.type = this->type(type);
  record.isException = selected.isException();
  if (record.isException) {
    for (const auto& field : selected.getFields()) {
      record.exceptionFieldSignature +=
          ":" + field.name + ":" + field.type->toString();
    }
  }
  if (selected.getExceptionParent()) {
    record.exceptionParent = this->type(selected.getExceptionParent());
  }
  record.destructor =
      selected.getDeinitializer()
          ? this->reserveSemanticDeclaration(selected.getDeinitializer())
          : DeclarationId{};
  record.name = identity.name;
  record.owner = identity.owner
                     ? this->reserveSemanticDeclaration(identity.owner)
                     : DeclarationId{};
  record.module = identity.module
                      ? this->reserveSemanticDeclaration(identity.module)
                      : DeclarationId{};
  const auto* syntax = sourceContext().state().getDeclarationSyntax(local);
  if (specialization) {
    const auto& instance = *specialization;
    syntax = sourceContext().state().getDeclarationSyntax(instance.source);
    Specialization key;
    key.origin = this->reserveSemanticDeclaration(instance.source);
    key.enclosing = instance.enclosing
                        ? this->reserveSemanticDeclaration(instance.enclosing)
                        : DeclarationId{};
    for (const auto& argument : instance.arguments) {
      key.arguments.push_back(this->type(argument));
    }
    record.specialization = key;
  }
  record.origins = {this->origin(*syntax)};
  record.bundleHash = identity.bundleHash;
  const auto owner =
      this->reserveSemanticDeclaration(selected.getDeclarationId());
  if (specialization) {
    record.origins.front().instance = owner;
  }
  this->prepareLifetimeParameters(record, owner);
  for (const auto& field : selected.getFields()) {
    record.fields.push_back(
        this->reserveSemanticDeclaration(field.declarationId));
  }
  construction_.classDefinitions.insert(local);
  for (const auto& field : selected.getFields()) {
    FieldDeclarationRecord member;
    member.name = field.name;
    member.type = this->type(field.type);
    member.owner = owner;
    member.module = record.module;
    member.origins = record.origins;
    member.lifetimes = this->lifetimeContract(field.type, record);
    this->defineDeclaration(
        this->reserveSemanticDeclaration(field.declarationId), member);
  }
  constructMethodSignatures();
}

void SemanticUnitBuilder::constructTypeDeclaration(
    const ast::DeclareTypeAST& declaration, sun::types::TypePtr type) {
  if (!constructionEnabled()) {
    return;
  }
  const auto selected = this->type(type);
  if (!declaration.hasAlias()) {
    return;
  }
  const auto local =
      sourceContext().declarationRegistry().getDeclarationId(declaration);
  const auto id = this->reserveSemanticDeclaration(local);
  if (this->state(id) == program::RecordState::Complete) {
    return;
  }
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(local);
  AliasDeclarationRecord record;
  record.name = declaration.getAliasName();
  record.type = selected;
  record.owner = identity.owner
                     ? this->reserveSemanticDeclaration(identity.owner)
                     : DeclarationId{};
  record.module = identity.module
                      ? this->reserveSemanticDeclaration(identity.module)
                      : DeclarationId{};
  record.bundleHash = identity.bundleHash;
  record.origins = {this->origin(declaration)};
  this->defineDeclaration(id, record);
}

void SemanticUnitBuilder::constructEnumDefinition(sun::types::TypePtr type) {
  if (constructionEnabled()) {
    completeEnum(type);
  }
}

void SemanticUnitBuilder::finishFunctionConstruction(
    const ast::FunctionAST& function) {
  if (!constructionEnabled() || function.isPrecompiled() ||
      (function.isExtern() && !function.isCExtern())) {
    return;
  }
  using namespace program;
  const auto unit = this->type(sun::types::Types::Void());

  if (!construction_.activeFunctions.empty() &&
      construction_.activeFunctions.back() ==
          sourceContext().declarationRegistry().getDeclarationId(function)) {
    construction_.activeFunctions.pop_back();
  }
  auto& record = semanticFunction(
      sourceContext().declarationRegistry().getDeclarationId(function));
  if (record.definition == DefinitionKind::Template ||
      record.definition == DefinitionKind::Imported) {
    return;
  }
  construction_.currentInstance = {};
  if (record.definition == DefinitionKind::Foreign) {
    this->defineDeclaration(
        this->reserveSemanticDeclaration(
            sourceContext().declarationRegistry().getDeclarationId(function)),
        record);
    return;
  }
  std::vector<SemanticNodeId> operations;
  for (const auto& statement : function.getBody().getBody()) {
    operations.push_back(this->node(*statement));
  }
  SemanticNodeId body;
  if (auto existing = construction_.nodes.find(&function.getBody());
      existing != construction_.nodes.end()) {
    body = existing->second;
  } else {
    body = this->buildBlock(unit, ValueCategory::Statement,
                            this->origin(function.getBody()), operations);
  }
  this->finishFunctionConstruction(
      this->reserveSemanticDeclaration(
          sourceContext().declarationRegistry().getDeclarationId(function)),
      record, body);
}

program::SourceOrigin SemanticUnitBuilder::origin(const ExprAST& expression) {
  auto [entry, inserted] = construction_.origins.try_emplace(&expression);
  if (inserted) {
    entry->second =
        origin(expression.getLocation(), bool(construction_.currentInstance));
    entry->second.instance = construction_.currentInstance;
  }
  return entry->second;
}

program::SourceOrigin SemanticUnitBuilder::origin(
    const sun::support::SourceLocation& p, bool shared) {
  if (shared) {
    const auto key = std::make_tuple(p.filePath, p.offset, p.endOffset, p.line,
                                     p.column, p.endLine, p.endColumn);
    auto [found, inserted] = construction_.instanceSources.try_emplace(key);
    if (inserted) {
      found->second = this->addSyntax(p);
    }
    return {found->second, {}, {}};
  }
  return {this->addSyntax(p), {}, {}};
}

std::vector<program::SemanticNodeId> SemanticUnitBuilder::indexArguments(
    const SourceConstructionState::ClassIndex& index, DeclarationId method,
    program::SourceOrigin source) {
  using namespace program;
  const auto signature = this->type(semanticFunction(method).type);
  if (!signature.receiver || signature.parameters.empty()) {
    support::logAndThrowError(
        "Index method requires receiver and index parameters");
  }
  const auto receiver = this->type(signature.receiver);
  const auto indices = this->type(signature.parameters[0]);
  if (receiver.kind != TypeKind::Reference ||
      indices.kind != TypeKind::Reference ||
      this->type(indices.element).kind != TypeKind::Array ||
      !this->type(indices.element).dimensions.empty()) {
    support::logAndThrowError("Index method requires a borrowed index array");
  }
  return {
      this->buildConvert(signature.receiver, ValueCategory::Value, source,
                         index.receiverStorage,
                         receiver.isMutable ? ConversionKind::BorrowMutable
                                            : ConversionKind::Borrow),
      this->buildConvert(signature.parameters[0], ValueCategory::Value, source,
                         index.indicesStorage, ConversionKind::ArrayToView)};
}

void SemanticUnitBuilder::completeClassIndex(const ExprAST& expression) {
  const auto found = construction_.classIndices.find(&expression);
  if (found == construction_.classIndices.end() ||
      construction_.nodes.contains(&expression) ||
      construction_.places.contains(&expression)) {
    return;
  }
  using namespace program;
  const auto& index = found->second;
  const auto& function = semanticFunction(index.getter);
  const auto signature = this->type(function.type);
  const auto source = origin(expression);
  auto result =
      this->buildCall(signature.result, ValueCategory::Value, source,
                      reserveSemanticDeclaration(index.getter), function.type,
                      indexArguments(index, index.getter, source), {},
                      {.usesIndexProtocol = true});
  if (index.resultType != signature.result) {
    result = this->buildConvert(
        index.resultType, ValueCategory::Value, source, result,
        ConversionKind::MethodResultView,
        {.method = reserveSemanticDeclaration(index.getter)});
  }
  const auto type = this->type(index.resultType);
  if (type.kind == TypeKind::Reference) {
    construction_.places.emplace(
        &expression, this->buildDereference(type.element, source, result));
  } else {
    construction_.nodes.emplace(&expression, result);
  }
}

program::SemanticNodeId SemanticUnitBuilder::node(const ExprAST& expression) {
  completeClassIndex(expression);
  if (auto found = construction_.nodes.find(&expression);
      found != construction_.nodes.end()) {
    return found->second;
  }
  if (expression.getType() == ast::ASTNodeType::USING ||
      expression.getType() == ast::ASTNodeType::DECLARE_TYPE ||
      expression.getType() == ast::ASTNodeType::CLASS_DEFINITION ||
      expression.getType() == ast::ASTNodeType::ENUM_DEFINITION ||
      expression.getType() == ast::ASTNodeType::INTERFACE_DEFINITION) {
    const auto result = this->buildBlock(type(sun::types::Types::Void()),
                                         program::ValueCategory::Statement,
                                         origin(expression), {});
    construction_.nodes.emplace(&expression, result);
    return result;
  }
  if (auto place = construction_.places.find(&expression);
      place != construction_.places.end()) {
    const auto loaded = this->buildLoad(this->getNode(place->second)->type,
                                        program::ValueCategory::Value,
                                        origin(expression), place->second);
    construction_.nodes.emplace(&expression, loaded);
    return loaded;
  }
  if (auto function = construction_.functionValues.find(&expression);
      function != construction_.functionValues.end()) {
    const auto selected = function->second;
    const auto value = this->buildFunctionValue(
        semanticFunction(selected).type, origin(expression),
        reserveSemanticDeclaration(selected));
    construction_.nodes.emplace(&expression, value);
    return value;
  }
  const auto pending = construction_.literals.find(&expression);
  if (pending == construction_.literals.end()) {
    support::logAndThrowError("Missing expression in semantic output",
                              expression.getLocation());
  }
  auto id = this->constant(pending->second.type, origin(expression),
                           pending->second.bits);
  construction_.literals.erase(pending);
  construction_.nodes.emplace(&expression, id);
  return id;
}

program::SemanticNodeId SemanticUnitBuilder::convertCheckedValue(
    program::SemanticNodeId value, program::TypeId target,
    program::SourceOrigin source, bool signedReturn) {
  const auto input = this->type(this->getNode(value)->type);
  const auto output = this->type(target);
  if (input.kind == program::TypeKind::Lambda &&
      output.kind == program::TypeKind::Lambda && input.hasRefEnvironment &&
      !output.hasRefEnvironment) {
    support::logAndThrowError(
        "Borrow check failed: cannot return or store a captured lambda "
        "without its environment lifetime");
  }
  return this->convert(value, target, source, signedReturn);
}

program::SemanticNodeId SemanticUnitBuilder::argument(
    const ExprAST& expression, program::TypeId target,
    program::SourceOrigin source) {
  completeClassIndex(expression);
  const auto type = this->type(target);
  if (type.kind != program::TypeKind::Reference) {
    const auto value = node(expression);
    const auto actual = this->type(this->getNode(value)->type);
    if (actual.kind == program::TypeKind::Pointer && actual.element == target) {
      return this->buildConvert(target, program::ValueCategory::Value, source,
                                value,
                                program::ConversionKind::DereferenceRawPointer);
    }
    return convertCheckedValue(value, target, source);
  }
  auto existing = construction_.places.find(&expression);
  program::TypeId actualType;
  if (existing != construction_.places.end()) {
    actualType = this->getNode(existing->second)->type;
  } else if (auto value = construction_.nodes.find(&expression);
             value != construction_.nodes.end()) {
    actualType = this->getNode(value->second)->type;
  }
  if (actualType && this->type(actualType).kind == program::TypeKind::Pointer &&
      this->type(actualType).element == type.element) {
    return this->buildConvert(target, program::ValueCategory::Value, source,
                              node(expression),
                              program::ConversionKind::RawPointerAsReference);
  }
  if (existing != construction_.places.end() &&
      (expression.getType() == ast::ASTNodeType::BLOCK ||
       expression.getType() == ast::ASTNodeType::UNSAFE_BLOCK) &&
      !this->referenceResult(existing->second)) {
    existing = construction_.places.end();
  }
  if (existing == construction_.places.end() &&
      this->type(type.element).kind != program::TypeKind::Array &&
      !expression.isTemporary()) {
    support::logAndThrowError(
        "Reference parameter must be passed a variable, not an expression",
        expression.getLocation());
  }
  const auto referent = this->type(type.element);
  const bool view =
      referent.kind == program::TypeKind::Array && referent.dimensions.empty();
  program::SemanticNodeId storage;
  if (existing != construction_.places.end()) {
    storage = existing->second;
  } else {
    const auto value =
        view || construction_.interfaceTypes.contains(type.element.index())
            ? node(expression)
            : convertCheckedValue(node(expression), type.element, source);
    storage = this->buildMaterialize(this->getNode(value)->type, source, value);
  }
  const auto conversion =
      construction_.interfaceTypes.contains(type.element.index()) &&
              this->getNode(storage)->type != type.element
          ? program::ConversionKind::BorrowInterface
      : view && this->getNode(storage)->type != type.element
          ? program::ConversionKind::ArrayToView
      : type.isMutable ? program::ConversionKind::BorrowMutable
                       : program::ConversionKind::Borrow;
  const auto sourceType = this->getNode(storage)->type;
  if ((conversion == program::ConversionKind::Borrow ||
       conversion == program::ConversionKind::BorrowMutable) &&
      sourceType != type.element) {
    sun::types::TypePtr from, to;
    for (const auto& [id, published] : construction_.classes) {
      if (published == sourceType) {
        from = (*sourceContext().types()).getClass(id);
      }
      if (published == type.element) {
        to = (*sourceContext().types()).getClass(id);
      }
    }
    for (const auto& [id, published] : construction_.enums) {
      if (published == sourceType) {
        from = (*sourceContext().types()).getEnum(id);
      }
      if (published == type.element) {
        to = (*sourceContext().types()).getEnum(id);
      }
    }
    if (!from || !to ||
        !sun::types::referenceParameterAccepts(
            sun::types::ReferenceType(to, type.isMutable), from)) {
      support::logAndThrowError(
          "Nominal borrow lacks compatible library metadata: " +
              this->type(sourceType).name + " -> " +
              this->type(type.element).name,
          expression.getLocation());
    }
    this->authorizeNominalBorrow(sourceType, type.element);
  }
  return this->buildConvert(target, program::ValueCategory::Value, source,
                            storage, conversion);
}

program::IntegerBinaryOperation SemanticUnitBuilder::operation(
    parsing::TokenKind token, bool isUnsigned) {
  using parsing::TokenKind;
  using program::IntegerBinaryOperation;
  switch (token) {
    case TokenKind::PLUS:
      return IntegerBinaryOperation::Add;
    case TokenKind::MINUS:
      return IntegerBinaryOperation::Subtract;
    case TokenKind::STAR:
      return IntegerBinaryOperation::Multiply;
    case TokenKind::SLASH:
      return isUnsigned ? IntegerBinaryOperation::UnsignedDivide
                        : IntegerBinaryOperation::SignedDivide;
    case TokenKind::PERCENT:
      return isUnsigned ? IntegerBinaryOperation::UnsignedRemainder
                        : IntegerBinaryOperation::SignedRemainder;
    case TokenKind::AMPERSAND:
      return IntegerBinaryOperation::And;
    case TokenKind::PIPE:
      return IntegerBinaryOperation::Or;
    case TokenKind::CARET:
      return IntegerBinaryOperation::Xor;
    case TokenKind::LEFT_SHIFT:
      return IntegerBinaryOperation::ShiftLeft;
    case TokenKind::RIGHT_SHIFT:
      return isUnsigned ? IntegerBinaryOperation::LogicalShiftRight
                        : IntegerBinaryOperation::ShiftRight;
    default:
      support::logAndThrowError("Unsupported operator in semantic output");
  }
}

program::SemanticNodeId SemanticUnitBuilder::arithmetic(
    program::TypeId type, program::SourceOrigin source,
    parsing::TokenKind token, bool isUnsigned, program::SemanticNodeId left,
    program::SemanticNodeId right) {
  if (this->type(type).kind != program::TypeKind::Float) {
    return this->buildIntegerBinary(type, source, operation(token, isUnsigned),
                                    left, right);
  }
  using program::FloatingOperation;
  FloatingOperation selected;
  switch (token) {
    case parsing::TokenKind::PLUS:
      selected = FloatingOperation::Add;
      break;
    case parsing::TokenKind::MINUS:
      selected = FloatingOperation::Subtract;
      break;
    case parsing::TokenKind::STAR:
      selected = FloatingOperation::Multiply;
      break;
    case parsing::TokenKind::SLASH:
      selected = FloatingOperation::Divide;
      break;
    default:
      support::logAndThrowError(
          "Unsupported floating-point operator in semantic output");
  }
  return this->buildFloating(type, source, selected, left, right);
}

program::SemanticNodeId SemanticUnitBuilder::storage(
    DeclarationId target, program::SourceOrigin source) {
  ensureImportedDeclaration(target);
  return this->storage(reserveSemanticDeclaration(target),
                       construction_.declarationTypes.at(target), source);
}

program::TypeId SemanticUnitBuilder::referentType(DeclarationId target) {
  const auto id = construction_.declarationTypes.at(target);
  const auto record = this->type(id);
  return record.kind == program::TypeKind::Reference ? record.element : id;
}

program::SemanticNodeId SemanticUnitBuilder::place(
    DeclarationId target, program::SourceOrigin source) {
  return this->place(storage(target, source), source);
}

void SemanticUnitBuilder::constructValue(const ast::ArrayLiteralAST& array,
                                         sun::types::TypePtr resolved) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto type = this->type(resolved);
  const auto element = this->arraySlot(type);
  std::vector<SemanticNodeId> values;
  for (const auto& value : array.getElements()) {
    values.push_back(this->convertCheckedValue(this->node(*value), element,
                                               this->origin(*value)));
  }
  construction_.nodes.insert_or_assign(
      &array, this->buildConstruct(type, ValueCategory::Value,
                                   this->origin(array), {}, values));
}

void SemanticUnitBuilder::constructClassIndex(
    const ast::IndexAST& index, const sun::types::ClassMethod& getter,
    sun::types::TypePtr resultType) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto source = this->origin(index);
  SemanticNodeId receiver;
  if (auto found = construction_.places.find(index.getTarget());
      found != construction_.places.end()) {
    receiver = found->second;
  } else {
    const auto value = this->node(*index.getTarget());
    receiver =
        this->buildMaterialize(this->getNode(value)->type, source, value);
  }
  const auto integer = this->type(sun::types::Types::Int64());
  const auto boolean = this->type(sun::types::Types::Bool());
  TypeRecord array;
  array.kind = TypeKind::Array;
  array.element = integer;
  array.dimensions = {index.getIndices().size()};
  const sun::types::ClassType* range = nullptr;
  if (index.hasSlices()) {
    const auto parameter = getter.paramTypes.size() == 1
                               ? sun::types::unwrapRef(getter.paramTypes[0])
                               : nullptr;
    if (!parameter || !parameter->isArray()) {
      support::logAndThrowError(
          "Slice method requires a borrowed array of range records",
          index.getLocation());
    }
    const auto element =
        static_cast<const sun::types::ArrayType&>(*parameter).getElementType();
    if (!element || !element->isClass()) {
      support::logAndThrowError("Slice method requires range records",
                                index.getLocation());
    }
    range = static_cast<const sun::types::ClassType*>(element.get());
    const auto& fields = range->getFields();
    if (range->isPacked() || fields.size() != 4 ||
        this->type(fields[0].type) != integer ||
        this->type(fields[1].type) != integer ||
        this->type(fields[2].type) != boolean ||
        this->type(fields[3].type) != boolean) {
      support::logAndThrowError(
          "Slice range requires start/end integers and two presence flags",
          index.getLocation());
    }
    array.element = this->type(element);
  }
  const auto arrayType = this->internType(array);
  std::vector<SemanticNodeId> offsets;
  /** Convert a written bound to the existing signed range representation. */
  auto bound = [&](const ast::ExprAST* expression) {
    if (!expression) {
      return this->constant(integer, source, 0);
    }
    const auto value = this->node(*expression);
    const auto kind = this->type(this->getNode(value)->type).kind;
    if (kind != TypeKind::Integer && kind != TypeKind::Bool &&
        kind != TypeKind::Char) {
      support::logAndThrowError("Class index must be an integer",
                                index.getLocation());
    }
    return this->convertCheckedValue(value, integer, source, true);
  };
  for (const auto& dimension : index.getIndices()) {
    const auto first = bound(dimension->getStart());
    if (!range) {
      offsets.push_back(first);
      continue;
    }
    const auto last = dimension->isRange()
                          ? bound(dimension->getEnd())
                          : this->buildIntegerBinary(
                                integer, source, IntegerBinaryOperation::Add,
                                first, this->constant(integer, source, 1));
    program::ResolvedConstruction value{array.element, source};
    for (const auto& field : range->getFields()) {
      value.fields.push_back(
          this->reserveSemanticDeclaration(field.declarationId));
    }
    value.arguments = {
        first, last, this->constant(boolean, source, dimension->hasStart()),
        this->constant(boolean, source,
                       dimension->isRange() ? dimension->hasEnd() : true)};
    const auto constructed = this->buildConstruct(value);
    offsets.push_back(dimension->isRange()
                          ? constructed
                          : this->buildEvaluate(array.element, source, {first},
                                                {}, constructed));
  }
  const auto values = this->buildConstruct(arrayType, ValueCategory::Value,
                                           source, {}, offsets);
  const auto storage = this->buildMaterialize(arrayType, source, values);
  construction_.classIndices.emplace(
      &index,
      SourceConstructionState::ClassIndex{
          getter.declarationId, this->type(resultType), receiver, storage});
}

void SemanticUnitBuilder::constructIndex(const ast::IndexAST& index,
                                         sun::types::TypePtr resolved) {
  if (!constructionEnabled()) {
    return;
  }
  if (index.hasSlices()) {
    support::logAndThrowError(
        "Array slicing (a:b) not yet implemented - use single indices",
        index.getLocation());
  }
  using namespace program;
  auto found = construction_.places.find(index.getTarget());
  auto place = found != construction_.places.end()
                   ? found->second
                   : this->node(*index.getTarget());
  const auto baseType = this->type(this->getNode(place)->type);
  const bool view =
      baseType.kind == TypeKind::Array && baseType.dimensions.empty();
  std::vector<SemanticNodeId> offsets;
  for (const auto& dimension : index.getIndices()) {
    auto offset = this->node(*dimension->getStart());
    const auto kind = this->type(this->getNode(offset)->type).kind;
    if (kind != TypeKind::Integer && kind != TypeKind::Bool) {
      support::logAndThrowError("Array index must be an integer",
                                index.getLocation());
    }
    offset = this->convertCheckedValue(offset,
                                       this->type(sun::types::Types::Int64()),
                                       this->origin(index), true);
    if (view) {
      offsets.push_back(offset);
    } else {
      const auto element = this->arraySlot(this->getNode(place)->type);
      place = this->buildIndex(element, ValueCategory::Storage,
                               this->origin(index), place, offset);
    }
  }
  if (view) {
    place = this->buildIndex(this->type(resolved), ValueCategory::Storage,
                             this->origin(index), place, offsets.at(0),
                             {offsets.begin() + 1, offsets.end()});
  }
  if (this->getNode(place)->type != this->type(resolved)) {
    support::logAndThrowError(
        "Array projection does not match the selected result",
        index.getLocation());
  }
  construction_.places.insert_or_assign(&index, place);
}

void SemanticUnitBuilder::constructIndexedAssignment(
    const ast::IndexedAssignmentAST& assignment, DeclarationId setter) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  if (setter) {
    if (static_cast<const ast::IndexAST&>(*assignment.getTarget())
            .hasSlices()) {
      support::logAndThrowError("Cannot use range slices in indexed access",
                                assignment.getLocation());
    }
    const auto& index = construction_.classIndices.at(assignment.getTarget());
    const auto source = this->origin(assignment);
    const auto value = this->node(*assignment.getValue());
    const auto& function = semanticFunction(setter);
    const auto signature = this->type(function.type);
    auto arguments = this->indexArguments(index, setter, source);
    arguments.push_back(
        this->convertCheckedValue(value, signature.parameters.at(1), source));
    const auto call = this->buildCall(
        signature.result, ValueCategory::Value, source,
        this->reserveSemanticDeclaration(setter), function.type, arguments);
    construction_.nodes.insert_or_assign(
        &assignment,
        this->buildEvaluate(
            this->getNode(value)->type, source,
            {index.receiverStorage, index.indicesStorage, value}, call, value));
    return;
  }
  const auto place = construction_.places.at(assignment.getTarget());
  const auto type = this->getNode(place)->type;
  const auto source = this->origin(assignment);
  const auto value = this->node(*assignment.getValue());
  construction_.nodes.insert_or_assign(
      &assignment,
      this->buildAssign(
          this->getNode(value)->type, ValueCategory::Value, source, place,
          this->convertCheckedValue(value, type, source), false, value));
}

void SemanticUnitBuilder::constructArrayQuery(
    const ast::CallExprAST& call, const ast::MemberAccessAST& member,
    sun::types::TypePtr arrayType) {
  if (!constructionEnabled()) {
    return;
  }
  const auto source = this->origin(call);
  const auto integer = this->type(sun::types::Types::Int64());
  const auto array = this->node(*member.getObject());
  if (this->getNode(array)->type != this->type(arrayType)) {
    support::logAndThrowError("Array query receiver has an inconsistent type",
                              call.getLocation());
  }
  const auto dimension =
      call.getArgs().empty()
          ? program::SemanticNodeId{}
          : this->convertCheckedValue(this->node(*call.getArgs().front()),
                                      integer, source, true);
  construction_.nodes.insert_or_assign(
      &call, this->buildArrayQuery(integer, source, array, dimension));
}

void SemanticUnitBuilder::constructValue(const ast::BoolLiteralAST& literal) {
  if (!constructionEnabled()) {
    return;
  }
  if (construction_.nodes.contains(&literal)) {
    return;
  }
  construction_.nodes.insert_or_assign(
      &literal, this->constant(this->type(sun::types::Types::Bool()),
                               this->origin(literal), literal.getValue()));
}

void SemanticUnitBuilder::constructValue(const ast::NullLiteralAST& literal) {
  if (!constructionEnabled()) {
    return;
  }
  if (construction_.nodes.contains(&literal)) {
    return;
  }
  const auto type = this->type(sun::types::Types::NullPointer());
  construction_.nodes.insert_or_assign(
      &literal,
      this->buildConstant(
          type, program::ValueCategory::Value, this->origin(literal), {},
          program::ConstantEvalResult{
              type, program::ConstantEvalResultKind::NullPointer, 0, {}, {}}));
}

void SemanticUnitBuilder::constructValue(const ast::StringLiteralAST& literal) {
  if (!constructionEnabled()) {
    return;
  }
  if (construction_.nodes.contains(&literal)) {
    return;
  }
  const auto type = this->type(sun::types::Types::String());
  construction_.nodes.insert_or_assign(
      &literal,
      this->buildConstant(
          type, program::ValueCategory::Value, this->origin(literal), {},
          program::ConstantEvalResult{type,
                                      program::ConstantEvalResultKind::String,
                                      0,
                                      literal.getValue(),
                                      {}}));
}

void SemanticUnitBuilder::constructValue(const ast::CharLiteralAST& literal) {
  if (!constructionEnabled()) {
    return;
  }
  if (construction_.nodes.contains(&literal)) {
    return;
  }
  const auto type = this->type(literal.isByte() ? sun::types::Types::UInt8()
                                                : sun::types::Types::Char());
  construction_.nodes.insert_or_assign(
      &literal,
      this->constant(type, this->origin(literal), literal.getValue()));
}

void SemanticUnitBuilder::constructLiteral(const ast::NumberExprAST& literal,
                                           sun::types::TypePtr resolvedType) {
  if (!constructionEnabled()) {
    return;
  }
  const auto selectedType = this->type(resolvedType);
  this->origin(literal);
  if (auto found = construction_.nodes.find(&literal);
      found != construction_.nodes.end()) {
    if (this->getNode(found->second)->type != selectedType) {
      support::logAndThrowError("Cannot retype a completed semantic literal",
                                literal.getLocation());
    }
    return;
  }
  if (literal.isFloat()) {
    const uint64_t bits =
        resolvedType->numericBitWidth() == 32
            ? std::bit_cast<uint32_t>(static_cast<float>(literal.getFloatVal()))
            : std::bit_cast<uint64_t>(literal.getFloatVal());
    construction_.literals.insert_or_assign(
        &literal,
        program::ConstantEvalResult{selectedType,
                                    program::ConstantEvalResultKind::Float,
                                    bits,
                                    {},
                                    {}});
    return;
  }
  const auto magnitude = literal.getMagnitude();
  construction_.literals.insert_or_assign(
      &literal, program::ConstantEvalResult{
                    selectedType,
                    program::ConstantEvalResultKind::Integer,
                    literal.isNegative() ? uint64_t(0) - magnitude : magnitude,
                    {},
                    {}});
}

void SemanticUnitBuilder::constructEnumValue(const ast::ExprAST& expression,
                                             sun::types::TypePtr type,
                                             uint64_t bits) {
  if (!constructionEnabled()) {
    return;
  }
  if (!construction_.nodes.contains(&expression)) {
    const auto selected = this->type(type);
    if (static_cast<const sun::types::EnumType&>(*type).hasPayload()) {
      for (const auto& variant :
           static_cast<const sun::types::EnumType&>(*type).getVariants()) {
        if (static_cast<uint64_t>(variant.value) == bits) {
          program::ResolvedConstruction value{selected,
                                              this->origin(expression)};
          value.variant =
              this->reserveSemanticDeclaration(variant.declarationId);
          construction_.nodes.emplace(&expression, this->buildConstruct(value));
          return;
        }
      }
      support::logAndThrowError("Selected enum tag has no declared variant");
    }
    construction_.nodes.emplace(
        &expression, this->constant(selected, this->origin(expression), bits));
  }
}

void SemanticUnitBuilder::constructField(const ast::ExprAST& expression,
                                         const ast::ExprAST& object,
                                         const sun::types::ClassField& field) {
  if (!constructionEnabled()) {
    return;
  }
  const auto source = this->origin(expression);
  program::SemanticNodeId base;
  this->completeClassIndex(object);
  const auto place = construction_.places.find(&object);
  const auto value = place == construction_.places.end()
                         ? this->node(object)
                         : program::SemanticNodeId{};
  const auto objectType =
      this->getNode(place != construction_.places.end() ? place->second : value)
          ->type;
  const auto description = this->type(objectType);
  if (description.kind == program::TypeKind::Pointer) {
    program::TypeRecord reference;
    reference.kind = program::TypeKind::Reference;
    reference.element = description.element;
    reference.isMutable = true;
    base = this->buildDereference(
        description.element, source,
        this->buildConvert(
            this->internType(reference), program::ValueCategory::Value, source,
            this->node(object), program::ConversionKind::RawPointerAsReference,
            {.retainPointerLifetime =
                 object.getType() == ast::ASTNodeType::VARIABLE_REFERENCE}));
  } else if (place != construction_.places.end()) {
    base = place->second;
  } else {
    base = this->buildMaterialize(objectType, source, value);
  }
  const auto fieldType = this->type(field.type);
  auto selected =
      this->buildField(fieldType, program::ValueCategory::Storage, source, base,
                       this->reserveSemanticDeclaration(field.declarationId));
  if (this->type(fieldType).kind == program::TypeKind::Reference &&
      !dynamic_cast<const ast::MemberAssignmentAST*>(&expression)) {
    const auto reference = this->buildLoad(
        fieldType, program::ValueCategory::Value, source, selected);
    selected = this->buildDereference(this->type(fieldType).element, source,
                                      reference);
  }
  construction_.places.insert_or_assign(&expression, selected);
}

void SemanticUnitBuilder::constructFieldInitialization(
    const ast::MemberAssignmentAST& assignment, bool startsLife) {
  if (!constructionEnabled()) {
    return;
  }
  this->resolveFieldInitialization(construction_.nodes.at(&assignment),
                                   startsLife);
}

void SemanticUnitBuilder::constructFieldStore(
    const ast::MemberAssignmentAST& assignment,
    const sun::types::ClassField& field) {
  if (!constructionEnabled()) {
    return;
  }
  constructField(assignment, *assignment.getObject(), field);
  const auto source = this->origin(assignment);
  const auto value =
      this->argument(*assignment.getValue(), this->type(field.type), source);
  construction_.nodes.insert_or_assign(
      &assignment,
      this->buildAssign(this->type(sun::types::Types::Void()),
                        program::ValueCategory::Statement, source,
                        construction_.places.at(&assignment), value, false));
  construction_.places.erase(&assignment);
}

void SemanticUnitBuilder::constructStructLiteral(
    const ast::StructLiteralAST& literal, sun::types::TypePtr type,
    const std::vector<const sun::types::ClassField*>& fields) {
  if (!constructionEnabled()) {
    return;
  }
  program::ResolvedConstruction value{this->type(type), this->origin(literal)};
  for (size_t index = 0; index < fields.size(); ++index) {
    value.fields.push_back(
        this->reserveSemanticDeclaration(fields[index]->declarationId));
    value.arguments.push_back(this->argument(
        *literal.getFields()[index].value, this->type(fields[index]->type),
        this->origin(*literal.getFields()[index].value)));
  }
  construction_.nodes.insert_or_assign(&literal, this->buildConstruct(value));
}

void SemanticUnitBuilder::constructClass(
    const ast::ExprAST& call,
    const std::vector<std::unique_ptr<ast::ExprAST>>& arguments,
    sun::types::TypePtr type, DeclarationId constructor) {
  if (!constructionEnabled()) {
    return;
  }
  if (construction_.nodes.contains(&call)) {
    return;
  }
  const auto& selected = static_cast<const sun::types::ClassType&>(*type);
  program::ResolvedConstruction value{this->type(type), this->origin(call)};
  if (const auto* invocation = dynamic_cast<const ast::CallExprAST*>(&call)) {
    this->addSourceValue(
        {this->origin(*invocation->getCallee()), value.type,
         this->reserveSemanticDeclaration(selected.getDeclarationId())});
  }
  if (constructor) {
    value.constructor = this->reserveSemanticDeclaration(constructor);
    const auto signature = this->type(semanticFunction(constructor).type);
    for (size_t index = 0; index < arguments.size(); ++index) {
      value.arguments.push_back(this->argument(
          *arguments[index], signature.parameters.at(index), value.origin));
    }
  } else {
    if (!arguments.empty() || selected.getMethod("init")) {
      support::logAndThrowError(
          "Class constructor requires a published initializer",
          call.getLocation());
    }
    for (const auto& field : selected.getFields()) {
      value.fields.push_back(
          this->reserveSemanticDeclaration(field.declarationId));
      const auto fieldType = this->type(field.type);
      value.arguments.push_back(this->buildConstant(
          fieldType, program::ValueCategory::Value, value.origin, {},
          program::ConstantEvalResult{fieldType,
                                      program::ConstantEvalResultKind::Zero}));
    }
  }
  construction_.nodes.insert_or_assign(&call, this->buildConstruct(value));
}

void SemanticUnitBuilder::constructEnum(
    const ast::CallExprAST& call, sun::types::TypePtr type,
    const sun::types::EnumVariant& variant) {
  if (!constructionEnabled()) {
    return;
  }
  if (construction_.nodes.contains(&call) ||
      construction_.places.contains(&call)) {
    return;
  }
  program::ResolvedConstruction value{this->type(type), this->origin(call)};
  value.variant = this->reserveSemanticDeclaration(variant.declarationId);
  for (size_t index = 0; index < call.getArgs().size(); ++index) {
    value.arguments.push_back(this->argument(
        *call.getArgs()[index], this->type(variant.payloadTypes[index]),
        this->origin(call)));
  }
  construction_.nodes.insert_or_assign(&call, this->buildConstruct(value));
}

void SemanticUnitBuilder::constructRead(const ExprAST& expression,
                                        DeclarationId target) {
  if (!constructionEnabled()) {
    return;
  }

  using namespace program;
  const auto source = this->origin(expression);
  ensureImportedDeclaration(target);
  if (construction_.functions.contains(target)) {
    construction_.functionValues.insert_or_assign(&expression, target);
    return;
  }
  if (!construction_.places.contains(&expression)) {
    construction_.places.emplace(&expression, this->place(target, source));
  }
}

void SemanticUnitBuilder::constructValue(const ast::BinaryExprAST& binary,
                                         sun::types::TypePtr resultType,
                                         bool unsignedOperation) {
  if (!constructionEnabled()) {
    return;
  }
  const ExprAST& expression = binary;
  using namespace program;
  const auto source = this->origin(expression);
  SemanticNodeId result;

  auto left = this->node(*binary.getLHS()),
       right = this->node(*binary.getRHS());
  const auto target = this->type(resultType);
  if (binary.getOp().kind == parsing::TokenKind::AND ||
      binary.getOp().kind == parsing::TokenKind::OR) {
    const bool isAnd = binary.getOp().kind == parsing::TokenKind::AND;
    const auto boolean = this->type(sun::types::Types::Bool());
    /** Convert each operand at its evaluation site, preserving short
     * circuiting. */
    auto truth = [&](SemanticNodeId value) {
      const auto type = this->getNode(value)->type;
      if (this->type(type).kind == TypeKind::Bool) {
        return value;
      }
      return this->buildCompare(
          boolean, source,
          this->comparison(ComparisonOperation::NotEqual, type), false, value,
          this->constant(type, source, 0));
    };
    left = truth(left);
    right = truth(right);
    auto skipped = this->constant(boolean, source, isAnd ? 0 : 1);
    auto thenBlock = this->buildBlock(boolean, ValueCategory::Value, source,
                                      {isAnd ? right : skipped});
    auto elseBlock = this->buildBlock(boolean, ValueCategory::Value, source,
                                      {isAnd ? skipped : right});
    const auto selected = this->buildBranch(boolean, ValueCategory::Value,
                                            source, left, thenBlock, elseBlock);
    if (!resultType->isBool()) {
      this->setBooleanSign(selected, !resultType->isUnsigned());
    }
    construction_.nodes.insert_or_assign(&expression, selected);
    return;
  }
  if (binary.getOp().kind == parsing::TokenKind::EQUAL_EQUAL ||
      binary.getOp().kind == parsing::TokenKind::NOT_EQUAL ||
      binary.getOp().kind == parsing::TokenKind::LESS ||
      binary.getOp().kind == parsing::TokenKind::LESS_EQUAL ||
      binary.getOp().kind == parsing::TokenKind::GREATER ||
      binary.getOp().kind == parsing::TokenKind::GREATER_EQUAL) {
    const auto leftType = this->getNode(left)->type;
    const auto rightType = this->getNode(right)->type;
    const auto common =
        this->type(leftType).kind == TypeKind::NullPointer ? rightType
        : this->scalarWidth(leftType) >= this->scalarWidth(rightType)
            ? leftType
            : rightType;
    ComparisonOperation operation;
    using parsing::TokenKind;
    switch (binary.getOp().kind) {
      case TokenKind::EQUAL_EQUAL:
        operation = ComparisonOperation::Equal;
        break;
      case TokenKind::NOT_EQUAL:
        operation = ComparisonOperation::NotEqual;
        break;
      case TokenKind::LESS:
        operation = ComparisonOperation::Less;
        break;
      case TokenKind::LESS_EQUAL:
        operation = ComparisonOperation::LessEqual;
        break;
      case TokenKind::GREATER:
        operation = ComparisonOperation::Greater;
        break;
      case TokenKind::GREATER_EQUAL:
        operation = ComparisonOperation::GreaterEqual;
        break;
      default:
        support::logAndThrowError(
            "Unsupported boolean operation in semantic output");
    }
    left = this->convertCheckedValue(
        left, common, source,
        this->type(leftType).kind == TypeKind::Bool && this->booleanSign(left));
    right = this->convertCheckedValue(
        right, common, source,
        this->type(rightType).kind == TypeKind::Bool &&
            this->booleanSign(right));
    result =
        this->buildCompare(target, source, this->comparison(operation, common),
                           unsignedOperation, left, right);
    construction_.nodes.insert_or_assign(&expression, result);
    return;
  }

  const auto leftType = this->getNode(left)->type;
  const auto rightType = this->getNode(right)->type;
  const bool leftBoolean = this->type(leftType).kind == TypeKind::Bool;
  const bool rightBoolean = this->type(rightType).kind == TypeKind::Bool;
  const auto arithmeticType =
      leftBoolean || rightBoolean
          ? (this->scalarWidth(leftType) >= this->scalarWidth(rightType)
                 ? leftType
                 : rightType)
          : target;
  result = this->arithmetic(
      arithmeticType, source, binary.getOp().kind, unsignedOperation,
      this->convertCheckedValue(left, arithmeticType, source,
                                leftBoolean && this->booleanSign(left)),
      this->convertCheckedValue(right, arithmeticType, source,
                                rightBoolean && this->booleanSign(right)));

  construction_.nodes.insert_or_assign(&expression, result);
}

void SemanticUnitBuilder::constructValue(const ast::UnaryExprAST& unary) {
  if (!constructionEnabled()) {
    return;
  }
  const ExprAST& expression = unary;
  using namespace program;
  const auto source = this->origin(expression);
  SemanticNodeId result;

  auto operand = this->node(*unary.getOperand());
  auto type = this->getNode(operand)->type;
  if (unary.getOp().kind == parsing::TokenKind::NOT) {
    auto zero = this->constant(type, source, 0);
    construction_.nodes.insert_or_assign(
        &expression,
        this->buildCompare(type, source, ComparisonOperation::Equal, false,
                           operand, zero));
    return;
  }
  if (this->type(type).kind == TypeKind::Float) {
    construction_.nodes.insert_or_assign(
        &expression,
        this->buildFloating(type, source, FloatingOperation::Negate, operand));
    return;
  }
  const bool negate = unary.getOp().kind == parsing::TokenKind::MINUS;
  auto value = this->constant(type, source, negate ? 0 : UINT64_MAX);
  result = this->buildIntegerBinary(
      type, source,
      negate ? IntegerBinaryOperation::Subtract : IntegerBinaryOperation::Xor,
      value, operand);

  construction_.nodes.insert_or_assign(&expression, result);
}

void SemanticUnitBuilder::beginVariableDeclarationConstruction(
    const ast::VariableCreationAST& variable,
    sun::types::TypePtr resolvedType) {
  if (!constructionEnabled()) {
    return;
  }
  const auto localId =
      sourceContext().declarationRegistry().getDeclarationId(variable);
  if (construction_.declarationTypes.contains(localId)) {
    return;
  }
  auto record = resolveSemanticVariable(variable, resolvedType);
  auto& canonical = mutableDeclaration<VariableDeclarationRecord>(localId);
  record.persistentId = canonical.persistentId;
  record.bundleHash = canonical.bundleHash;
  canonical = std::move(record);
  construction_.declarationTypes.emplace(localId, canonical.type);
}

void SemanticUnitBuilder::constructVariable(
    const ast::VariableCreationAST& variable,
    sun::types::TypePtr resolvedType) {
  if (!constructionEnabled()) {
    return;
  }
  const auto source = origin(variable);
  const auto localId =
      sourceContext().declarationRegistry().getDeclarationId(variable);
  if ((variable.isPrecompiled() || variable.isCExtern()) &&
      this->state(reserveSemanticDeclaration(localId)) ==
          program::RecordState::Complete) {
    return;
  }
  beginVariableDeclarationConstruction(variable, resolvedType);
  auto record = mutableDeclaration<VariableDeclarationRecord>(localId);
  const auto id = reserveSemanticDeclaration(localId);
  if (variable.isPrecompiled() || variable.isCExtern()) {
    this->defineDeclaration(id, record);
    return;
  }

  const auto initializer =
      this->type(record.type).kind == program::TypeKind::Reference
          ? argument(*variable.getValue(), record.type, source)
          : convertCheckedValue(node(*variable.getValue()), record.type,
                                source);
  const auto result = this->completeVariable(id, record, initializer,
                                             isGlobalVariable(localId));
  construction_.nodes.insert_or_assign(&variable, result);
}

bool SemanticUnitBuilder::isGlobalVariable(DeclarationId id) const {
  const auto owner =
      sourceContext().declarationRegistry().getDeclarationRecord(id).owner;
  return !owner || sourceContext().declarationRegistry().getSourceKind(owner) ==
                       DeclarationKind::Module;
}

VariableDeclarationRecord SemanticUnitBuilder::resolveSemanticVariable(
    const ast::VariableCreationAST& variable,
    sun::types::TypePtr resolvedType) {
  using namespace program;
  const auto localId =
      sourceContext().declarationRegistry().getDeclarationId(variable);
  const auto source = origin(variable);
  VariableDeclarationRecord record;
  record.name = variable.getName();
  record.isConst = variable.isConst();
  const auto owner =
      sourceContext().declarationRegistry().getDeclarationRecord(localId).owner;
  const bool global = isGlobalVariable(localId);
  if (global && resolvedType->isEnum() &&
      static_cast<const sun::types::EnumType&>(*resolvedType).hasPayload()) {
    support::logAndThrowError(
        "Global variables of payload-carrying enum types are not yet supported",
        variable.getLocation());
  }
  record.owner =
      owner ? this->reserveSemanticDeclaration(owner) : DeclarationId{};
  const auto module = sourceContext()
                          .declarationRegistry()
                          .getDeclarationRecord(localId)
                          .module;
  record.module =
      module ? this->reserveSemanticDeclaration(module) : DeclarationId{};
  record.type = this->type(resolvedType);
  if (!global && (!resolvedType->isLambda() || variable.getTypeAnnotation())) {
    record.lifetimes =
        this->lifetimeContract(resolvedType, semanticFunction(owner));
  }
  record.origins = {source};
  const auto id = this->reserveSemanticDeclaration(localId);
  if (global) {
    record.externalSymbol =
        sourceContext().state().declarationRegistry.getLinkerSymbol(id,
                                                                    "global");
  }
  if (variable.isPrecompiled() || variable.isCExtern()) {
    record.definition = variable.isCExtern() ? DefinitionKind::Foreign
                                             : DefinitionKind::Imported;
    if (variable.isCExtern()) {
      record.externalSymbol = variable.getLinkName();
    }
    record.bundleHash = sourceContext()
                            .declarationRegistry()
                            .getDeclarationRecord(localId)
                            .bundleHash;
  }
  return record;
}

void SemanticUnitBuilder::constructReference(
    const ast::ReferenceCreationAST& reference, sun::types::TypePtr type) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto source = this->origin(reference);
  const auto localId =
      sourceContext().declarationRegistry().getDeclarationId(reference);
  const auto& selected =
      sourceContext().declarationRegistry().getDeclarationRecord(localId);
  VariableDeclarationRecord record;
  record.name = reference.getName();
  record.owner = this->reserveSemanticDeclaration(selected.owner);
  record.module = selected.module
                      ? this->reserveSemanticDeclaration(selected.module)
                      : DeclarationId{};
  record.type = this->type(type);
  record.origins = {source};
  construction_.declarationTypes.emplace(localId, record.type);
  const auto target = construction_.places.at(reference.getTarget());
  const auto borrowed =
      this->buildConvert(record.type, ValueCategory::Value, source, target,
                         reference.isMutable() ? ConversionKind::BorrowMutable
                                               : ConversionKind::Borrow);
  const auto result = this->completeVariable(
      this->reserveSemanticDeclaration(localId), record, borrowed, false);
  construction_.nodes.insert_or_assign(&reference, result);
}

void SemanticUnitBuilder::constructGlobalInitialization(
    const ast::VariableCreationAST& variable,
    const constants::GlobalInitRecord& decision) {
  if (!constructionEnabled() || variable.isPrecompiled() ||
      variable.isCExtern()) {
    return;
  }
  program::Initialization initialization;
  initialization.declaration = this->reserveSemanticDeclaration(
      sourceContext().declarationRegistry().getDeclarationId(variable));
  initialization.isConst = decision.isConst;
  if (decision.value) {
    initialization.constantEvalResult = this->constantResult(*decision.value);
  } else {
    initialization.operation = this->node(variable);
    if (decision.reason) {
      initialization.startupReason = decision.reason->message;
      initialization.refusalOrigin = this->origin(decision.reason->position);
    }
  }
  this->addInitialization(initialization);
}

void SemanticUnitBuilder::constructAssignment(
    const ast::VariableAssignmentAST& assignment, DeclarationId target) {
  if (!constructionEnabled()) {
    return;
  }
  if (!target) {
    support::logAndThrowError("Unknown variable name in assignment: " +
                              assignment.getName());
  }
  constructStore(assignment, *assignment.getValue(), target);
}

void SemanticUnitBuilder::constructStore(const ExprAST& assignment,
                                         const ExprAST& value,
                                         DeclarationId target) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto source = this->origin(assignment);
  auto result = this->buildAssign(
      this->type(sun::types::Types::Void()), ValueCategory::Statement, source,
      this->place(target, source),
      this->convertCheckedValue(this->node(value), this->referentType(target),
                                source),
      false);
  construction_.nodes.insert_or_assign(&assignment, result);
}

void SemanticUnitBuilder::constructAssignment(
    const ast::CompoundAssignmentAST& compound, DeclarationId target,
    DeclarationId setter) {
  if (!constructionEnabled()) {
    return;
  }
  const ExprAST& expression = compound;
  using namespace program;
  const auto source = this->origin(expression);
  SemanticNodeId result;

  if (setter) {
    if (static_cast<const ast::IndexAST&>(*compound.getTarget()).hasSlices()) {
      support::logAndThrowError("Cannot use range slices in indexed access",
                                compound.getLocation());
    }
    const auto& index = construction_.classIndices.at(compound.getTarget());
    const auto left = this->node(*compound.getTarget());
    const auto right = this->node(*compound.getValue());
    const auto type = this->getNode(left)->type;
    const auto rightType = this->getNode(right)->type;
    auto common = this->scalarWidth(type) >= this->scalarWidth(rightType)
                      ? type
                      : rightType;
    auto computed =
        this->arithmetic(common, source, compound.binaryOpKind(),
                         this->type(type).kind == TypeKind::Integer &&
                             !this->type(type).isSigned,
                         this->convertCheckedValue(left, common, source),
                         this->convertCheckedValue(right, common, source));
    computed = this->convertCheckedValue(computed, type, source);
    const auto& function = semanticFunction(setter);
    const auto signature = this->type(function.type);
    auto arguments = this->indexArguments(index, setter, source);
    arguments.push_back(this->convertCheckedValue(
        computed, signature.parameters.at(1), source));
    const auto call = this->buildCall(
        signature.result, ValueCategory::Value, source,
        this->reserveSemanticDeclaration(setter), function.type, arguments);
    construction_.nodes.insert_or_assign(
        &expression, this->buildEvaluate(type, source,
                                         {index.receiverStorage,
                                          index.indicesStorage, computed},
                                         call, computed));
    return;
  }
  const auto selectedPlace = construction_.places.find(compound.getTarget());
  const auto place = selectedPlace != construction_.places.end()
                         ? selectedPlace->second
                         : this->place(target, source);
  const auto type = this->getNode(place)->type;
  const auto left = this->node(*compound.getTarget());
  const auto right = this->node(*compound.getValue());
  const auto rightType = this->getNode(right)->type;
  auto common = this->scalarWidth(type) >= this->scalarWidth(rightType)
                    ? type
                    : rightType;
  if (this->type(common).kind == TypeKind::Char) {
    common = this->type(sun::types::Types::Int32());
  }
  auto computed = this->arithmetic(
      common, source, compound.binaryOpKind(),
      this->type(type).kind == TypeKind::Integer && !this->type(type).isSigned,
      this->convertCheckedValue(
          left, common, source,
          this->type(type).kind == TypeKind::Bool && this->booleanSign(left)),
      this->convertCheckedValue(right, common, source,
                                this->type(rightType).kind == TypeKind::Bool &&
                                    this->booleanSign(right)));
  computed = this->convertCheckedValue(computed, type, source);
  result = this->buildAssign(type, ValueCategory::Value, source, place,
                             computed, false, computed);

  construction_.nodes.insert_or_assign(&expression, result);
}

bool SemanticUnitBuilder::needsSemanticBody(DeclarationId id) const {
  return !constructionEnabled() || !isImportedDeclaration(id) ||
         construction_.declarations.contains(id);
}

bool SemanticUnitBuilder::isImportedDeclaration(DeclarationId id) const {
  while (id) {
    if (construction_.importedRoots.contains(id)) {
      return true;
    }
    const auto& record =
        sourceContext().declarationRegistry().getDeclarationRecord(id);
    id = record.owner ? record.owner : record.module;
  }
  return false;
}

CallableDeclarationRecord& SemanticUnitBuilder::semanticFunction(
    DeclarationId id) {
  if (!construction_.functions.contains(id)) {
    ensureImportedDeclaration(id);
    if (!construction_.functions.contains(id)) {
      support::logAndThrowError(
          "Missing collected callable declaration record");
    }
  }
  return mutableDeclaration<CallableDeclarationRecord>(id);
}

void SemanticUnitBuilder::ensureImportedDeclaration(DeclarationId id) {
  if (contractOnly_ || !constructionEnabled() || !id ||
      !isImportedDeclaration(id) ||
      sourceContext().state().specializer.isPreparing(id) ||
      construction_.completedImports.contains(id) ||
      !construction_.completingImports.insert(id).second) {
    return;
  }
  auto finish =
      llvm::make_scope_exit([&] { construction_.completingImports.erase(id); });
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(id);
  const auto specialization =
      sourceContext().state().specializer.getSpecialization(id);
  const auto* syntax = sourceContext().state().getDeclarationSyntax(id);
  if (!syntax && specialization) {
    syntax =
        sourceContext().state().getDeclarationSyntax(specialization->source);
  }
  if (specialization && sourceContext().declarationRegistry().getSourceKind(
                            id) == DeclarationKind::Class) {
    if (auto instance =
            sourceContext().state().specializer.getClassSyntax(id)) {
      syntax = instance.get();
    }
  }
  if (sourceContext().declarationRegistry().getSourceKind(id) ==
      DeclarationKind::Module) {
    reserveSemanticDeclaration(id);
    if (this->state(id) != program::RecordState::Complete) {
      this->defineDeclaration(id,
                              mutableDeclaration<ModuleDeclarationRecord>(id));
    }
  } else if (sourceContext().declarationRegistry().getSourceKind(id) ==
             DeclarationKind::Class) {
    const auto* definition =
        dynamic_cast<const ast::ClassDefinitionAST*>(syntax);
    if (definition && definition->isGeneric() && !specialization) {
      auto* scope = sourceContext().lookupModuleScope(identity.module);
      SemanticContext::ScopeSwitchGuard restore(
          sourceContext(), scope ? scope : sourceContext().scope());
      beginDeclarationConstruction(*definition, true);
    } else {
      const auto selected = sourceContext().types()->getClass(id);
      constructClassDefinition(selected, definition);
      for (const auto& member : selected->getMethods()) {
        ensureImportedDeclaration(member.declarationId);
      }
      completeClassContracts(id);
      if (this->state(id) != program::RecordState::Complete) {
        this->defineDeclaration(id,
                                mutableDeclaration<ClassDeclarationRecord>(id));
      }
    }
  } else if (sourceContext().declarationRegistry().getSourceKind(id) ==
             DeclarationKind::Interface) {
    const auto* definition =
        dynamic_cast<const ast::InterfaceDefinitionAST*>(syntax);
    if (!definition) {
      support::logAndThrowError("Imported interface has no source contract");
    }
    if (definition->isGeneric() && !specialization) {
      beginDeclarationConstruction(*definition, true);
    } else {
      const auto selected = sourceContext().types()->getInterface(id);
      constructInterfaceDefinition(selected, *definition);
      for (const auto& member : selected->getMethods()) {
        ensureImportedDeclaration(member.declarationId);
      }
    }
  } else if (sourceContext().declarationRegistry().getSourceKind(id) ==
             DeclarationKind::Enum) {
    const auto* definition =
        dynamic_cast<const ast::EnumDefinitionAST*>(syntax);
    if (definition && definition->isGeneric() && !specialization) {
      beginDeclarationConstruction(*definition, true);
    } else {
      completeEnum(sourceContext().types()->getEnum(id));
    }
  } else if (sourceContext().declarationRegistry().getSourceKind(id) ==
             DeclarationKind::Function) {
    const auto* function = dynamic_cast<const ast::FunctionAST*>(syntax);
    if (!function) {
      support::logAndThrowError("Imported function has no source signature");
    }
    beginFunctionDeclarationConstruction(
        sourceContext().declarationRegistry().getDeclarationId(*function));
    auto& record = mutableDeclaration<FunctionDeclarationRecord>(id);
    if (!record.type && record.definition != DefinitionKind::Template) {
      return;
    }
    if (record.definition != DefinitionKind::Template &&
        record.definition != DefinitionKind::Executable &&
        this->state(id) != program::RecordState::Complete) {
      this->defineDeclaration(id, record);
    }
  } else if (const auto* variable =
                 dynamic_cast<const ast::VariableCreationAST*>(syntax);
             variable && (variable->isPrecompiled() || variable->isCExtern())) {
    constructVariable(*variable,
                      sourceContext().expressionFacts().get(*variable));
  } else if (identity.owner) {
    ensureImportedDeclaration(identity.owner);
  }
  if (construction_.classTemplates.contains(id)) {
    this->defineDeclaration(id, mutableDeclaration<ClassDeclarationRecord>(id));
  } else if (construction_.interfaceTemplates.contains(id)) {
    this->defineDeclaration(id,
                            mutableDeclaration<InterfaceDeclarationRecord>(id));
  } else if (construction_.enumTemplates.contains(id)) {
    this->defineDeclaration(id, mutableDeclaration<EnumDeclarationRecord>(id));
  } else if (auto function = construction_.functions.find(id);
             function != construction_.functions.end() &&
             mutableDeclaration<CallableDeclarationRecord>(*function)
                     .definition == DefinitionKind::Template) {
    this->defineDeclaration(
        id, mutableDeclaration<CallableDeclarationRecord>(*function));
  }
  construction_.completedImports.insert(id);
}

void SemanticUnitBuilder::completeClassContracts(DeclarationId id) {
  if (!constructionEnabled() || !construction_.classDefinitions.contains(id) ||
      sourceContext().state().specializer.isPreparing(id)) {
    return;
  }
  const auto selected = sourceContext().types()->getClass(id);
  auto& record = mutableDeclaration<ClassDeclarationRecord>(id);
  record.destructor =
      selected->getDeinitializer()
          ? reserveSemanticDeclaration(selected->getDeinitializer())
          : DeclarationId{};
  ensureImportedDeclaration(record.destructor);
  record.interfaces.clear();
  record.interfaceMethods.clear();
  std::set<DeclarationId> requirements;
  for (auto interface : selected->getImplementedInterfaces()) {
    record.interfaces.push_back(
        type(sourceContext().types()->getInterface(interface)));
    for (const auto& method :
         sourceContext().types()->getInterface(interface)->getMethods()) {
      if (!method.isGeneric() &&
          requirements.insert(method.declarationId).second) {
        ensureImportedDeclaration(method.declarationId);
        const auto implementation =
            selected->getInterfaceMethod(method.declarationId);
        ensureImportedDeclaration(implementation);
        record.interfaceMethods.emplace_back(
            reserveSemanticDeclaration(method.declarationId),
            reserveSemanticDeclaration(implementation));
      }
    }
  }
}

DeclarationId SemanticUnitBuilder::selectedDeclaration(
    program::SemanticNodeId id) {
  const auto node = this->getNode(id);
  if (const auto* storage =
          dynamic_cast<const program::StorageNode*>(node.get())) {
    return storage->declaration;
  }
  if (const auto* field = dynamic_cast<const program::FieldNode*>(node.get())) {
    return field->field;
  }
  if (const auto* function =
          dynamic_cast<const program::FunctionValueNode*>(node.get())) {
    return function->function;
  }
  if (const auto* call = dynamic_cast<const program::CallNode*>(node.get())) {
    return call->callee;
  }
  if (const auto* load = dynamic_cast<const program::LoadNode*>(node.get())) {
    return selectedDeclaration(load->storage);
  }
  if (const auto* convert =
          dynamic_cast<const program::ConvertNode*>(node.get())) {
    return selectedDeclaration(convert->value);
  }
  if (const auto* dereference =
          dynamic_cast<const program::DereferenceNode*>(node.get())) {
    return selectedDeclaration(dereference->reference);
  }
  return {};
}

void SemanticUnitBuilder::retainSourceValues() {
  for (const auto& [syntax, source] : construction_.origins) {
    program::SourceValue value{source, {}, {}};
    if (auto found = construction_.nodes.find(syntax);
        found != construction_.nodes.end()) {
      value.type = this->getNode(found->second)->type;
      value.target = selectedDeclaration(found->second);
    }
    if (auto found = construction_.places.find(syntax);
        found != construction_.places.end()) {
      if (!value.type) {
        value.type = this->getNode(found->second)->type;
      }
      if (!value.target) {
        value.target = selectedDeclaration(found->second);
      }
    }
    if (auto found = construction_.literals.find(syntax);
        found != construction_.literals.end()) {
      value.type = found->second.type;
    }
    if (auto found = construction_.functionValues.find(syntax);
        found != construction_.functionValues.end()) {
      const auto function = construction_.functions.find(found->second);
      if (function != construction_.functions.end()) {
        value.type =
            mutableDeclaration<CallableDeclarationRecord>(*function).type;
        value.target = reserveSemanticDeclaration(found->second);
      }
    }
    if (value.type || value.target) {
      this->addSourceValue(value);
    }
  }
}

std::unique_ptr<const program::SemanticUnit>
SemanticUnitBuilder::finishProgramConstruction() {
  // Contracts prepared without bodies may reference imported nominal types.
  // Complete their definitions once import preparation has resolved all shapes.
  const std::vector<DeclarationId> selectedDeclarations(
      construction_.declarations.begin(), construction_.declarations.end());
  for (const auto id : selectedDeclarations) {
    ensureImportedDeclaration(id);
  }
  for (auto id : construction_.modules) {
    auto& record = mutableDeclaration<ModuleDeclarationRecord>(id);
    if (this->state(id) != program::RecordState::Complete) {
      this->defineDeclaration(reserveSemanticDeclaration(id), record);
    }
  }
  std::optional<std::vector<DeclarationId>> templateEnvironment;
  /** Complete a template with the source declarations visible at module scope.
   * For example, a generic function retains globals needed by later instances.
   * @param id Identity of the unfinished template.
   * @param record Template record to complete.
   */
  const auto completeTemplate = [&](DeclarationId id, auto& record) {
    if (!templateEnvironment) {
      templateEnvironment.emplace();
      const auto& registry = sourceContext().declarationRegistry();
      for (auto source : construction_.declarations) {
        const auto& identity = registry.getDeclarationRecord(source);
        if (!identity.owner || registry.getSourceKind(identity.owner) ==
                                   semantic_analysis::DeclarationKind::Module) {
          templateEnvironment->push_back(source);
        }
      }
    }
    auto& environment = record.generic->environment;
    environment.insert(environment.end(), templateEnvironment->begin(),
                       templateEnvironment->end());
    this->defineDeclaration(reserveSemanticDeclaration(id), record);
  };
  for (auto id : construction_.functions) {
    if (!construction_.declarations.contains(id)) {
      continue;
    }
    auto& record = mutableDeclaration<CallableDeclarationRecord>(id);
    if (this->state(id) == program::RecordState::Complete) {
      continue;
    }
    if (record.definition == DefinitionKind::Contract ||
        record.definition == DefinitionKind::Imported ||
        record.definition == DefinitionKind::Foreign) {
      const auto declaration = reserveSemanticDeclaration(id);
      if (this->state(declaration) == program::RecordState::Reserved) {
        this->defineDeclaration(declaration, record);
      }
      continue;
    }
    if (record.definition != DefinitionKind::Template) {
      continue;
    }
    completeTemplate(id, record);
  }
  for (auto id : construction_.interfaceTemplates) {
    auto& record = mutableDeclaration<InterfaceDeclarationRecord>(id);
    if (this->state(id) == program::RecordState::Complete) {
      continue;
    }
    completeTemplate(id, record);
  }
  for (auto id : construction_.enumTemplates) {
    auto& record = mutableDeclaration<EnumDeclarationRecord>(id);
    if (this->state(id) == program::RecordState::Complete) {
      continue;
    }
    completeTemplate(id, record);
  }
  for (auto id : construction_.classTemplates) {
    auto& record = mutableDeclaration<ClassDeclarationRecord>(id);
    if (this->state(id) == program::RecordState::Complete) {
      continue;
    }
    completeTemplate(id, record);
  }
  for (auto id : construction_.classDefinitions) {
    auto& record = mutableDeclaration<ClassDeclarationRecord>(id);
    if (this->state(id) != program::RecordState::Complete) {
      this->defineDeclaration(id, record);
    }
  }
  for (auto source : construction_.declarations) {
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(source);
    if (this->state(source) != program::RecordState::Complete) {
      support::logAndThrowError("Incomplete semantic declaration: " +
                                identity.name);
    }
  }
  retainSourceValues();
  return this->publish();
}

std::unique_ptr<const program::SemanticSnapshot>
SemanticUnitBuilder::takeConstructionSnapshot() {
  retainSourceValues();
  return this->takeSnapshot();
}

SemanticUnitBuilder::SemanticUnitBuilder(SemanticContext& context)
    : context_(&context), registry_(&context.declarationRegistry()) {
  if (auto existing = context.types()->canonicalTypes_) {
    program_.reset(new SemanticUnit(existing->programId_));
    active().types_ = std::move(existing);
    types_.assign(active().types().size(), RecordState::Complete);
    typeIdDependents_.resize(types_.size());
    for (size_t i = 0; i < types_.size(); ++i) {
      const TypeId id(active().programId_, i + 1);
      const auto& record = active().types().get(id);
      if (record.kind == TypeKind::Nominal) {
        switch (registry_->getSourceKind(record.declaration)) {
          case semantic_analysis::DeclarationKind::Class:
            construction_.classes.emplace(record.declaration, id);
            break;
          case semantic_analysis::DeclarationKind::Interface:
            construction_.interfaces.emplace(record.declaration, id);
            construction_.interfaceTypes.insert(id.index());
            break;
          case semantic_analysis::DeclarationKind::Enum:
            construction_.enums.emplace(record.declaration, id);
            break;
          default:
            break;
        }
      }
      trackPersistentIdDependencies(id);
    }
    for (auto id : registry_->getDeclarationIds()) {
      const auto* callable = dynamic_cast<const CallableDeclarationRecord*>(
          &registry_->getDeclarationRecord(id));
      if (callable && callable->type) {
        construction_.functions.insert(id);
      }
    }
    return;
  }
  context.types()->bindCanonicalTypes(active().types_);
  contractOnly_ = true;
  for (const auto& [id, construction] : context.state().declarations) {
    if (!construction.intrinsicPrototype ||
        construction.intrinsicPrototype->isGeneric()) {
      continue;
    }
    const auto& prototype = *construction.intrinsicPrototype;
    const auto inputs = context.state().getCallableSignature(id);
    auto& record = mutableDeclaration<FunctionDeclarationRecord>(id);
    record.definition = DefinitionKind::Contract;
    record.qualifiedName = inputs.qualifiedName;
    TypeRecord signature;
    signature.kind = TypeKind::Function;
    signature.result = type(inputs.returnType);
    signature.canThrow = inputs.canThrow;
    signature.isCVariadic = inputs.isCVariadic;
    for (size_t i = 0; i < inputs.paramTypes.size(); ++i) {
      const auto parameterId =
          context.declarationRegistry().registerDeclaration(
              semantic_analysis::DeclarationKind::Parameter,
              prototype.getArgs()[i].first, id);
      ParameterDeclarationRecord parameter;
      parameter.name = prototype.getArgs()[i].first;
      parameter.owner = id;
      parameter.type = type(inputs.paramTypes[i]);
      defineDeclaration(parameterId, parameter);
      record.parameters.push_back(parameterId);
      record.lifetimes.parameters.push_back({});
      signature.parameters.push_back(parameter.type);
    }
    record.type = internType(signature);
    record.lifetimes.results.push_back({});
    context.state().pendingCallables.erase(id);
    context.declarationRegistry().setDeclarationState(
        id, semantic_analysis::DeclarationState::Declared);
  }
  contractOnly_ = false;
}

SemanticContext& SemanticUnitBuilder::sourceContext() const {
  if (!context_) {
    support::logAndThrowError(
        "Source construction requires checked analysis facts");
  }
  return *context_;
}

bool SemanticUnitBuilder::setConstructionEnabled(bool enabled) {
  const auto previous = construction_.enabled;
  construction_.enabled = enabled;
  return previous;
}

bool SemanticUnitBuilder::constructionEnabled() const {
  return construction_.enabled;
}

void SemanticUnitBuilder::addImportedRoot(DeclarationId id) {
  construction_.importedRoots.insert(id);
}

program::TypeId SemanticUnitBuilder::type(const sun::types::TypePtr& resolved) {
  program::TypeRecord record;
  if (!resolved) {
    support::logAndThrowError("Missing resolved type in semantic output");
  }
  if (resolved->isInterface()) {
    const auto& selected =
        static_cast<const sun::types::InterfaceType&>(*resolved);
    const auto local = selected.getDeclarationId();
    if (auto found = construction_.interfaces.find(local);
        found != construction_.interfaces.end()) {
      reserveSemanticDeclaration(local);
      ensureImportedDeclaration(local);
      return found->second;
    }
    const auto id = this->reserveType();
    construction_.interfaces.emplace(local, id);
    construction_.interfaceTypes.insert(id.index());
    record.kind = program::TypeKind::Nominal;
    record.name = selected.toDisplayString();
    if (selected.getParent()) {
      record.interfaces.push_back(type(selected.getParent()));
    }
    record.declaration =
        reserveSemanticDeclaration(selected.getDeclarationId());
    for (const auto& method : selected.getMethods()) {
      if (!method.isGeneric()) {
        record.members.push_back(
            reserveSemanticDeclaration(method.declarationId));
      }
    }
    this->complete(id, record);
    ensureImportedDeclaration(local);
    return id;
  }
  if (resolved->isClass()) {
    const auto& selected = static_cast<const sun::types::ClassType&>(*resolved);
    const auto local = selected.getDeclarationId();
    if (auto found = construction_.classes.find(local);
        found != construction_.classes.end()) {
      reserveSemanticDeclaration(local);
      ensureImportedDeclaration(local);
      return found->second;
    }
    const auto id = this->reserveType();
    construction_.classes.emplace(local, id);
    record.kind = program::TypeKind::Nominal;
    record.name = selected.getDisplayName();
    record.declaration = reserveSemanticDeclaration(local);
    record.packed = selected.isPacked();
    if (selected.getAlignment()) {
      record.alignment = selected.getAlignment();
    }
    this->complete(id, record);
    ensureImportedDeclaration(local);
    return id;
  }
  if (resolved->isEnum()) {
    const auto& enumeration =
        static_cast<const sun::types::EnumType&>(*resolved);
    const auto localId = enumeration.getDeclarationId();
    if (auto found = construction_.enums.find(localId);
        found != construction_.enums.end()) {
      reserveSemanticDeclaration(localId);
      ensureImportedDeclaration(localId);
      return found->second;
    }
    const auto id = reserveSemanticDeclaration(localId);
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(localId);
    record.kind = program::TypeKind::Nominal;
    record.name = enumeration.getDisplayName();
    record.declaration = id;
    for (const auto& variant : enumeration.getVariants()) {
      record.members.push_back(
          reserveSemanticDeclaration(variant.declarationId));
    }
    const auto selected = this->internType(record);
    construction_.enums.emplace(localId, selected);
    if (!enumeration.hasPayload()) {
      this->setEnumRepresentation(selected,
                                  type(enumeration.getUnderlyingType()));
    }
    ensureImportedDeclaration(localId);
    return selected;
  }
  if (resolved->isNullPointer()) {
    record.kind = program::TypeKind::NullPointer;
    return this->internType(record);
  }
  if (resolved->isStaticPointer()) {
    record.kind = program::TypeKind::StaticPointer;
    record.element =
        type(static_cast<const sun::types::StaticPointerType&>(*resolved)
                 .getPointeeType());
    return this->internType(record);
  }
  if (resolved->isRawPointer()) {
    record.kind = program::TypeKind::Pointer;
    record.element =
        type(static_cast<const sun::types::RawPointerType&>(*resolved)
                 .getPointeeType());
    return this->internType(record);
  }
  if (resolved->isReference()) {
    const auto& reference =
        static_cast<const sun::types::ReferenceType&>(*resolved);
    record.kind = program::TypeKind::Reference;
    record.element = type(reference.getReferencedType());
    record.isMutable = reference.isMutable();
  } else if (resolved->isArray()) {
    const auto& array = static_cast<const sun::types::ArrayType&>(*resolved);
    record.kind = program::TypeKind::Array;
    record.element = type(array.getElementType());
    record.dimensions.assign(array.getDimensions().begin(),
                             array.getDimensions().end());
  } else if (resolved->isLambda()) {
    const auto& lambda = static_cast<const sun::types::LambdaType&>(*resolved);
    record.kind = program::TypeKind::Lambda;
    record.result = type(lambda.getReturnType());
    for (const auto& parameter : lambda.getParamTypes()) {
      record.parameters.push_back(type(parameter));
    }
    record.canThrow = lambda.canThrow();
    record.requiresUnsafe = lambda.requiresUnsafe();
    record.hasRefEnvironment = lambda.hasRefCaptures();
  } else if (resolved->isFunction()) {
    const auto& function =
        static_cast<const sun::types::FunctionType&>(*resolved);
    record.kind = program::TypeKind::Function;
    record.result = type(function.getReturnType());
    for (const auto& parameter : function.getParamTypes()) {
      record.parameters.push_back(type(parameter));
    }
    record.canThrow = function.canThrow();
    record.requiresUnsafe = function.requiresUnsafe();
  } else if (resolved->isIntegral()) {
    record.kind = program::TypeKind::Integer;
    record.name = resolved->toString();
    record.bitWidth = resolved->numericBitWidth();
    record.isSigned = !resolved->isUnsigned();
  } else if (resolved->isFloatingPoint()) {
    record.kind = program::TypeKind::Float;
    record.name = resolved->toString();
    record.bitWidth = resolved->numericBitWidth();
  } else if (resolved->isChar()) {
    record.kind = program::TypeKind::Char;
    record.name = "char";
  } else if (resolved->isBool()) {
    record.kind = program::TypeKind::Bool;
    record.name = "bool";
  } else if (!resolved->isVoid()) {
    support::logAndThrowError("Unsupported resolved semantic output type");
  }
  return this->internType(record);
}

void SemanticUnitBuilder::completeEnum(const sun::types::TypePtr& resolved) {
  const auto& enumeration = static_cast<const sun::types::EnumType&>(*resolved);
  const auto localId = enumeration.getDeclarationId();
  if (!construction_.completedEnums.insert(localId).second) {
    return;
  }
  const auto selected = type(resolved);
  const auto id = reserveSemanticDeclaration(localId);
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(localId);
  const auto specialization =
      sourceContext().state().specializer.getSpecialization(localId);
  this->setEnumRepresentation(selected, {});
  EnumDeclarationRecord definition;
  definition.name = identity.name;
  definition.type = selected;
  definition.underlyingType = type(enumeration.getUnderlyingType());
  if (!enumeration.hasPayload()) {
    this->setEnumRepresentation(selected, definition.underlyingType);
  }
  definition.owner = identity.owner ? reserveSemanticDeclaration(identity.owner)
                                    : DeclarationId{};
  definition.module = identity.module
                          ? reserveSemanticDeclaration(identity.module)
                          : DeclarationId{};
  definition.bundleHash = identity.bundleHash;
  const auto* syntax = sourceContext().state().getDeclarationSyntax(localId);
  if (specialization) {
    const auto& instance = *specialization;
    syntax = sourceContext().state().getDeclarationSyntax(instance.source);
    Specialization key;
    key.origin = reserveSemanticDeclaration(instance.source);
    key.enclosing = instance.enclosing
                        ? reserveSemanticDeclaration(instance.enclosing)
                        : DeclarationId{};
    for (const auto& argument : instance.arguments) {
      key.arguments.push_back(type(argument));
    }
    definition.specialization = key;
  }
  definition.origins = {origin(*syntax)};
  if (specialization) {
    definition.origins.front().instance = id;
  }
  this->defineDeclaration(id, definition);
  for (const auto& variant : enumeration.getVariants()) {
    VariantDeclarationRecord member;
    member.name = variant.name;
    member.type = selected;
    member.owner = id;
    member.module = definition.module;
    member.origins = definition.origins;
    member.variantTag = variant.value;
    for (const auto& payload : variant.payloadTypes) {
      member.payloadTypes.push_back(type(payload));
    }
    this->defineDeclaration(reserveSemanticDeclaration(variant.declarationId),
                            member);
  }
}

LifetimeUse SemanticUnitBuilder::lifetimeUse(
    const std::string& name, const DeclarationRecord& owner) const {
  LifetimeUse use;
  if (name.empty()) {
    return use;
  }
  if (name == "_") {
    use.kind = LifetimeKind::Anonymous;
    return use;
  }
  if (name == "static") {
    use.kind = LifetimeKind::Static;
    return use;
  }
  if (name == "this") {
    use.kind = LifetimeKind::Receiver;
    return use;
  }
  use.kind = LifetimeKind::Parameter;
  for (auto parameter : owner.getLifetimeParameters()) {
    if (registry_->getDeclarationRecord(parameter).name == name) {
      use.parameter = parameter;
      return use;
    }
  }
  if (owner.owner) {
    const auto& parent = registry_->getDeclarationRecord(owner.owner);
    if (parent.getKind() == DeclarationKind::Class ||
        parent.getKind() == DeclarationKind::Interface) {
      for (auto parameter : parent.getLifetimeParameters()) {
        if (registry_->getDeclarationRecord(parameter).name == name) {
          use.parameter = parameter;
          return use;
        }
      }
    }
  }
  support::logAndThrowError("use of undeclared lifetime '" + name);
}

LifetimeContract SemanticUnitBuilder::lifetimeContract(
    const sun::types::TypePtr& resolved, const DeclarationRecord& owner) const {
  LifetimeContract contract;
  if (resolved->isFunction()) {
    const auto& function =
        static_cast<const sun::types::FunctionType&>(*resolved);
    for (const auto& parameter : function.getParamTypes()) {
      contract.parameters.push_back(lifetimeContract(parameter, owner));
    }
    contract.results.push_back(
        lifetimeContract(function.getReturnType(), owner));
  } else if (resolved->isLambda()) {
    const auto& lambda = static_cast<const sun::types::LambdaType&>(*resolved);
    contract.lifetime = lifetimeUse(lambda.getLifetimeName(), owner);
    for (const auto& parameter : lambda.getParamTypes()) {
      contract.parameters.push_back(lifetimeContract(parameter, owner));
    }
    contract.results.push_back(lifetimeContract(lambda.getReturnType(), owner));
  } else if (resolved->isReference()) {
    const auto& reference =
        static_cast<const sun::types::ReferenceType&>(*resolved);
    contract.lifetime = lifetimeUse(reference.getLifetimeName(), owner);
    for (const auto& name : reference.getClassLifetimeArgs()) {
      contract.arguments.push_back(lifetimeUse(name, owner));
    }
  }
  return contract;
}

program::ConstantEvalResult SemanticUnitBuilder::constantResult(
    const constants::ConstantValue& value) {
  using program::ConstantEvalResultKind;
  program::ConstantEvalResult result;
  result.type = type(value.type);
  if (value.isArray()) {
    result.kind = ConstantEvalResultKind::Array;
    for (const auto& element : value.getElements()) {
      result.elements.push_back(constantResult(element));
    }
  } else if (value.isString()) {
    result.kind = ConstantEvalResultKind::String;
    result.text = value.getString();
  } else if (value.isFloat()) {
    result.kind = ConstantEvalResultKind::Float;
    result.bits = value.getFloat().bitcastToAPInt().getZExtValue();
  } else if (value.isInteger()) {
    result.kind = ConstantEvalResultKind::Integer;
    result.bits = value.getInteger().getZExtValue();
  } else {
    support::logAndThrowError("Unsupported semantic image constant");
  }
  return result;
}

sun::support::SourceLocation SemanticUnitBuilder::source(SyntaxId id) const {
  return active().source(id);
}

void SemanticUnitBuilder::addSourceValue(const SourceValue& value) {
  auto& program = active();
  program.source(value.origin.syntax);
  if (value.type) {
    value.type.checkedIndex(program.programId_, types_.size());
  }
  if (value.target) {
    program.declarations_.getDeclarationPosition(value.target);
  }
  if (value.origin.instance) {
    program.declarations_.getDeclarationPosition(value.origin.instance);
  }
  program.sourceValues_.push_back(value);
}

SyntaxId SemanticUnitBuilder::addSyntax(
    const sun::support::SourceLocation& source) {
  auto& p = active();
  require((!source.filePath || !source.filePath->empty()) &&
              source.offset >= 0 &&
              source.offset <= source.endOffset.value_or(source.offset),
          "Invalid semantic source range");
  p.syntax_.push_back(source);
  return SyntaxId(p.programId_, p.syntax_.size());
}

using builder_detail::markFailed;

std::unique_ptr<SemanticNode> SemanticUnitBuilder::getNode(
    SemanticNodeId id) const {
  return active().tree().node(id).clone();
}

SemanticNodeId SemanticUnitBuilder::reserveNode() {
  auto& p = active();
  p.tree_.records_.emplace_back();
  nodes_.push_back(RecordState::Reserved);
  return SemanticNodeId(p.programId_, p.tree_.records_.size());
}

void SemanticUnitBuilder::complete(SemanticNodeId id,
                                   const SemanticNode& node) {
  auto& p = active();
  auto index = id.checkedIndex(p.programId_, nodes_.size());
  require(nodes_[index] == RecordState::Reserved,
          "Semantic record is not reserved");
  p.tree_.records_[index] = node.clone();
  nodes_[index] = RecordState::Complete;
}

void SemanticUnitBuilder::fail(SemanticNodeId id) {
  markFailed(nodes_, id.checkedIndex(active().programId_, nodes_.size()));
}

RecordState SemanticUnitBuilder::state(SemanticNodeId id) const {
  return nodes_[id.checkedIndex(active().programId_, nodes_.size())];
}

SemanticNodeId SemanticUnitBuilder::add(const SemanticNode& node) {
  auto id = this->reserveNode();
  this->complete(id, node);
  return id;
}

using builder_detail::finish;

TypeId SemanticUnitBuilder::reserveType() {
  auto& p = active();
  p.types_->records_.emplace_back();
  types_.push_back(RecordState::Reserved);
  typeIdDependents_.emplace_back();
  return TypeId(p.programId_, p.types_->records_.size());
}

TypeId SemanticUnitBuilder::internType(const TypeRecord& record) {
  auto& p = active();
  for (size_t i = 0; i < p.types_->records_.size(); ++i) {
    if (types_[i] == RecordState::Complete && p.types_->records_[i] == record) {
      return TypeId(p.programId_, i + 1);
    }
  }
  auto id = reserveType();
  complete(id, record);
  return id;
}

TypeRecord SemanticUnitBuilder::type(TypeId id) const {
  require(state(id) == RecordState::Complete, "Semantic type is incomplete");
  return active().types().get(id);
}

void SemanticUnitBuilder::complete(TypeId id, const TypeRecord& record) {
  auto& p = active();
  auto description = record;
  description.persistentId.reset();
  finish(p.types_->records_, types_,
         id.checkedIndex(p.programId_, types_.size()), description);
  trackPersistentIdDependencies(id);
  resolvePersistentIds({false, id.index() - 1});
}

void SemanticUnitBuilder::fail(TypeId id) {
  markFailed(types_, id.checkedIndex(active().programId_, types_.size()));
}

RecordState SemanticUnitBuilder::state(TypeId id) const {
  return types_[id.checkedIndex(active().programId_, types_.size())];
}

SemanticNodeId SemanticUnitBuilder::buildTypeQuery(TypeId type,
                                                   SourceOrigin origin,
                                                   TypeId queriedType,
                                                   bool alignment) {
  TypeQueryNode node(type, origin, queriedType, alignment);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildTypeTest(TypeId type,
                                                  SourceOrigin origin,
                                                  SemanticNodeId operand,
                                                  bool matches) {
  TypeTestNode node(type, origin, operand, matches);
  return add(node);
}

TypeId SemanticUnitBuilder::arraySlot(TypeId id) {
  auto type = this->type(id);
  if (type.dimensions.size() == 1) {
    return type.element;
  }
  type.dimensions.erase(type.dimensions.begin());
  return this->internType(type);
}

unsigned SemanticUnitBuilder::scalarWidth(TypeId id) const {
  if (const auto representation = enumRepresentation(id)) {
    id = representation;
  }
  const auto type = this->type(id);
  return type.kind == TypeKind::Bool   ? 1
         : type.kind == TypeKind::Char ? 32
                                       : type.bitWidth;
}

void SemanticUnitBuilder::setEnumRepresentation(TypeId id,
                                                TypeId representation) {
  state(id);
  if (representation) {
    state(representation);
    enumRepresentations_.insert_or_assign(id.index(), representation);
  } else {
    enumRepresentations_.erase(id.index());
  }
}

TypeId SemanticUnitBuilder::enumRepresentation(TypeId id) const {
  state(id);
  const auto found = enumRepresentations_.find(id.index());
  return found == enumRepresentations_.end() ? TypeId{} : found->second;
}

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
             p.declarations().getDefinedRecord(scope).getKind() !=
                 DeclarationKind::Class &&
             p.declarations().getDefinedRecord(scope).getKind() !=
                 DeclarationKind::Interface) {
        require(seen.insert(scope.index()).second,
                "Cyclic receiver lifetime scope");
        scope = p.declarations().getDefinedRecord(scope).owner;
      }
      require(bool(scope), "Receiver lifetime requires an enclosing class");
    }
    if (value.parameter) {
      require(p.declarations().getDefinedRecord(value.parameter).getKind() ==
                  DeclarationKind::LifetimeParameter,
              "Lifetime use does not select a lifetime parameter");
      const auto owner =
          p.declarations().getDefinedRecord(value.parameter).owner;
      auto scope = context;
      std::set<size_t> visited;
      while (scope && scope != owner) {
        require(visited.insert(scope.index()).second,
                "Cyclic lifetime declaration scope");
        scope = p.declarations().getDefinedRecord(scope).owner;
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
  } else if (program.declarations()
                 .getDefinedRecord(type.declaration)
                 .getKind() == DeclarationKind::Class) {
    valid = std::all_of(
        nominalMembers(program, type).begin(),
        nominalMembers(program, type).end(), [&](auto member) {
          const auto& field = program.declarations().getDefinedRecord(member);
          return field.getKind() == DeclarationKind::Function ||
                 (field.getKind() == DeclarationKind::Field &&
                  zeroInitializable(program, field.getType(), active));
        });
  } else if (program.declarations()
                 .getDefinedRecord(type.declaration)
                 .getKind() == DeclarationKind::Enum) {
    valid = std::all_of(
        nominalMembers(program, type).begin(),
        nominalMembers(program, type).end(), [&](auto member) {
          const auto& variant =
              program.declarations().getDefinedRecord<VariantDeclarationRecord>(
                  member);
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
      require(p.declarations().getDefinedRecord(type.declaration).getKind() ==
                  DeclarationKind::Enum,
              "Integer value requires an integer or payload-free enum");
      const auto& enumeration =
          p.declarations().getDefinedRecord<EnumDeclarationRecord>(
              type.declaration);
      width = p.types().get(enumeration.underlyingType).bitWidth;
      const auto mask = width == 64 ? UINT64_MAX : (uint64_t(1) << width) - 1;
      bool found = false;
      for (auto member : nominalMembers(p, type)) {
        const auto& memberRecord = p.declarations().getDefinedRecord(member);
        if (memberRecord.getKind() != DeclarationKind::Variant) {
          continue;
        }
        const auto& variant =
            p.declarations().getDefinedRecord<VariantDeclarationRecord>(member);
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
  require(syntax.ParseFromString(declaration.getTemplate()->serializedSyntax),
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

/** Check that a source origin refers to owned syntax and a known instance.
 * @param program Semantic unit containing the referenced records.
 * @param sourceOrigin Source mapping to validate.
 */
void validateSourceOrigin(const SemanticUnit& program,
                          const SourceOrigin& sourceOrigin) {
  program.source(sourceOrigin.syntax);
  if (sourceOrigin.instance) {
    program.declarations().getDefinedRecord(sourceOrigin.instance);
  }
}

/** Check an operand's value category, such as storage for an assignment target.
 * @param program Semantic unit containing the operation.
 * @param nodeId Operand local ID.
 * @param expected Required value category.
 */
void validateValueCategory(const SemanticUnit& program, SemanticNodeId nodeId,
                           ValueCategory expected) {
  require(program.tree().node(nodeId).category == expected,
          "Semantic operand has the wrong value category");
}

/** Check that a body root is a structured block, such as a function body.
 * @param program Semantic unit containing the operation.
 * @param nodeId Body root local ID.
 */
void validateBlockRoot(const SemanticUnit& program, SemanticNodeId nodeId) {
  require(program.tree().node(nodeId).kind() == SemanticNodeKind::Block,
          "Expected a structured semantic block");
}

/** Check a direct call's operands against its selected callable signature.
 * For example, foreign variadic operands must have explicit scalar promotions.
 * @param program Semantic unit containing the call's referenced records.
 * @param callee Selected callable declaration local ID.
 * @param signature Resolved callable type local ID.
 * @param arguments Operands in call evaluation order.
 */
void validateCallArguments(const SemanticUnit& program, DeclarationId callee,
                           TypeId signature,
                           const std::vector<SemanticNodeId>& arguments) {
  const auto& declaration = program.declarations().getDefinedRecord(callee);
  require(callable(declaration.getKind()), "Selected callee is not callable");
  require(declaration.getType() == signature,
          "Call signature does not match selected callee");
  const auto& type = program.types().get(signature);
  require((type.kind == TypeKind::Function || type.kind == TypeKind::Lambda) &&
              (type.isCVariadic
                   ? declaration.definition == DefinitionKind::Foreign &&
                         arguments.size() >= type.getCallOperandCount()
                   : type.getCallOperandCount() == arguments.size()),
          "Call arguments do not match resolved signature");
  for (size_t argumentIndex = 0; argumentIndex < arguments.size();
       ++argumentIndex) {
    validateValueCategory(program, arguments[argumentIndex],
                          ValueCategory::Value);
    if (argumentIndex < type.getCallOperandCount()) {
      require(program.tree().node(arguments[argumentIndex]).type ==
                  type.getCallOperandType(argumentIndex),
              "Call argument requires an explicit conversion");
    } else {
      const auto& argument = program.types().get(
          program.tree().node(arguments[argumentIndex]).type);
      require(
          (argument.kind == TypeKind::Integer && argument.bitWidth >= 32) ||
              (argument.kind == TypeKind::Float && argument.bitWidth == 64) ||
              argument.kind == TypeKind::Pointer ||
              argument.kind == TypeKind::NullPointer ||
              argument.kind == TypeKind::Char,
          "Foreign variadic argument requires an explicit scalar promotion");
    }
  }
}

/** Require one constant representation and a value result.
 * For example, an evaluated constant cannot also retain a literal spelling.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateConstantNode(const SemanticUnit& program,
                          const ConstantNode& operation) {
  require(
      operation.constantEvalResult.has_value() != !operation.spelling.empty(),
      "Constant must have exactly one spelling or evaluated value");
  if (operation.constantEvalResult) {
    validateConstantEvalResult(program, *operation.constantEvalResult,
                               operation.type);
  }
  require(operation.category == ValueCategory::Value,
          "Constant is not a value");
}

/** Check that storage selects a declaration with the same type.
 * For example, a parameter reference must retain its declared storage type.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateStorageNode(const SemanticUnit& program,
                         const StorageNode& operation) {
  const auto& declarationRecord =
      program.declarations().getDefinedRecord(operation.declaration);
  require(declarationRecord.getKind() == DeclarationKind::Variable ||
              declarationRecord.getKind() == DeclarationKind::Reference ||
              declarationRecord.getKind() == DeclarationKind::Parameter ||
              declarationRecord.getKind() == DeclarationKind::Binding,
          "Storage reference does not select storage");
  require(operation.category == ValueCategory::Storage &&
              operation.type == declarationRecord.getType(),
          "Storage type or category mismatch");
}

/** Check that temporary storage retains its input value type.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateMaterializeNode(const SemanticUnit& program,
                             const MaterializeNode& operation) {
  validateValueCategory(program, operation.value, ValueCategory::Value);
  require(operation.category == ValueCategory::Storage &&
              program.tree().node(operation.value).type == operation.type,
          "Temporary storage must retain its value type");
}

/** Check that a reference supplies storage of its referent type.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateDereferenceNode(const SemanticUnit& program,
                             const DereferenceNode& operation) {
  validateValueCategory(program, operation.reference, ValueCategory::Value);
  const auto& reference =
      program.types().get(program.tree().node(operation.reference).type);
  require(operation.category == ValueCategory::Storage &&
              reference.kind == TypeKind::Reference &&
              reference.element == operation.type,
          "Dereference requires a reference to the selected storage type");
}

/** Check that loading storage produces a value of the same type.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateLoadNode(const SemanticUnit& program, const LoadNode& operation) {
  validateValueCategory(program, operation.storage, ValueCategory::Storage);
  require(operation.category == ValueCategory::Value &&
              operation.type == program.tree().node(operation.storage).type,
          "Load type or category mismatch");
}

/** Check field ownership, membership, and projected storage type.
 * For example, a field from another class cannot be projected from this base.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateFieldNode(const SemanticUnit& program,
                       const FieldNode& operation) {
  validateValueCategory(program, operation.base, ValueCategory::Storage);
  const auto& field = program.declarations().getDefinedRecord(operation.field);
  const auto& base =
      program.types().get(program.tree().node(operation.base).type);
  require(field.getKind() == DeclarationKind::Field &&
              field.owner == base.declaration &&
              std::find(nominalMembers(program, base).begin(),
                        nominalMembers(program, base).end(),
                        operation.field) != nominalMembers(program, base).end(),
          ("Selected field is not a member of its base: " + field.name +
           " on " + base.name + " (declared by " +
           program.declarations().getDefinedRecord(field.owner).name +
           ", owner " + std::to_string(field.owner.index()) + ", base " +
           std::to_string(base.declaration.index()) + ", members " +
           std::to_string(nominalMembers(program, base).size()) + ")")
              .c_str());
  require(operation.category == ValueCategory::Storage &&
              operation.type == field.getType(),
          "Field projection type or category mismatch");
}

/** Check array coordinates and the projected element storage.
 * For example, a multidimensional view accepts additional integer coordinates.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateIndexNode(const SemanticUnit& program,
                       const IndexNode& operation) {
  const auto& base = program.tree().node(operation.base);
  require(base.category == ValueCategory::Storage ||
              (base.category == ValueCategory::Value &&
               program.types().get(base.type).kind == TypeKind::Array),
          "Index requires storage or an evaluated array value");
  validateValueCategory(program, operation.index, ValueCategory::Value);
  require(program.types().get(program.tree().node(operation.index).type).kind ==
              TypeKind::Integer,
          "Index is not an integer");
  require(operation.additionalIndices.empty() ||
              (program.types().get(base.type).kind == TypeKind::Array &&
               program.types().get(base.type).dimensions.empty()),
          "Only an array view retains multiple runtime coordinates");
  for (auto index : operation.additionalIndices) {
    validateValueCategory(program, index, ValueCategory::Value);
    require(program.types().get(program.tree().node(index).type).kind ==
                TypeKind::Integer,
            "View index is not an integer");
  }
  require(
      operation.category == ValueCategory::Storage &&
          (program.types().get(program.tree().node(operation.base).type).kind ==
                   TypeKind::Array
               ? arraySlotType(program,
                               program.types().get(
                                   program.tree().node(operation.base).type),
                               operation.type)
               : operation.type ==
                     program.types()
                         .get(program.tree().node(operation.base).type)
                         .element),
      "Index projection type or category mismatch");
}

/** Check array queries and their index representation.
 * For example, a requested dimension uses the same i64 representation as the
 * result.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateArrayQueryNode(const SemanticUnit& program,
                            const ArrayQueryNode& operation) {
  validateValueCategory(program, operation.array, ValueCategory::Value);
  require(program.types().get(program.tree().node(operation.array).type).kind ==
                  TypeKind::Array &&
              operation.category == ValueCategory::Value &&
              program.types().get(operation.type).kind == TypeKind::Integer &&
              program.types().get(operation.type).bitWidth == 64,
          "Array query requires an array and an i64 result");
  if (operation.dimension) {
    validateValueCategory(program, operation.dimension, ValueCategory::Value);
    require(program.tree().node(operation.dimension).type == operation.type,
            "Array dimension must use the selected index representation");
  }
}

/** Check assignment storage, value conversion, and result aliasing.
 * For example, a value assignment may return its stored value before
 * conversion.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateAssignNode(const SemanticUnit& program,
                        const AssignNode& operation) {
  validateValueCategory(program, operation.storage, ValueCategory::Storage);
  validateValueCategory(program, operation.value, ValueCategory::Value);
  require(program.tree().node(operation.storage).type ==
              program.tree().node(operation.value).type,
          "Assignment requires an explicit conversion");
  if (operation.resultValue) {
    validateValueCategory(program, operation.resultValue, ValueCategory::Value);
    require(
        operation.category == ValueCategory::Value &&
            operation.type == program.tree().node(operation.resultValue).type,
        "Assignment result type or category mismatch");
    auto operand = operation.value;
    std::set<size_t> seen;
    while (operand != operation.resultValue &&
           seen.insert(operand.index()).second) {
      const auto* conversion =
          dynamic_cast<const ConvertNode*>(&program.tree().node(operand));
      if (!conversion) {
        break;
      }
      operand = conversion->value;
    }
    require(operand == operation.resultValue,
            "Assignment result must alias its value before conversion");
  } else {
    require(operation.category == ValueCategory::Statement,
            "A value assignment requires a selected result");
  }
}

/** Check raw memory operands and store or destruction results.
 * For example, a destruction operation cannot also supply a value to store.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateRawMemoryNode(const SemanticUnit& program,
                           const RawMemoryNode& operation) {
  program.types().get(operation.elementType);
  validateValueCategory(program, operation.pointer, ValueCategory::Value);
  validateValueCategory(program, operation.index, ValueCategory::Value);
  const auto& index =
      program.types().get(program.tree().node(operation.index).type);
  require(
      program.types().get(program.tree().node(operation.pointer).type).kind ==
              TypeKind::Pointer &&
          index.kind == TypeKind::Integer && index.bitWidth == 64 &&
          index.isSigned,
      "Raw memory access requires a raw pointer and a signed element "
      "offset");
  require(!operation.destroysValue || !operation.storedValue,
          "Raw destruction cannot also store a value");
  if (operation.destroysValue) {
    require(operation.category == ValueCategory::Statement &&
                program.types().get(operation.type).kind == TypeKind::Void,
            "Raw destruction requires a void statement result");
  } else if (operation.storedValue) {
    validateValueCategory(program, operation.storedValue, ValueCategory::Value);
    require(operation.category == ValueCategory::Statement &&
                program.types().get(operation.type).kind == TypeKind::Void &&
                program.tree().node(operation.storedValue).type ==
                    operation.elementType,
            "Raw store requires its selected element value and void result");
  } else {
    require(operation.category == ValueCategory::Value &&
                operation.type == operation.elementType,
            "Raw load must produce its selected element type");
  }
}

/** Check static pointer accessors against their input element type.
 * For example, a length accessor produces a signed i64 result.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateStaticPointerQueryNode(const SemanticUnit& program,
                                    const StaticPointerQueryNode& operation) {
  validateValueCategory(program, operation.pointer, ValueCategory::Value);
  const auto& input =
      program.types().get(program.tree().node(operation.pointer).type);
  const auto& output = program.types().get(operation.type);
  require(input.kind == TypeKind::StaticPointer &&
              operation.category == ValueCategory::Value,
          "Static pointer accessor requires a static pointer value");
  require(operation.raw ? output.kind == TypeKind::Pointer &&
                              output.element == input.element
                        : output.kind == TypeKind::Integer &&
                              output.bitWidth == 64 && output.isSigned,
          "Static pointer accessor has the wrong result type");
}

/** Check the operand and result contract of each compiler intrinsic.
 * For example, atomic loads require a pointer to the selected integer
 * representation.
 * @param program Semantic unit containing referenced types and declarations.
 * @param intrinsic Intrinsic node whose resolved contract is being checked.
 * @param nodeId Local ID used to check module assertion ownership.
 */
void validateIntrinsicNode(const SemanticUnit& program,
                           const IntrinsicNode& intrinsic,
                           SemanticNodeId nodeId) {
  using sun::intrinsics::Intrinsic;
  if (intrinsic.operation == Intrinsic::AssertCLayout ||
      intrinsic.operation == Intrinsic::AssertCTarget) {
    require(intrinsic.category == ValueCategory::Statement &&
                program.types().get(intrinsic.type).kind == TypeKind::Void,
            "Target assertion requires a void statement");
    require(std::find(program.targetAssertions().begin(),
                      program.targetAssertions().end(),
                      nodeId) != program.targetAssertions().end(),
            "Target assertion must be a module root");
    size_t expected = 1;
    if (intrinsic.operation == Intrinsic::AssertCLayout) {
      require(bool(intrinsic.typeArgument) &&
                  isClassValue(program, intrinsic.typeArgument),
              "C layout assertion requires a concrete class");
      expected = 2;
      for (auto member : nominalMembers(
               program, program.types().get(intrinsic.typeArgument))) {
        if (program.declarations().getDefinedRecord(member).getKind() ==
            DeclarationKind::Field) {
          ++expected;
        }
      }
    }
    require(intrinsic.operands.size() == expected,
            "Target assertion has the wrong operand count");
    for (auto operand : intrinsic.operands) {
      const auto* literal =
          dynamic_cast<const ConstantNode*>(&program.tree().node(operand));
      require(literal && literal->constantEvalResult &&
                  literal->category == ValueCategory::Value &&
                  literal->constantEvalResult->kind ==
                      (intrinsic.operation == Intrinsic::AssertCTarget
                           ? ConstantEvalResultKind::String
                           : ConstantEvalResultKind::Integer),
              "Target assertion requires exact literal operands");
    }
    return;
  }
  if (intrinsic.operation == Intrinsic::EnumFromInt) {
    require(bool(intrinsic.typeArgument) && intrinsic.operands.size() == 1,
            "Enum decoding requires a target and one integer operand");
    const auto operand = intrinsic.operands.front();
    validateValueCategory(program, operand, ValueCategory::Value);
    require(program.types().get(program.tree().node(operand).type).kind ==
                TypeKind::Integer,
            "Enum decoding requires an integer operand");
    const auto& target = program.types().get(intrinsic.typeArgument);
    const auto& result = program.types().get(intrinsic.type);
    require(target.kind == TypeKind::Nominal && target.declaration &&
                program.declarations()
                        .getDefinedRecord(target.declaration)
                        .getKind() == DeclarationKind::Enum &&
                !hasEnumPayload(program, intrinsic.typeArgument),
            "Enum decoding requires a payload-free target enum");
    require(result.kind == TypeKind::Nominal && result.declaration &&
                program.declarations()
                        .getDefinedRecord(result.declaration)
                        .getKind() == DeclarationKind::Enum &&
                intrinsic.category == ValueCategory::Value,
            "Enum decoding requires an enum result");
    require(bool(intrinsic.successVariant) && bool(intrinsic.failureVariant),
            "Enum decoding requires resolved result variants");
    const auto& some =
        program.declarations().getDefinedRecord<VariantDeclarationRecord>(
            intrinsic.successVariant);
    const auto& none =
        program.declarations().getDefinedRecord<VariantDeclarationRecord>(
            intrinsic.failureVariant);
    require(
        some.owner == result.declaration && none.owner == result.declaration &&
            some.payloadTypes == std::vector<TypeId>{intrinsic.typeArgument} &&
            none.payloadTypes.empty(),
        "Enum decoding result variants have incompatible payloads");
    return;
  }
  if (intrinsic.operation == Intrinsic::CreateInterface) {
    require(isInterfaceValue(program, intrinsic.type) &&
                intrinsic.typeArgument == intrinsic.type &&
                intrinsic.operands.size() == 3,
            "Interface ownership requires its contract, allocation, "
            "object and cleanup");
    for (auto operand : intrinsic.operands) {
      validateValueCategory(program, operand, ValueCategory::Value);
    }
    const auto& owner =
        program.types().get(program.tree().node(intrinsic.operands[0]).type);
    const auto& object =
        program.types().get(program.tree().node(intrinsic.operands[1]).type);
    const auto& cleanup =
        program.types().get(program.tree().node(intrinsic.operands[2]).type);
    require(owner.kind == TypeKind::Pointer &&
                object.kind == TypeKind::Pointer &&
                isClassValue(program, object.element) &&
                implementsInterface(program, object.element, intrinsic.type),
            "Interface ownership requires a concrete implementing object");
    require(cleanup.kind == TypeKind::Function && !cleanup.canThrow &&
                !cleanup.requiresUnsafe &&
                program.types().get(cleanup.result).kind == TypeKind::Void &&
                cleanup.parameters.size() == 1 &&
                cleanup.parameters.front() ==
                    program.tree().node(intrinsic.operands[0]).type,
            "Interface ownership requires matching nonthrowing cleanup");
    return;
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
      validateValueCategory(program, operand, ValueCategory::Value);
    }
    const auto& contextPointer = program.types().get(
        spawn ? intrinsic.type
              : program.tree().node(intrinsic.operands.front()).type);
    require(contextPointer.kind == TypeKind::Pointer,
            "Thread context requires a raw pointer");
    const auto& context = program.types().get(contextPointer.element);
    require(context.kind == TypeKind::Nominal &&
                program.declarations()
                        .getDefinedRecord(context.declaration)
                        .getKind() == DeclarationKind::Class &&
                nominalMembers(program, context).size() == 5,
            "Thread context requires its five declared fields");
    for (size_t index = 0; index < nominalMembers(program, context).size();
         ++index) {
      const auto& member = program.declarations().getDefinedRecord(
          nominalMembers(program, context)[index]);
      const auto& field = program.types().get(member.getType());
      require(member.getKind() == DeclarationKind::Field &&
                  (index == 3 ? field.kind == TypeKind::Integer &&
                                    field.bitWidth == 64 && field.isSigned
                              : field.kind == TypeKind::Pointer),
              "Thread context field has an invalid representation");
    }
    if (spawn) {
      const auto& signature = program.types().get(intrinsic.typeArgument);
      require(
          (signature.kind == TypeKind::Function ||
           signature.kind == TypeKind::Lambda) &&
              !signature.canThrow && !signature.requiresUnsafe &&
              intrinsic.operands.size() == signature.parameters.size() + 1 &&
              program.tree().node(intrinsic.operands.front()).type ==
                  intrinsic.typeArgument,
          "Spawn requires a safe nonthrowing callable with matching "
          "arguments");
      for (size_t index = 0; index < signature.parameters.size(); ++index) {
        require(program.tree().node(intrinsic.operands[index + 1]).type ==
                    signature.parameters[index],
                "Spawn argument does not match the selected parameter");
      }
    } else {
      require(intrinsic.operation == Intrinsic::ThreadJoin
                  ? intrinsic.type == intrinsic.typeArgument
                  : program.types().get(intrinsic.type).kind == TypeKind::Void,
              "Thread join has an invalid result type");
    }
    return;
  }
  if (sun::intrinsics::isExceptionIntrinsic(intrinsic.operation)) {
    const bool frames = intrinsic.operation == Intrinsic::ExceptionTraceFrames;
    const bool status = intrinsic.operation == Intrinsic::ExceptionTraceStatus;
    require(intrinsic.operands.size() == (frames || status ? 1 : 0),
            "Exception operation has an invalid operand count");
    const auto& result = program.types().get(intrinsic.type);
    if (frames || status) {
      require(intrinsic.exceptionBinding &&
                  program.declarations()
                          .getDefinedRecord(intrinsic.exceptionBinding)
                          .getKind() == DeclarationKind::Binding,
              "Exception trace requires a selected catch binding");
      validateValueCategory(program, intrinsic.operands.front(),
                            ValueCategory::Value);
      const auto& input = program.types().get(
          program.tree().node(intrinsic.operands.front()).type);
      require(
          input.kind == TypeKind::Reference &&
              input.element == program.declarations()
                                   .getDefinedRecord(intrinsic.exceptionBinding)
                                   .getType(),
          "Exception trace operand must borrow its selected binding");
      require(intrinsic.category == ValueCategory::Value,
              "Trace extraction must produce a value");
      if (frames) {
        require(result.kind == TypeKind::Reference && !result.isMutable,
                "Exception frames require a shared array view");
        const auto& array = program.types().get(result.element);
        require(array.kind == TypeKind::Array && array.dimensions.empty(),
                "Exception frames require an unsized array");
        const auto& element = program.types().get(array.element);
        require(element.kind == TypeKind::Integer && element.bitWidth == 64 &&
                    !element.isSigned,
                "Exception frames require u64 addresses");
      } else {
        require(result.kind == TypeKind::Integer && result.bitWidth == 32 &&
                    !result.isSigned,
                "Exception trace status requires u32");
      }
    } else {
      require(!intrinsic.exceptionBinding &&
                  intrinsic.category == ValueCategory::Statement &&
                  result.kind == TypeKind::Void,
              "Exception reporting has no value or selected binding");
    }
    return;
  }
  if (auto signature =
          sun::intrinsics::fixedIntrinsicSignature(intrinsic.operation)) {
    /** Check one selected native helper representation before emission.
     */
    auto matches = [&](TypeId type,
                       sun::intrinsics::IntrinsicValueKind expected) {
      using sun::intrinsics::IntrinsicValueKind;
      const auto& value = program.types().get(type);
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
      const auto& element = program.types().get(value.element);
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
        intrinsic.category ==
                (signature->result == sun::intrinsics::IntrinsicValueKind::Void
                     ? ValueCategory::Statement
                     : ValueCategory::Value) &&
            matches(intrinsic.type, signature->result),
        "Fixed intrinsic has an invalid result representation");
    require(intrinsic.operands.size() == signature->parameters.size(),
            "Fixed intrinsic has an invalid operand count");
    for (size_t index = 0; index < intrinsic.operands.size(); ++index) {
      validateValueCategory(program, intrinsic.operands[index],
                            ValueCategory::Value);
      require(matches(program.tree().node(intrinsic.operands[index]).type,
                      signature->parameters[index]),
              "Fixed intrinsic has an invalid operand representation");
    }
    if (intrinsic.operation == Intrinsic::TargetIs) {
      const auto* literal = dynamic_cast<const ConstantNode*>(
          &program.tree().node(intrinsic.operands[0]));
      require(literal && literal->constantEvalResult &&
                  literal->constantEvalResult->kind ==
                      ConstantEvalResultKind::String &&
                  sun::intrinsics::isTargetPredicate(
                      literal->constantEvalResult->text),
              "Target predicate requires a recognized literal target name");
    }
    return;
  }
  if (auto atomic = sun::intrinsics::atomicIntrinsic(intrinsic.operation)) {
    using sun::intrinsics::AtomicOperation;
    const auto atomicOperation = atomic->operation;
    const bool fence = atomicOperation == AtomicOperation::AcquireFence ||
                       atomicOperation == AtomicOperation::ReleaseFence;
    const bool returnsValue =
        atomicOperation == AtomicOperation::Load ||
        atomicOperation == AtomicOperation::CompareExchange ||
        atomicOperation == AtomicOperation::Add ||
        atomicOperation == AtomicOperation::Subtract;
    const size_t count = fence ? 0
                         : atomicOperation == AtomicOperation::CompareExchange
                             ? 3
                         : atomicOperation == AtomicOperation::Load ||
                                 atomicOperation == AtomicOperation::Wake
                             ? 1
                             : 2;
    require(intrinsic.operands.size() == count,
            "Atomic intrinsic has an invalid operand count");
    for (size_t index = 0; index < count; ++index) {
      validateValueCategory(program, intrinsic.operands[index],
                            ValueCategory::Value);
      auto type = program.tree().node(intrinsic.operands[index]).type;
      if (index == 0) {
        const auto& pointer = program.types().get(type);
        require(pointer.kind == TypeKind::Pointer,
                "Atomic intrinsic requires a raw pointer");
        type = pointer.element;
      }
      const auto& integer = program.types().get(type);
      require(integer.kind == TypeKind::Integer &&
                  integer.bitWidth == atomic->bitWidth &&
                  integer.isSigned == atomic->signedValues,
              "Atomic intrinsic has an invalid integer representation");
    }
    const auto& output = program.types().get(intrinsic.type);
    require(returnsValue ? intrinsic.category == ValueCategory::Value &&
                               output.kind == TypeKind::Integer &&
                               output.bitWidth == atomic->bitWidth &&
                               output.isSigned == atomic->signedValues
                         : intrinsic.category == ValueCategory::Statement &&
                               output.kind == TypeKind::Void,
            "Atomic intrinsic has an invalid result representation");
    return;
  }
  if (sun::intrinsics::isPrintIntrinsic(intrinsic.operation)) {
    require(intrinsic.category == ValueCategory::Statement &&
                program.types().get(intrinsic.type).kind == TypeKind::Void,
            "Print intrinsic must have a void result");
    const size_t count = intrinsic.operation == Intrinsic::PrintNewline ? 0
                         : intrinsic.operation == Intrinsic::PrintBytes ? 2
                                                                        : 1;
    require(intrinsic.operands.size() == count,
            "Print intrinsic has an invalid operand count");
    for (auto operand : intrinsic.operands) {
      validateValueCategory(program, operand, ValueCategory::Value);
    }
    if (count) {
      const auto& input =
          program.types().get(program.tree().node(intrinsic.operands[0]).type);
      if (intrinsic.operation == Intrinsic::PrintlnStr ||
          intrinsic.operation == Intrinsic::PrintBytes) {
        require(input.kind == TypeKind::Pointer ||
                    (intrinsic.operation == Intrinsic::PrintlnStr &&
                     input.kind == TypeKind::StaticPointer),
                "Print intrinsic requires a byte pointer");
        const auto& element = program.types().get(input.element);
        require(element.kind == TypeKind::Integer && element.bitWidth == 8,
                "Print intrinsic requires a byte pointer");
        if (count == 2) {
          const auto& length = program.types().get(
              program.tree().node(intrinsic.operands[1]).type);
          require(length.kind == TypeKind::Integer && length.bitWidth == 64 &&
                      length.isSigned,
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
        require(
            input.kind == TypeKind::Integer && input.bitWidth == width &&
                input.isSigned == (intrinsic.operation != Intrinsic::PrintU64),
            "Integer output has the wrong width or signedness");
      }
    }
    return;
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
        parameters = {TypeKind::Pointer, TypeKind::Pointer, TypeKind::Integer};
        break;
      case Intrinsic::Memset:
      case Intrinsic::StoreI64:
        parameters = {TypeKind::Pointer, TypeKind::Integer, TypeKind::Integer};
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
      validateValueCategory(program, intrinsic.operands[index],
                            ValueCategory::Value);
      const auto& parameter = program.types().get(
          program.tree().node(intrinsic.operands[index]).type);
      require(parameter.kind == parameters[index],
              "Memory intrinsic has an invalid operand type");
      if (parameter.kind == TypeKind::Integer) {
        const unsigned width =
            intrinsic.operation == Intrinsic::Memset && index == 1 ? 32 : 64;
        require(parameter.isSigned && parameter.bitWidth == width,
                "Memory intrinsic integer operand has the wrong width or "
                "signedness");
      }
    }
    const auto& output = program.types().get(intrinsic.type);
    require(output.kind == result &&
                intrinsic.category == (result == TypeKind::Void
                                           ? ValueCategory::Statement
                                           : ValueCategory::Value),
            "Memory intrinsic has an invalid result type or category");
    if (result == TypeKind::Integer) {
      require(output.bitWidth == 64 && output.isSigned,
              "Memory intrinsic must return i64");
    }
    return;
  }
  require(sun::intrinsics::isBitIntrinsic(intrinsic.operation),
          "Unsupported resolved compiler operation");
  const unsigned width = intrinsic.operation == Intrinsic::BswapU16   ? 16
                         : intrinsic.operation == Intrinsic::BswapU32 ? 32
                                                                      : 64;
  const auto& result = program.types().get(intrinsic.type);
  require(intrinsic.category == ValueCategory::Value &&
              result.kind == TypeKind::Integer && !result.isSigned &&
              result.bitWidth == width,
          "Bit intrinsic must produce its selected unsigned integer type");
  require(intrinsic.operands.size() ==
              (intrinsic.operation == Intrinsic::MulHiU64 ? 2 : 1),
          "Bit intrinsic has an invalid operand count");
  for (auto operand : intrinsic.operands) {
    validateValueCategory(program, operand, ValueCategory::Value);
    require(program.tree().node(operand).type == intrinsic.type,
            "Bit intrinsic operands must match its selected unsigned "
            "result type");
  }
}

/** Check that a type test has a valid tested type and boolean result.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateTypeTestNode(const SemanticUnit& program,
                          const TypeTestNode& operation) {
  program.tree().node(operation.operand);
  require(operation.category == ValueCategory::Value &&
              program.types().get(operation.type).kind == TypeKind::Bool,
          "Type tests must produce a Boolean value");
}

/** Check the storage type and result of a type query.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateTypeQueryNode(const SemanticUnit& program,
                           const TypeQueryNode& operation) {
  const auto& result = program.types().get(operation.type);
  require(operation.category == ValueCategory::Value &&
              result.kind == TypeKind::Integer && result.bitWidth == 64 &&
              result.isSigned,
          "Type storage query must return i64");
  require(program.types().get(operation.queriedType).kind != TypeKind::Void,
          "Type storage query requires a storage type");
}

/** Check operand compatibility and the selected comparison predicate.
 * For example, a floating predicate requires floating operands.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateCompareNode(const SemanticUnit& program,
                         const CompareNode& operation) {
  validateValueCategory(program, operation.left, ValueCategory::Value);
  validateValueCategory(program, operation.right, ValueCategory::Value);
  const auto operand = program.tree().node(operation.left).type;
  const auto kind = program.types().get(operand).kind;
  require(
      operation.category == ValueCategory::Value &&
          program.types().get(operation.type).kind == TypeKind::Bool &&
          (kind == TypeKind::Integer || kind == TypeKind::Bool ||
           kind == TypeKind::Char || kind == TypeKind::Float ||
           kind == TypeKind::Pointer || kind == TypeKind::NullPointer ||
           (kind == TypeKind::Nominal &&
            program.declarations()
                    .getDefinedRecord(program.types().get(operand).declaration)
                    .getKind() == DeclarationKind::Enum)) &&
          program.tree().node(operation.right).type == operand,
      "Comparison requires matching scalar operands and a boolean "
      "result");
  switch (operation.operation) {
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
}

/** Check operand types and arity for floating arithmetic.
 * For example, unary negation cannot carry a second operand.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateFloatingNode(const SemanticUnit& program,
                          const FloatingNode& operation) {
  validateValueCategory(program, operation.left, ValueCategory::Value);
  require(operation.category == ValueCategory::Value &&
              program.types().get(operation.type).kind == TypeKind::Float &&
              program.tree().node(operation.left).type == operation.type,
          "Floating operation requires matching float values");
  switch (operation.operation) {
    case FloatingOperation::Negate:
      require(!operation.right, "Floating negation requires one operand");
      break;
    case FloatingOperation::Add:
    case FloatingOperation::Subtract:
    case FloatingOperation::Multiply:
    case FloatingOperation::Divide:
      validateValueCategory(program, operation.right, ValueCategory::Value);
      require(program.tree().node(operation.right).type == operation.type,
              "Floating operation requires matching float values");
      break;
    default:
      require(false, "Unknown floating operation");
  }
}

/** Check integer operands, result width, and selected signedness.
 * For example, a shift must retain the selected integer representation.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateIntegerBinaryNode(const SemanticUnit& program,
                               const IntegerBinaryNode& operation) {
  validateValueCategory(program, operation.left, ValueCategory::Value);
  validateValueCategory(program, operation.right, ValueCategory::Value);
  require(operation.category == ValueCategory::Value &&
              (program.types().get(operation.type).kind == TypeKind::Integer ||
               program.types().get(operation.type).kind == TypeKind::Bool) &&
              program.tree().node(operation.left).type == operation.type &&
              program.tree().node(operation.right).type == operation.type,
          "Integer operation requires matching integer values");
  switch (operation.operation) {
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
}

/** Check the representation and lifetime contract of a conversion.
 * For example, borrowing preserves the referent type and selected mutability.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateConvertNode(const SemanticUnit& program,
                         const ConvertNode& operation) {
  require(
      !operation.retainPointerLifetime ||
          (operation.conversionKind == ConversionKind::RawPointerAsReference &&
           program.tree().node(operation.value).kind() ==
               SemanticNodeKind::Load),
      "Only a loaded raw pointer can supply a reference lifetime");
  require(!operation.method ||
              operation.conversionKind == ConversionKind::MethodResultView,
          "Only a method result view selects a method contract");
  if (operation.conversionKind == ConversionKind::UpcastInterface) {
    require(isInterfaceValue(program, operation.type) &&
                isInterfaceValue(program,
                                 program.tree().node(operation.value).type) &&
                implementsInterface(program,
                                    program.tree().node(operation.value).type,
                                    operation.type),
            "Interface owner upcast requires a declared ancestor");
    validateValueCategory(program, operation.value, ValueCategory::Value);
    require(operation.category == ValueCategory::Value,
            "Interface owner upcast requires a value");
    return;
  }
  if (operation.conversionKind == ConversionKind::PassValue &&
      program.types().get(operation.type).kind == TypeKind::Lambda) {
    const auto& source =
        program.types().get(program.tree().node(operation.value).type);
    const auto& target = program.types().get(operation.type);
    require(source.kind == TypeKind::Lambda && source.result == target.result &&
                source.parameters == target.parameters &&
                source.canThrow == target.canThrow &&
                source.requiresUnsafe == target.requiresUnsafe &&
                (!source.hasRefEnvironment || target.hasRefEnvironment),
            "Lambda value conversion must preserve its signature and "
            "environment restrictions");
    validateValueCategory(program, operation.value, ValueCategory::Value);
    require(operation.category == ValueCategory::Value,
            "Lambda conversion requires a value");
    return;
  }
  if (operation.conversionKind == ConversionKind::MethodResultView) {
    validateValueCategory(program, operation.value, ValueCategory::Value);
    const auto& method =
        program.declarations().getDefinedRecord<FunctionDeclarationRecord>(
            operation.method);
    const auto& signature = program.types().get(method.type);
    require(bool(signature.receiver),
            "Const method result view requires its receiver parameter");
    const auto& receiver = program.types().get(signature.receiver);
    require(
        receiver.kind == TypeKind::Reference && !receiver.isMutable &&
            program.types().get(receiver.element).kind == TypeKind::Nominal &&
            program.types().get(receiver.element).declaration == method.owner,
        "Const method result view requires its declared immutable "
        "receiver");
    require(
        method.isConstMethod && method.owner &&
            (program.declarations().getDefinedRecord(method.owner).getKind() ==
                 DeclarationKind::Class ||
             program.declarations().getDefinedRecord(method.owner).getKind() ==
                 DeclarationKind::Interface) &&
            operation.category == ValueCategory::Value &&
            !operation.integerConversion && !operation.floatingConversion &&
            (isReadOnlyView(program, program.tree().node(operation.value).type,
                            operation.type) ||
             isReadOnlyView(program, operation.type,
                            program.tree().node(operation.value).type)),
        "Method result view must preserve its const method "
        "representation");
    return;
  }
  if (operation.conversionKind == ConversionKind::DereferenceRawPointer) {
    validateValueCategory(program, operation.value, ValueCategory::Value);
    const auto& input =
        program.types().get(program.tree().node(operation.value).type);
    require(operation.category == ValueCategory::Value &&
                input.kind == TypeKind::Pointer &&
                input.element == operation.type &&
                !operation.integerConversion && !operation.floatingConversion,
            "Raw pointer argument read must preserve its selected "
            "pointee type");
    return;
  }
  if (operation.conversionKind == ConversionKind::AddressOf ||
      operation.conversionKind == ConversionKind::RawPointerAsReference) {
    const auto& output = program.types().get(operation.type);
    const auto& input =
        program.types().get(program.tree().node(operation.value).type);
    const bool address = operation.conversionKind == ConversionKind::AddressOf;
    validateValueCategory(
        program, operation.value,
        address ? ValueCategory::Storage : ValueCategory::Value);
    require(operation.category == ValueCategory::Value &&
                !operation.integerConversion && !operation.floatingConversion &&
                (address ? output.kind == TypeKind::Pointer &&
                               output.element ==
                                   program.tree().node(operation.value).type
                         : input.kind == TypeKind::Pointer &&
                               output.kind == TypeKind::Reference),
            "Raw address conversion must retain its selected storage type");
    return;
  }
  if (operation.conversionKind == ConversionKind::NullToPointer ||
      operation.conversionKind == ConversionKind::StaticToRawPointer) {
    validateValueCategory(program, operation.value, ValueCategory::Value);
    const auto& input =
        program.types().get(program.tree().node(operation.value).type);
    const auto& output = program.types().get(operation.type);
    require(operation.category == ValueCategory::Value &&
                output.kind == TypeKind::Pointer &&
                !operation.integerConversion && !operation.floatingConversion &&
                (operation.conversionKind == ConversionKind::NullToPointer
                     ? input.kind == TypeKind::NullPointer
                     : input.kind == TypeKind::StaticPointer &&
                           input.element == output.element),
            "Raw pointer conversion must preserve its selected pointee "
            "or null value");
    return;
  }
  if (operation.conversionKind == ConversionKind::EnumToInteger) {
    validateValueCategory(program, operation.value, ValueCategory::Value);
    const auto& input =
        program.types().get(program.tree().node(operation.value).type);
    require(input.kind == TypeKind::Nominal &&
                program.declarations()
                        .getDefinedRecord(input.declaration)
                        .getKind() == DeclarationKind::Enum,
            "Enum representation conversion requires an enum value");
    const auto& enumeration =
        program.declarations().getDefinedRecord<EnumDeclarationRecord>(
            input.declaration);
    require(operation.category == ValueCategory::Value &&
                operation.type == enumeration.underlyingType &&
                !operation.integerConversion && !operation.floatingConversion,
            "Enum representation conversion must retain its declared "
            "integer type");
    for (auto member : nominalMembers(program, input)) {
      require(program.declarations()
                  .getDefinedRecord<VariantDeclarationRecord>(member)
                  .payloadTypes.empty(),
              "Enum representation conversion cannot discard payloads");
    }
    return;
  }
  const bool takesStorage =
      operation.conversionKind == ConversionKind::Borrow ||
      operation.conversionKind == ConversionKind::BorrowMutable ||
      operation.conversionKind == ConversionKind::ArrayToView ||
      operation.conversionKind == ConversionKind::BorrowInterface;
  validateValueCategory(
      program, operation.value,
      takesStorage ? ValueCategory::Storage : ValueCategory::Value);
  require(operation.category == ValueCategory::Value,
          "Conversion result is not a value");
  if (operation.conversionKind == ConversionKind::Borrow ||
      operation.conversionKind == ConversionKind::BorrowMutable) {
    const auto& reference = program.types().get(operation.type);
    require(
        reference.kind == TypeKind::Reference &&
            (reference.element == program.tree().node(operation.value).type ||
             program.acceptsNominalBorrow(
                 program.tree().node(operation.value).type,
                 reference.element)) &&
            reference.isMutable ==
                (operation.conversionKind == ConversionKind::BorrowMutable),
        "Borrow must preserve its referent type and mutability");
  }
  if (operation.conversionKind == ConversionKind::BorrowInterface) {
    const auto& reference = program.types().get(operation.type);
    require(
        reference.kind == TypeKind::Reference &&
            isInterfaceValue(program, reference.element) &&
            (isClassValue(program, program.tree().node(operation.value).type) ||
             isInterfaceValue(program,
                              program.tree().node(operation.value).type)) &&
            implementsInterface(program,
                                program.tree().node(operation.value).type,
                                reference.element),
        ("Interface borrow requires a declared class conformance: " +
         program.types().get(program.tree().node(operation.value).type).name +
         " -> " +
         (reference.element ? program.types().get(reference.element).name
                            : reference.name))
            .c_str());
  }
  if (operation.conversionKind == ConversionKind::ArrayToView) {
    const auto& reference = program.types().get(operation.type);
    require(reference.kind == TypeKind::Reference,
            "Array view conversion requires a reference result");
    const auto& target = program.types().get(reference.element);
    const auto& source =
        program.types().get(program.tree().node(operation.value).type);
    require(target.kind == TypeKind::Array && target.dimensions.empty() &&
                source.kind == TypeKind::Array && !source.dimensions.empty() &&
                source.element == target.element,
            "Array view conversion must preserve the element type");
  }
}

/** Check evaluation bindings and the selected result operation.
 * For example, an evaluation cannot bind the same operation twice.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateEvaluateNode(const SemanticUnit& program,
                          const EvaluateNode& operation) {
  std::set<size_t> bindings;
  for (auto binding : operation.bindings) {
    require(program.tree().node(binding).category != ValueCategory::Statement &&
                bindings.insert(binding.index()).second,
            "Retained operands must be distinct values or storage");
  }
  if (operation.operation) {
    program.tree().node(operation.operation);
  }
  validateValueCategory(program, operation.result, ValueCategory::Value);
  require(operation.category == ValueCategory::Value &&
              program.tree().node(operation.result).type == operation.type,
          "Ordered evaluation must preserve its selected result type");
}

/** Check that a function value uses its selected callable signature.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateFunctionValueNode(const SemanticUnit& program,
                               const FunctionValueNode& operation) {
  const auto& selected =
      program.declarations().getDefinedRecord(operation.function);
  require(selected.getKind() == DeclarationKind::Function &&
              selected.getType() == operation.type &&
              operation.category == ValueCategory::Value &&
              program.types().get(operation.type).kind == TypeKind::Function,
          "Function value requires its selected callable signature");
}

/** Check call operands, dispatch metadata, and the result type.
 * For example, an indirect call cannot also select a direct callee.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateCallNode(const SemanticUnit& program, const CallNode& operation) {
  if (operation.usesIndexProtocol) {
    require(
        operation.callee && !operation.callable &&
            operation.arguments.size() == 2 &&
            (program.declarations().getDefinedRecord(operation.callee).name ==
                 "__index__" ||
             program.declarations().getDefinedRecord(operation.callee).name ==
                 "__slice__"),
        "Index protocol requires its selected getter and two arguments");
    const auto& receiver = program.types().get(
        program.tree().node(operation.arguments.front()).type);
    const auto& indices = program.types().get(
        program.tree().node(operation.arguments.back()).type);
    require(receiver.kind == TypeKind::Reference &&
                indices.kind == TypeKind::Reference &&
                program.types().get(indices.element).kind == TypeKind::Array,
            "Index protocol requires borrowed receiver and index storage");
  }
  if (operation.callable) {
    require(!operation.callee && !operation.interfaceSlot,
            "Indirect call also selects a direct callee");
    validateValueCategory(program, operation.callable, ValueCategory::Value);
    require(program.tree().node(operation.callable).type == operation.signature,
            "Indirect callable signature mismatch");
    const auto& signature = program.types().get(operation.signature);
    require((signature.kind == TypeKind::Function ||
             signature.kind == TypeKind::Lambda) &&
                signature.parameters.size() == operation.arguments.size(),
            "Indirect call signature mismatch");
    for (size_t operandIndex = 0; operandIndex < operation.arguments.size();
         ++operandIndex) {
      validateValueCategory(program, operation.arguments[operandIndex],
                            ValueCategory::Value);
      require(program.tree().node(operation.arguments[operandIndex]).type ==
                  signature.parameters[operandIndex],
              "Indirect argument requires an explicit conversion");
    }
  } else {
    validateCallArguments(program, operation.callee, operation.signature,
                          operation.arguments);
    require(
        program.declarations().getDefinedRecord(operation.callee).definition !=
                DefinitionKind::Contract ||
            operation.interfaceSlot,
        "Interface contracts require dynamic dispatch");
  }
  for (auto field : operation.initializedFields) {
    require(program.declarations().getDefinedRecord(field).getKind() ==
                DeclarationKind::Field,
            "Call initialization effect does not select a field");
  }
  require(operation.category == ValueCategory::Value &&
              operation.type == program.types().get(operation.signature).result,
          "Call result type or category mismatch");
  if (operation.interfaceSlot) {
    const auto& owner = program.declarations().getDefinedRecord(
        program.declarations().getDefinedRecord(operation.callee).owner);
    const auto& members = program.types().get(owner.getType()).members;
    require(owner.getKind() == DeclarationKind::Interface &&
                *operation.interfaceSlot < members.size() &&
                members[*operation.interfaceSlot] == operation.callee,
            "Invalid interface dispatch slot");
  }
}

/** Check aggregate operands against fields, payloads, or a constructor.
 * For example, an enum construction supplies each selected variant payload.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateConstructNode(const SemanticUnit& program,
                           const ConstructNode& operation) {
  const auto& constructed = program.types().get(operation.type);
  if (constructed.kind == TypeKind::Array) {
    require(operation.category == ValueCategory::Value &&
                !operation.constructor && !operation.variant &&
                operation.fields.empty() && !constructed.dimensions.empty() &&
                constructed.dimensions.front() == operation.arguments.size(),
            "Array construction must supply every element");
    for (auto value : operation.arguments) {
      validateValueCategory(program, value, ValueCategory::Value);
      require(
          arraySlotType(program, constructed, program.tree().node(value).type),
          "Array element requires an explicit conversion");
    }
    return;
  }
  require(operation.category == ValueCategory::Value &&
              constructed.kind == TypeKind::Nominal,
          "Construction requires a nominal value");
  if (operation.variant) {
    require(!operation.constructor && operation.fields.empty(),
            "Enum construction also selects fields or a constructor");
    const auto& variant =
        program.declarations().getDefinedRecord<VariantDeclarationRecord>(
            operation.variant);
    require(variant.getKind() == DeclarationKind::Variant &&
                variant.getType() == operation.type &&
                variant.payloadTypes.size() == operation.arguments.size(),
            "Enum construction has the wrong variant or payload arity");
    for (size_t operandIndex = 0; operandIndex < operation.arguments.size();
         ++operandIndex) {
      validateValueCategory(program, operation.arguments[operandIndex],
                            ValueCategory::Value);
      require(program.tree().node(operation.arguments[operandIndex]).type ==
                  variant.payloadTypes[operandIndex],
              "Enum payload requires an explicit conversion");
    }
  } else if (operation.constructor) {
    require(operation.fields.empty(),
            "Constructor call also contains field literal operands");
    const auto& declarationRecord =
        program.declarations().getDefinedRecord(operation.constructor);
    const auto& signature = program.types().get(declarationRecord.getType());
    require(callable(declarationRecord.getKind()) &&
                signature.kind == TypeKind::Function && signature.receiver &&
                signature.parameters.size() == operation.arguments.size() &&
                program.types().get(signature.result).kind == TypeKind::Void,
            "Constructor requires a receiver and matching argument arity");
    const auto& receiver = program.types().get(signature.receiver);
    require(receiver.kind == TypeKind::Reference && receiver.isMutable &&
                receiver.element == operation.type &&
                declarationRecord.owner == constructed.declaration,
            "Constructor receiver does not select the constructed "
            "nominal type");
    for (size_t index = 0; index < operation.arguments.size(); ++index) {
      validateValueCategory(program, operation.arguments[index],
                            ValueCategory::Value);
      require(program.tree().node(operation.arguments[index]).type ==
                  signature.parameters[index],
              "Constructor argument requires an explicit conversion");
    }
  } else {
    require(program.declarations()
                    .getDefinedRecord(constructed.declaration)
                    .getKind() == DeclarationKind::Class,
            "Field construction requires a class");
    require(operation.fields.size() == operation.arguments.size(),
            "Field literal arity mismatch");
    std::set<size_t> fields;
    for (size_t operandIndex = 0; operandIndex < operation.fields.size();
         ++operandIndex) {
      const auto& field = program.declarations().getDefinedRecord(
          operation.fields[operandIndex]);
      validateValueCategory(program, operation.arguments[operandIndex],
                            ValueCategory::Value);
      require(
          field.getKind() == DeclarationKind::Field &&
              field.owner == constructed.declaration &&
              std::find(nominalMembers(program, constructed).begin(),
                        nominalMembers(program, constructed).end(),
                        operation.fields[operandIndex]) !=
                  nominalMembers(program, constructed).end() &&
              field.getType() ==
                  program.tree().node(operation.arguments[operandIndex]).type &&
              fields.insert(operation.fields[operandIndex].index()).second,
          "Invalid field literal operand");
    }
    for (auto member : nominalMembers(program, constructed)) {
      if (program.declarations().getDefinedRecord(member).getKind() ==
          DeclarationKind::Field) {
        require(fields.count(member.index()), "Field literal omits a field");
      }
    }
  }
}

/** Check closure signatures, environment storage, and captures.
 * For example, each capture must match its declared type and capture mode.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateClosureNode(const SemanticUnit& program,
                         const ClosureNode& operation) {
  const auto& function =
      program.declarations().getDefinedRecord<CallableDeclarationRecord>(
          operation.function);
  if (operation.boundMethod) {
    const auto& method = program.types().get(function.getType());
    const auto& value = program.types().get(operation.type);
    require(
        function.getKind() == DeclarationKind::Function && function.owner &&
            program.declarations().getDefinedRecord(function.owner).getKind() ==
                DeclarationKind::Class &&
            method.kind == TypeKind::Function &&
            value.kind == TypeKind::Lambda && value.hasRefEnvironment &&
            method.receiver && !value.receiver &&
            method.result == value.result &&
            method.canThrow == value.canThrow &&
            method.requiresUnsafe == value.requiresUnsafe &&
            method.parameters == value.parameters &&
            operation.captures.size() == 1 && !operation.environment,
        "Bound method must retain its selected signature and receiver");
    const auto& receiver = program.types().get(method.receiver);
    const auto& capture = operation.captures.front();
    validateValueCategory(program, capture.value, ValueCategory::Storage);
    require(operation.category == ValueCategory::Value &&
                receiver.kind == TypeKind::Reference &&
                receiver.element == program.tree().node(capture.value).type &&
                capture.declaration == function.receiver &&
                capture.mode == (receiver.isMutable ? CaptureMode::BorrowMutable
                                                    : CaptureMode::Borrow),
            "Bound method capture must preserve receiver permissions");
    return;
  }
  require(callable(function.getKind()) &&
              operation.category == ValueCategory::Value &&
              operation.type == function.getType(),
          "Closure type does not match its selected function");
  require(operation.captures.size() == function.captures.size(),
          "Closure environment arity mismatch");
  if (operation.environment) {
    const auto& anchor =
        program.declarations().getDefinedRecord(operation.environment);
    require(anchor.getKind() == DeclarationKind::Variable &&
                program.types().get(anchor.getType()).kind == TypeKind::Bool,
            "Closure environment requires a local lifetime anchor");
  }

  for (size_t operandIndex = 0; operandIndex < operation.captures.size();
       ++operandIndex) {
    const auto& capture = operation.captures[operandIndex];
    const auto& description = function.captures[operandIndex];
    require(capture.declaration == description.declaration,
            "Closure capture order differs from its environment");
    const auto& value = program.tree().node(capture.value);
    if (capture.mode == CaptureMode::Move) {
      require(program.types().get(operation.type).hasRefEnvironment,
              "Owned capture requires a frame-bound lambda");
    }
    const bool borrowed = capture.mode == CaptureMode::Borrow ||
                          capture.mode == CaptureMode::BorrowMutable;
    validateValueCategory(
        program, capture.value,
        borrowed ? ValueCategory::Storage : ValueCategory::Value);
    if (borrowed) {
      const auto& type = program.types().get(description.type);
      require(
          type.kind == TypeKind::Reference && type.element == value.type &&
              type.isMutable == (capture.mode == CaptureMode::BorrowMutable) &&
              program.types().get(operation.type).hasRefEnvironment,
          "Borrowed capture type or environment mismatch");
    } else {
      require(value.type == description.type, "Capture type mismatch");
    }
  }
}

/** Check that a block result matches its last operation.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateBlockNode(const SemanticUnit& program,
                       const BlockNode& operation) {
  for (auto child : operation.operations) {
    program.tree().node(child);
  }
  if (operation.category == ValueCategory::Storage) {
    require(!operation.operations.empty(), "Storage block has no result");
    const auto& result = program.tree().node(operation.operations.back());
    require(result.category == ValueCategory::Storage &&
                result.type == operation.type,
            "Storage block must retain its selected storage type");
  }
}

/** Check branch conditions, bodies, and result compatibility.
 * For example, a condition must produce a boolean value.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateBranchNode(const SemanticUnit& program,
                        const BranchNode& operation) {
  validateValueCategory(program, operation.condition, ValueCategory::Value);
  require(
      program.types().get(program.tree().node(operation.condition).type).kind ==
          TypeKind::Bool,
      "Branch condition is not boolean");
  validateBlockRoot(program, operation.thenBlock);
  if (operation.elseBlock) {
    validateBlockRoot(program, operation.elseBlock);
  }
  if (operation.category == ValueCategory::Storage) {
    require(bool(operation.elseBlock),
            "Selected storage requires both branch arms");
    for (auto arm : {operation.thenBlock, operation.elseBlock}) {
      const auto& result = program.tree().node(arm);
      require(result.category == ValueCategory::Storage &&
                  result.type == operation.type,
              "Selected storage arms must preserve the storage type");
    }
  }
}

/** Check loop conditions and structured bodies.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateLoopNode(const SemanticUnit& program, const LoopNode& operation) {
  if (operation.condition) {
    validateValueCategory(program, operation.condition, ValueCategory::Value);
    require(program.types()
                    .get(program.tree().node(operation.condition).type)
                    .kind == TypeKind::Bool,
            "Loop condition is not boolean");
  }
  validateBlockRoot(program, operation.body);
  if (operation.step) {
    program.tree().node(operation.step);
  }
}

/** Check the selected iterator protocol and yielded binding.
 * For example, the successful result variant must supply the binding type.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateIterateNode(const SemanticUnit& program,
                         const IterateNode& operation) {
  const auto& protocol = operation.protocol;
  const auto& iterable =
      program.types().get(program.tree().node(operation.iterable).type);
  const auto& iterator = program.types().get(protocol.iteratorType);
  require(
      iterable.kind == TypeKind::Nominal && iterator.kind == TypeKind::Nominal,
      "Iteration requires nominal container and iterator types");
  if (protocol.factory) {
    const auto& factory =
        program.declarations().getDefinedRecord(protocol.factory);
    const auto& signature = program.types().get(factory.getType());
    auto result = signature.result;
    if (program.types().get(result).kind == TypeKind::Reference) {
      result = program.types().get(result).element;
    }
    require(callable(factory.getKind()) &&
                factory.owner == iterable.declaration &&
                result == protocol.iteratorType,
            "Iteration factory has the wrong owner or result");
  } else {
    require(
        program.tree().node(operation.iterable).type == protocol.iteratorType,
        "Direct iterator type mismatch");
  }
  const auto& next = program.declarations().getDefinedRecord(protocol.next);
  const auto& signature = program.types().get(next.getType());
  require(callable(next.getKind()) && next.owner == iterator.declaration &&
              signature.result == protocol.resultType && signature.receiver &&
              signature.parameters.empty(),
          "Iteration next method has the wrong signature");
  const auto& container = program.types().get(signature.receiver);
  require(container.kind == TypeKind::Reference &&
              container.element == program.tree().node(operation.iterable).type,
          "Iteration next method requires the container by reference");
  auto result = protocol.resultType;
  if (program.types().get(result).kind == TypeKind::Reference) {
    result = program.types().get(result).element;
  }
  const auto& some =
      program.declarations().getDefinedRecord<VariantDeclarationRecord>(
          protocol.someVariant);
  const auto& none =
      program.declarations().getDefinedRecord<VariantDeclarationRecord>(
          protocol.noneVariant);
  const auto& binding =
      program.declarations().getDefinedRecord(operation.binding);
  require(some.getKind() == DeclarationKind::Variant &&
              none.getKind() == DeclarationKind::Variant &&
              some.getType() == result && none.getType() == result &&
              protocol.someVariant != protocol.noneVariant &&
              some.payloadTypes.size() == 1 && none.payloadTypes.empty() &&
              (binding.getKind() == DeclarationKind::Binding ||
               binding.getKind() == DeclarationKind::Variable) &&
              binding.getType() == some.payloadTypes.front(),
          "Iteration result variants or binding do not match");
  validateBlockRoot(program, operation.body);
}

/** Check pattern coverage, payload bindings, and arm bodies.
 * For example, a typed payload pattern requires a compatible reference binding.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateMatchNode(const SemanticUnit& program,
                       const MatchNode& operation) {
  validateValueCategory(program, operation.value, ValueCategory::Value);
  bool matchedTrue = false;
  bool matchedFalse = false;
  std::set<uint64_t> enumTags;
  const auto valueType = program.tree().node(operation.value).type;
  for (const auto& arm : operation.arms) {
    if (arm.kind == PatternKind::Wildcard) {
      break;
    }
    if (arm.kind == PatternKind::Variant || arm.kind == PatternKind::Type) {
      for (auto variant : arm.variants) {
        const auto& selected =
            program.declarations().getDefinedRecord<VariantDeclarationRecord>(
                variant);
        require(
            selected.getType() == valueType && selected.variantTag.has_value(),
            "Enum pattern selects a variant outside its discriminant "
            "type");
        enumTags.insert(static_cast<uint64_t>(*selected.variantTag));
      }
    }
    if (arm.kind == PatternKind::Value) {
      const auto* pattern =
          dynamic_cast<const ConstantNode*>(&program.tree().node(arm.pattern));
      if (pattern && pattern->type == valueType &&
          pattern->constantEvalResult) {
        enumTags.insert(pattern->constantEvalResult->bits);
      }
      if (pattern &&
          program.types().get(pattern->type).kind == TypeKind::Bool &&
          pattern->constantEvalResult) {
        matchedTrue |= pattern->constantEvalResult->bits == 1;
        matchedFalse |= pattern->constantEvalResult->bits == 0;
      }
    }
  }
  bool complete = program.types().get(valueType).kind == TypeKind::Bool &&
                  matchedTrue && matchedFalse;
  const auto& discriminant = program.types().get(valueType);
  if (discriminant.kind == TypeKind::Nominal &&
      program.declarations()
              .getDefinedRecord(discriminant.declaration)
              .getKind() == DeclarationKind::Enum) {
    const auto& enumeration =
        program.declarations().getDefinedRecord<EnumDeclarationRecord>(
            discriminant.declaration);
    const auto width = program.types().get(enumeration.underlyingType).bitWidth;
    const auto mask = width == 64 ? UINT64_MAX : (uint64_t(1) << width) - 1;
    complete = !discriminant.members.empty();
    for (auto member : discriminant.members) {
      const auto& variant =
          program.declarations().getDefinedRecord<VariantDeclarationRecord>(
              member);
      complete &=
          enumTags.contains(static_cast<uint64_t>(*variant.variantTag) & mask);
    }
  }
  if (isClassValue(program, valueType)) {
    complete = std::any_of(
        operation.arms.begin(), operation.arms.end(),
        [](const auto& arm) { return arm.kind == PatternKind::Type; });
  }
  require(!operation.coversAllValues || complete,
          "Finite match coverage requires every declared value");
  for (const auto& arm : operation.arms) {
    if (arm.kind == PatternKind::Value) {
      validateValueCategory(program, arm.pattern, ValueCategory::Value);
      if (arm.test) {
        validateValueCategory(program, arm.test, ValueCategory::Value);
        require(program.types().get(program.tree().node(arm.test).type).kind ==
                    TypeKind::Bool,
                "Scalar pattern test must produce a boolean");
      } else {
        require(program.tree().node(arm.pattern).type ==
                    program.tree().node(operation.value).type,
                "Value pattern type mismatch");
      }
    } else {
      validateSourceOrigin(program, arm.origin);
      require(!arm.pattern && !arm.test,
              "Resolved pattern contains an extra value operand");
    }
    if (arm.kind == PatternKind::Variant || arm.kind == PatternKind::Type) {
      require(arm.kind == PatternKind::Type || !arm.variants.empty(),
              "Resolved enum pattern has no variants");
      /** Check the reference representation selected for a typed binding.
       */
      auto acceptsBorrow = [&](TypeId source) {
        const auto& binding = program.types().get(arm.bindingType);
        if (binding.kind != TypeKind::Reference) {
          return false;
        }
        const auto& payload = program.types().get(source);
        if (payload.kind == TypeKind::Reference) {
          if (binding.isMutable && !payload.isMutable) {
            return false;
          }
          source = payload.element;
        }
        return source == binding.element ||
               (isInterfaceValue(program, binding.element) &&
                implementsInterface(program, source, binding.element));
      };
      if (arm.kind == PatternKind::Type && isClassValue(program, valueType)) {
        require(arm.variants.empty() && acceptsBorrow(valueType),
                "Typed class pattern requires a compatible borrow");
      }
      for (auto variantId : arm.variants) {
        const auto& variant =
            program.declarations().getDefinedRecord<VariantDeclarationRecord>(
                variantId);
        require(
            variant.getKind() == DeclarationKind::Variant &&
                variant.getType() == program.tree().node(operation.value).type,
            "Pattern variant belongs to another enum");
        for (const auto& binding : arm.bindings) {
          validateSourceOrigin(program, binding.origin);
          require(binding.payloadIndex < variant.payloadTypes.size() &&
                      (arm.kind == PatternKind::Type
                           ? acceptsBorrow(
                                 variant.payloadTypes[binding.payloadIndex])
                           : variant.payloadTypes[binding.payloadIndex] ==
                                 binding.type),
                  "Pattern payload projection mismatch");
          if (binding.declaration) {
            const auto& declaration =
                program.declarations().getDefinedRecord(binding.declaration);
            require(declaration.getKind() == DeclarationKind::Binding &&
                        declaration.getType() == binding.type,
                    "Pattern binding type mismatch");
          }
        }
      }
      if (arm.kind == PatternKind::Type) {
        program.types().get(arm.bindingType);
        require(arm.bindings.size() == 1 &&
                    arm.bindings.front().type == arm.bindingType &&
                    (!arm.bindings.front().declaration ||
                     program.declarations()
                             .getDefinedRecord(arm.bindings.front().declaration)
                             .getType() == arm.bindingType),
                "Typed pattern binding mismatch");
      } else {
        require(!arm.bindingType, "Variant pattern has a type filter");
      }
    } else {
      require(arm.variants.empty() && arm.bindings.empty() && !arm.bindingType,
              "Value or wildcard pattern has enum metadata");
    }
    validateBlockRoot(program, arm.body);
  }
}

/** Check that an unsafe operation owns a structured body.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateUnsafeNode(const SemanticUnit& program,
                        const UnsafeNode& operation) {
  validateBlockRoot(program, operation.body);
}

/** Check that a return operand, when present, is a value.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateReturnNode(const SemanticUnit& program,
                        const ReturnNode& operation) {
  if (operation.value) {
    validateValueCategory(program, operation.value, ValueCategory::Value);
  }
}

/** Check exception payloads and references to rethrow bindings.
 * For example, a thrown nominal value must belong to an exception class.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateThrowNode(const SemanticUnit& program,
                       const ThrowNode& operation) {
  if (operation.value) {
    validateValueCategory(program, operation.value, ValueCategory::Value);
    const auto& type =
        program.types().get(program.tree().node(operation.value).type);
    require(type.kind == TypeKind::Nominal &&
                program.declarations()
                        .getDefinedRecord(type.declaration)
                        .getKind() == DeclarationKind::Class &&
                program.declarations()
                    .getDefinedRecord<ClassDeclarationRecord>(type.declaration)
                    .isException,
            "Throw requires a resolved exception payload");
  }
  if (operation.rethrowBinding) {
    program.declarations().getDefinedRecord(operation.rethrowBinding);
  }
}

/** Check try bodies and exception handler bindings.
 * For example, a typed handler must bind an exception payload class.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateTryNode(const SemanticUnit& program, const TryNode& operation) {
  validateBlockRoot(program, operation.body);
  for (const auto& handler : operation.handlers) {
    if (handler.binding) {
      require(
          program.declarations().getDefinedRecord(handler.binding).getKind() ==
              DeclarationKind::Binding,
          "Exception handler has an invalid binding");
      const auto& type = program.types().get(
          program.declarations().getDefinedRecord(handler.binding).getType());
      require(
          type.kind == TypeKind::Nominal &&
              program.declarations()
                      .getDefinedRecord(type.declaration)
                      .getKind() == DeclarationKind::Class &&
              program.declarations()
                  .getDefinedRecord<ClassDeclarationRecord>(type.declaration)
                  .isException,
          "Exception handler requires an exception payload type");
    }
    validateBlockRoot(program, handler.body);
  }
}

/** Check that a loop exit references a loop or iterator operation.
 * @param program Semantic unit containing referenced types and declarations.
 * @param operation Operation whose resolved contract is being checked.
 */
void validateLoopExitNode(const SemanticUnit& program,
                          const LoopExitNode& operation) {
  require(
      program.tree().node(operation.loop).kind() == SemanticNodeKind::Loop ||
          program.tree().node(operation.loop).kind() ==
              SemanticNodeKind::Iterate,
      "Loop exit does not target a loop");
}

}  // namespace

void SemanticUnitBuilder::validate() const {
  validateRecordCompletion();
  validateIdentityDependencies();
  validateTypes();
  validateStructuralTypeDependencies();
  validateDeclarations();
  validateOperations();
  validateEvaluationDependencies();
  validateTargetAssertions();
  validateInitializationOrder();
}

void SemanticUnitBuilder::validateRecordCompletion() const {
  const auto& program = active();
  for (const auto* states : {&nodes_, &types_}) {
    for (auto state : *states) {
      require(state == RecordState::Complete,
              "Cannot publish incomplete or failed semantic records");
    }
  }
  for (auto id : program.declarations_.ids()) {
    require(program.declarations_.getDeclarationState(id) ==
                DeclarationState::Defined,
            "Cannot publish incomplete or failed semantic declarations");
  }
}

void SemanticUnitBuilder::validateIdentityDependencies() const {
  const auto& program = active();
  // Identity dependencies must terminate even when no artifact ID was supplied.
  // Nominal member recursion is allowed: members are not identity inputs.
  std::vector<unsigned char> identityVisits(
      types_.size() + program.declarations_.size(), 0);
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
}

void SemanticUnitBuilder::validateTypes() const {
  const auto& program = active();
  for (size_t typeIndex = 0; typeIndex < program.types_->records_.size();
       ++typeIndex) {
    if (!program.types().contains(TypeId(program.programId_, typeIndex + 1))) {
      continue;
    }
    const auto& typeRecord = program.types_->records_[typeIndex];
    require(typeRecord.persistentId ==
                readyPersistentId(TypeId(program.programId_, typeIndex + 1)),
            "Stored type persistent ID disagrees with its description");
    for (size_t previous = 0; previous < typeIndex; ++previous) {
      require(
          !program.types().contains(TypeId(program.programId_, previous + 1)) ||
              !(typeRecord == program.types_->records_[previous]),
          "Duplicate semantic type; use internType");
    }
    if (typeRecord.declaration) {
      program.declarations().getDefinedRecord(typeRecord.declaration);
    }
    if (typeRecord.element) {
      program.types().get(typeRecord.element);
    }
    if (typeRecord.result) {
      program.types().get(typeRecord.result);
    }
    if (typeRecord.receiver) {
      require(typeRecord.kind == TypeKind::Function &&
                  program.types().get(typeRecord.receiver).kind ==
                      TypeKind::Reference,
              "Only method signatures have a reference receiver");
    }
    for (auto parameter : typeRecord.parameters) {
      program.types().get(parameter);
    }
    for (auto member : typeRecord.members) {
      program.declarations().getDefinedRecord(member);
    }
    const bool callableType = typeRecord.kind == TypeKind::Function ||
                              typeRecord.kind == TypeKind::Lambda;
    const bool elementType = typeRecord.kind == TypeKind::Reference ||
                             typeRecord.kind == TypeKind::Pointer ||
                             typeRecord.kind == TypeKind::StaticPointer ||
                             typeRecord.kind == TypeKind::Array;
    require(elementType || !typeRecord.element,
            "Type has an unexpected element");
    require(typeRecord.kind == TypeKind::Array || typeRecord.dimensions.empty(),
            "Nonarray has dimensions");
    require(
        callableType || (typeRecord.parameters.empty() && !typeRecord.result &&
                         !typeRecord.canThrow && !typeRecord.requiresUnsafe &&
                         !typeRecord.isCVariadic),
        "Noncallable type has signature metadata");
    require(!typeRecord.isCVariadic || (typeRecord.kind == TypeKind::Function &&
                                        typeRecord.requiresUnsafe),
            "C variadic signatures require an unsafe foreign function");
    require(typeRecord.kind == TypeKind::Nominal ||
                (typeRecord.members.empty() && typeRecord.interfaces.empty() &&
                 !typeRecord.packed && !typeRecord.alignment),
            "Nonnominal type has layout or members");
    require(typeRecord.kind == TypeKind::Reference || !typeRecord.isMutable,
            "Nonreference type has borrow mutability");
    require(typeRecord.kind == TypeKind::Integer || !typeRecord.isSigned,
            "Only integer types have signedness");
    require(typeRecord.kind == TypeKind::Nominal ||
                typeRecord.kind == TypeKind::Module ||
                typeRecord.kind == TypeKind::TypeParameter ||
                !typeRecord.declaration,
            "Structural type unexpectedly has a declaration");
    for (auto interface : typeRecord.interfaces) {
      const auto& type = program.types().get(interface);
      require(type.kind == TypeKind::Nominal &&
                  program.declarations()
                          .getDefinedRecord(type.declaration)
                          .getKind() == DeclarationKind::Interface,
              "Implemented type is not an interface");
    }
    if (typeRecord.alignment) {
      require(*typeRecord.alignment &&
                  !(*typeRecord.alignment & (*typeRecord.alignment - 1)),
              "Invalid semantic alignment");
    }
    if (typeRecord.kind == TypeKind::Nominal) {
      const auto& declarationRecord =
          program.declarations().getDefinedRecord(typeRecord.declaration);
      require(declarationRecord.getKind() == DeclarationKind::Class ||
                  declarationRecord.getKind() == DeclarationKind::Enum ||
                  declarationRecord.getKind() == DeclarationKind::Interface,
              "Nominal type has the wrong declaration kind");
      require(declarationRecord.getType() ==
                  TypeId(program.programId_, typeIndex + 1),
              "Nominal declaration and type disagree");
      require(declarationRecord.getKind() == DeclarationKind::Interface ||
                  typeRecord.interfaces.empty(),
              "Only interface types carry direct ancestry");
      require(declarationRecord.getKind() != DeclarationKind::Class ||
                  typeRecord.members.empty(),
              "Class fields belong to the completed class declaration");
      if (declarationRecord.getKind() == DeclarationKind::Interface) {
        std::set<size_t> ancestry;
        auto current = TypeId(program.programId_, typeIndex + 1);
        while (current) {
          require(ancestry.insert(current.index()).second,
                  "Cyclic interface ancestry");
          const auto& parents = program.types().get(current).interfaces;
          require(parents.size() <= 1,
                  "An interface may have only one direct parent");
          current = parents.empty() ? TypeId{} : parents.front();
        }
      }
      std::set<int64_t> tags;
      for (auto member : nominalMembers(program, typeRecord)) {
        const auto& declaration =
            program.declarations().getDefinedRecord(member);
        const auto* variant =
            dynamic_cast<const VariantDeclarationRecord*>(&declaration);
        if (variant && variant->variantTag) {
          require(tags.insert(*variant->variantTag).second,
                  "Duplicate enum variant tag");
        }
        require(
            program.declarations().getDefinedRecord(member).owner ==
                    typeRecord.declaration ||
                (declarationRecord.getKind() == DeclarationKind::Interface &&
                 implementsInterface(
                     program, TypeId(program.programId_, typeIndex + 1),
                     program.declarations()
                         .getDefinedRecord(program.declarations()
                                               .getDefinedRecord(member)
                                               .owner)
                         .getType())),
            "Nominal member has another owner");
      }
    }
    if (typeRecord.kind == TypeKind::Integer ||
        typeRecord.kind == TypeKind::Float) {
      require((typeRecord.bitWidth == 32 || typeRecord.bitWidth == 64 ||
               (typeRecord.kind == TypeKind::Integer &&
                (typeRecord.bitWidth == 8 || typeRecord.bitWidth == 16))),
              "Unsupported semantic numeric precision");
    } else {
      require(typeRecord.bitWidth == 0 && !typeRecord.isSigned,
              "Nonnumeric type has numeric metadata");
    }
    require(
        !typeRecord.hasRefEnvironment || typeRecord.kind == TypeKind::Lambda,
        "Only lambda types have captured environments");
    if (typeRecord.kind == TypeKind::Module ||
        typeRecord.kind == TypeKind::TypeParameter) {
      require(program.declarations()
                      .getDefinedRecord(typeRecord.declaration)
                      .getKind() == (typeRecord.kind == TypeKind::Module
                                         ? DeclarationKind::Module
                                         : DeclarationKind::TypeParameter),
              "Type has the wrong declaration kind");
    }
    if (typeRecord.kind == TypeKind::Reference ||
        typeRecord.kind == TypeKind::Pointer ||
        typeRecord.kind == TypeKind::StaticPointer ||
        typeRecord.kind == TypeKind::Array) {
      program.types().get(typeRecord.element);
    }
    if (typeRecord.kind == TypeKind::Function ||
        typeRecord.kind == TypeKind::Lambda) {
      program.types().get(typeRecord.result);
    }
  }
}

void SemanticUnitBuilder::validateStructuralTypeDependencies() const {
  const auto& program = active();
  std::vector<unsigned char> typeVisits(program.types_->records_.size(), 0);
  for (size_t root = 0; root < program.types_->records_.size(); ++root) {
    if (!program.types().contains(TypeId(program.programId_, root + 1))) {
      continue;
    }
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
      const auto& type = program.types_->records_[index];
      auto edges = type.parameters;
      if (type.receiver) {
        edges.push_back(type.receiver);
      }
      if (type.element) {
        edges.push_back(type.element);
      }
      if (type.result) {
        edges.push_back(type.result);
      }
      for (auto edge : edges) {
        pending.emplace_back(
            edge.checkedIndex(program.programId_, typeVisits.size()), false);
      }
    }
  }
}

void SemanticUnitBuilder::validateDeclarations() const {
  const auto& program = active();
  std::set<semantic_analysis::PersistentDeclarationId> persistentIds;
  for (size_t declarationIndex = 0;
       declarationIndex < program.declarations_.entries_.size();
       ++declarationIndex) {
    const auto declarationId = program.declarations_.ids_[declarationIndex];
    const auto& declarationRecord =
        *program.declarations_.entries_[declarationIndex].declaration;
    const auto* callableRecord =
        dynamic_cast<const CallableDeclarationRecord*>(&declarationRecord);
    const auto body = callableRecord ? program.getCallableBody(declarationId)
                                     : SemanticNodeId{};
    if (declarationRecord.owner) {
      program.declarations().getDefinedRecord(declarationRecord.owner);
    }
    if (declarationRecord.module) {
      require(program.declarations()
                      .getDefinedRecord(declarationRecord.module)
                      .getKind() == DeclarationKind::Module,
              "Declaration module is not a module");
    }
    if (declarationRecord.getType()) {
      program.types().get(declarationRecord.getType());
    }
    if (body) {
      validateBlockRoot(program, body);
    }
    const auto initializer =
        declarationRecord.getKind() == DeclarationKind::Variable
            ? program.getGlobalInitializer(declarationId)
            : SemanticNodeId{};
    if (initializer) {
      require(!declarationRecord.owner ||
                  program.declarations()
                          .getDefinedRecord(declarationRecord.owner)
                          .getKind() == DeclarationKind::Module,
              "Only global declarations retain an initializer body");
      validateBlockRoot(program, initializer);
    }
    for (const auto& sourceOrigin : declarationRecord.origins) {
      validateSourceOrigin(program, sourceOrigin);
    }
    require(!declarationRecord.origins.empty() ||
                declarationRecord.definition == DefinitionKind::Imported,
            "Source declaration has no source origin");
    const auto& persistentId = registry_->getPersistentId(declarationId);
    if (persistentId) {
      require(
          !persistentId->empty() && persistentIds.insert(*persistentId).second,
          "Duplicate or empty persistent declaration identity");
    }
    if (callable(declarationRecord.getKind()) &&
        declarationRecord.definition != DefinitionKind::Template) {
      const auto& signature = program.types().get(declarationRecord.getType());
      require(signature.kind == TypeKind::Function ||
                  signature.kind == TypeKind::Lambda,
              "Callable signature is incomplete");
    }
    const auto* binderOwner =
        declarationRecord.owner
            ? dynamic_cast<const CallableDeclarationRecord*>(
                  &program.declarations().getDefinedRecord(
                      declarationRecord.owner))
            : nullptr;
    const bool sourceBinder =
        declarationRecord.getKind() == DeclarationKind::TypeParameter ||
        (declarationRecord.getKind() == DeclarationKind::Parameter &&
         binderOwner &&
         (binderOwner->definition == DefinitionKind::Template ||
          binderOwner->variadicParameter == declarationId));
    if (!sourceBinder &&
        declarationRecord.getKind() != DeclarationKind::Module &&
        declarationRecord.getKind() != DeclarationKind::LifetimeParameter &&
        declarationRecord.definition != DefinitionKind::Template &&
        !callable(declarationRecord.getKind())) {
      program.types().get(declarationRecord.getType());
    }
    if (declarationRecord.definition == DefinitionKind::Executable) {
      require(callableRecord != nullptr,
              "Executable declaration has no callable record");
      require(bool(body), "Executable declaration has no body");
    }
    const auto* classRecord =
        dynamic_cast<const ClassDeclarationRecord*>(&declarationRecord);
    if (classRecord) {
      require(!classRecord->frontend,
              "Published class declaration retains mutable frontend data");
    }
    if (classRecord && classRecord->destructor) {
      const auto& destructor =
          program.declarations().getDefinedRecord<FunctionDeclarationRecord>(
              classRecord->destructor);
      const auto& signature = program.types().get(destructor.type);
      require(destructor.owner ==
                      program.types().get(classRecord->type).declaration &&
                  signature.receiver && signature.parameters.empty() &&
                  program.types().get(signature.result).kind == TypeKind::Void,
              "Class destructor must select an owned method with one receiver "
              "and no result");
      const auto& receiver = program.types().get(signature.receiver);
      require(receiver.kind == TypeKind::Reference &&
                  receiver.element == classRecord->type && receiver.isMutable,
              "Class destructor must borrow its own mutable storage");
    }
    if (declarationRecord.definition == DefinitionKind::Contract) {
      require(declarationRecord.getKind() == DeclarationKind::Function &&
                  callableRecord && !body && declarationRecord.owner &&
                  program.declarations()
                          .getDefinedRecord(declarationRecord.owner)
                          .getKind() == DeclarationKind::Interface,
              "An interface method contract requires an interface owner and no "
              "executable body");
      const auto& signature = program.types().get(declarationRecord.getType());
      require(bool(signature.receiver),
              "Interface contract requires a receiver");
      const auto& receiver = program.types().get(signature.receiver);
      require(
          receiver.kind == TypeKind::Reference &&
              receiver.element == program.declarations()
                                      .getDefinedRecord(declarationRecord.owner)
                                      .getType(),
          "Interface contract must borrow its declared receiver type");
    }
    if (const auto* interface = dynamic_cast<const InterfaceDeclarationRecord*>(
            &declarationRecord)) {
      require(!interface->frontend,
              "Published interface declaration retains mutable frontend data");
      std::set<size_t> fields;
      for (auto id : interface->fields) {
        const auto& field = program.declarations().getDefinedRecord(id);
        require(field.getKind() == DeclarationKind::Field &&
                    fields.insert(id.index()).second && field.owner &&
                    implementsInterface(program, interface->type,
                                        program.declarations()
                                            .getDefinedRecord(field.owner)
                                            .getType()),
                "Interface field requirement must belong to this contract or "
                "an ancestor");
      }
    }
    if (classRecord &&
        declarationRecord.definition != DefinitionKind::Template) {
      std::set<size_t> fields;
      for (auto field : classRecord->fields) {
        require(program.declarations().getDefinedRecord(field).getKind() ==
                        DeclarationKind::Field &&
                    fields.insert(field.index()).second,
                "Class storage requires distinct field declarations");
      }
      if (classRecord->exceptionParent) {
        const auto& parentType =
            program.types().get(classRecord->exceptionParent);
        require(classRecord->isException &&
                    parentType.kind == TypeKind::Nominal &&
                    parentType.declaration !=
                        program.types().get(classRecord->type).declaration &&
                    program.declarations()
                            .getDefinedRecord(parentType.declaration)
                            .getKind() == DeclarationKind::Class &&
                    program.declarations()
                        .getDefinedRecord<ClassDeclarationRecord>(
                            parentType.declaration)
                        .isException,
                "Exception parent must name a distinct exception family");
      }
      std::set<size_t> contracts;
      for (auto interface : classRecord->interfaces) {
        require(isInterfaceValue(program, interface) &&
                    contracts.insert(interface.index()).second,
                "Class conformance requires distinct interface contracts");
        for (auto requirement : program.types().get(interface).members) {
          require(
              std::count_if(classRecord->interfaceMethods.begin(),
                            classRecord->interfaceMethods.end(),
                            [&](const auto& binding) {
                              return binding.first == requirement;
                            }) == 1,
              "Each interface requirement needs one selected implementation");
        }
      }
      for (const auto& [requirement, implementation] :
           classRecord->interfaceMethods) {
        const auto& contract =
            program.declarations().getDefinedRecord<FunctionDeclarationRecord>(
                requirement);
        const auto& method =
            program.declarations().getDefinedRecord<FunctionDeclarationRecord>(
                implementation);
        const auto& required = program.types().get(contract.type);
        const auto& supplied = program.types().get(method.type);
        const bool compatibleResult =
            required.result == supplied.result ||
            (isInterfaceValue(program, required.result) &&
             implementsInterface(program, supplied.result, required.result));
        require(
            contract.definition == DefinitionKind::Contract &&
                method.owner ==
                    program.types().get(classRecord->type).declaration &&
                compatibleResult && required.receiver && supplied.receiver &&
                (!contract.isConstMethod || method.isConstMethod) &&
                supplied.requiresUnsafe == required.requiresUnsafe &&
                required.parameters == supplied.parameters,
            "Interface implementation does not match its selected contract");
      }
    }
    if (declarationRecord.definition == DefinitionKind::Foreign &&
        declarationRecord.getKind() == DeclarationKind::Variable) {
      require(!declarationRecord.getExternalSymbol().empty() &&
                  (!declarationRecord.owner ||
                   program.declarations()
                           .getDefinedRecord(declarationRecord.owner)
                           .getKind() == DeclarationKind::Module) &&
                  !initializer,
              "Foreign storage requires an external symbol and no local owner "
              "or initializer");
    } else if (declarationRecord.definition == DefinitionKind::Foreign) {
      require(
          declarationRecord.getKind() == DeclarationKind::Function &&
              callableRecord && !body &&
              !declarationRecord.getExternalSymbol().empty() &&
              program.types().get(declarationRecord.getType()).requiresUnsafe,
          "Foreign function requires an unsafe signature and external "
          "symbol without a body");
    }
    if (callable(declarationRecord.getKind())) {
      require(declarationRecord.definition != DefinitionKind::Data,
              "Source callable lacks an executable or template definition");
    }
    require(declarationRecord.getTemplate().has_value() ==
                (declarationRecord.definition == DefinitionKind::Template),
            "Template definition and retained source disagree");
    validateLifetime(program, declarationRecord.getLifetimes(), declarationId);
    for (auto typeParameter : declarationRecord.getTypeParameters()) {
      const auto& parameter =
          program.declarations().getDefinedRecord(typeParameter);
      require(parameter.getKind() == DeclarationKind::TypeParameter &&
                  parameter.owner == declarationId,
              "Declared type parameter has the wrong owner or kind");
    }
    for (auto lifetime : declarationRecord.getLifetimeParameters()) {
      const auto& parameter = program.declarations().getDefinedRecord(lifetime);
      require(parameter.getKind() == DeclarationKind::LifetimeParameter &&
                  parameter.owner == declarationId,
              "Declared lifetime has the wrong owner or kind");
    }
    if (callableRecord) {
      require(callableRecord->fixedParameterCount <=
                  callableRecord->parameters.size(),
              "Source parameter boundary exceeds the callable parameter list");
      if (callableRecord->receiver) {
        const auto& receiver =
            program.declarations().getDefinedRecord(callableRecord->receiver);
        require(declarationRecord.getKind() == DeclarationKind::Function &&
                    receiver.getKind() == DeclarationKind::Parameter &&
                    receiver.owner == declarationId &&
                    std::find(callableRecord->parameters.begin(),
                              callableRecord->parameters.end(),
                              callableRecord->receiver) ==
                        callableRecord->parameters.end(),
                "Receiver must be a separate parameter owned by its callable");
      }
      for (auto parameterId : callableRecord->parameters) {
        const auto& parameter =
            program.declarations().getDefinedRecord(parameterId);
        require(parameter.getKind() == DeclarationKind::Parameter &&
                    parameter.owner == declarationId,
                "Callable parameter has the wrong owner or kind");
      }
      if (callableRecord->variadicParameter) {
        const auto& pack = program.declarations().getDefinedRecord(
            callableRecord->variadicParameter);
        require(
            pack.getKind() == DeclarationKind::Parameter &&
                pack.owner == declarationId &&
                std::find(callableRecord->parameters.begin(),
                          callableRecord->parameters.end(),
                          callableRecord->variadicParameter) ==
                    callableRecord->parameters.end(),
            "Source pack binder must be distinct from executable parameters");
      }
      if (declarationRecord.definition != DefinitionKind::Template) {
        const auto& signature =
            program.types().get(declarationRecord.getType());
        require(bool(callableRecord->receiver) == bool(signature.receiver) &&
                    (!callableRecord->receiver ||
                     program.declarations()
                             .getDefinedRecord(callableRecord->receiver)
                             .getType() == signature.receiver),
                "Callable receiver does not match its signature");
        require(
            (callableRecord->parameters.empty() && !callableRecord->receiver) ||
                callableRecord->parameters.size() ==
                    signature.parameters.size(),
            "Callable parameter declarations do not match its signature");
        for (size_t parameter = 0;
             parameter < callableRecord->parameters.size(); ++parameter) {
          const auto& value = program.declarations().getDefinedRecord(
              callableRecord->parameters[parameter]);
          require(value.getType() == signature.parameters[parameter],
                  "Callable parameter does not match its signature type");
        }
      }
      std::set<size_t> captureDeclarations;
      for (const auto& capture : callableRecord->captures) {
        require(callable(declarationRecord.getKind()) &&
                    program.types().get(declarationRecord.getType()).kind ==
                        TypeKind::Lambda,
                "Only lambdas have capture environments");
        require(captureDeclarations.insert(capture.declaration.index()).second,
                "Duplicate closure capture declaration");
        program.declarations().getDefinedRecord(capture.declaration);
        program.types().get(capture.type);
      }
    }
    if (const auto* enumeration =
            dynamic_cast<const EnumDeclarationRecord*>(&declarationRecord)) {
      require(!enumeration->frontend,
              "Published enum declaration retains mutable frontend data");
      require(program.types().get(enumeration->underlyingType).kind ==
                  TypeKind::Integer,
              "Enum requires a declared integer representation");
    }
    if (const auto* variant =
            dynamic_cast<const VariantDeclarationRecord*>(&declarationRecord)) {
      const auto& owner =
          program.declarations().getDefinedRecord(declarationRecord.owner);
      require(owner.getKind() == DeclarationKind::Enum &&
                  declarationRecord.getType() == owner.getType() &&
                  variant->variantTag,
              "Enum variant lacks its owner, type or resolved tag");
      const auto& members = program.types().get(owner.getType()).members;
      require(std::find(members.begin(), members.end(), declarationId) !=
                  members.end(),
              "Enum variant is absent from its owner");
      for (auto payload : variant->payloadTypes) {
        program.types().get(payload);
      }
    }
    if (declarationRecord.getTemplate()) {
      validateTemplate(declarationRecord);
      require(!declarationRecord.getTemplate()->serializedSyntax.empty(),
              "Generic template source is missing");
      for (auto binding : declarationRecord.getTemplate()->environment) {
        program.declarations().getDefinedRecord(binding);
      }
      require(!body, "Generic template cannot contain an executable body");
    }
    if (declarationRecord.getSpecialization()) {
      const auto& specialization = *declarationRecord.getSpecialization();
      const auto& generic =
          program.declarations().getDefinedRecord(specialization.origin);
      require(generic.definition == DefinitionKind::Template,
              "Specialization origin is not a template");
      require(specialization.origin != declarationId,
              "Specialization cannot be its own origin");
      require(declarationRecord.getKind() == generic.getKind(),
              "Specialization kind does not match its template");
      if (specialization.enclosing) {
        program.declarations().getDefinedRecord(specialization.enclosing);
      }
      for (auto argumentType : specialization.arguments) {
        program.types().get(argumentType);
      }
      if (specialization.variadic) {
        for (auto argumentType : *specialization.variadic) {
          program.types().get(argumentType);
        }
      }
      for (size_t previousDeclarationIndex = 0;
           previousDeclarationIndex < declarationIndex;
           ++previousDeclarationIndex) {
        const auto& previous =
            program.declarations_.entries_[previousDeclarationIndex]
                .declaration->getSpecialization();
        require(!previous || *previous != specialization,
                "Duplicate semantic specialization");
      }
    }
    std::set<size_t> owners{declarationId.index()};
    for (auto owner = declarationRecord.owner; owner;
         owner = program.declarations().getDefinedRecord(owner).owner) {
      require(owners.insert(owner.index()).second,
              "Cyclic declaration ownership");
    }
  }
}

void SemanticUnitBuilder::validateOperations() const {
  const auto& program = active();
  for (auto nodeId : program.tree().ids()) {
    const auto& node = program.tree().node(nodeId);
    program.types().get(node.type);
    validateSourceOrigin(program, node.origin);
    switch (node.kind()) {
      case SemanticNodeKind::Constant:
        validateConstantNode(program, static_cast<const ConstantNode&>(node));
        break;
      case SemanticNodeKind::Storage:
        validateStorageNode(program, static_cast<const StorageNode&>(node));
        break;
      case SemanticNodeKind::Materialize:
        validateMaterializeNode(program,
                                static_cast<const MaterializeNode&>(node));
        break;
      case SemanticNodeKind::Dereference:
        validateDereferenceNode(program,
                                static_cast<const DereferenceNode&>(node));
        break;
      case SemanticNodeKind::Load:
        validateLoadNode(program, static_cast<const LoadNode&>(node));
        break;
      case SemanticNodeKind::Field:
        validateFieldNode(program, static_cast<const FieldNode&>(node));
        break;
      case SemanticNodeKind::Index:
        validateIndexNode(program, static_cast<const IndexNode&>(node));
        break;
      case SemanticNodeKind::ArrayQuery:
        validateArrayQueryNode(program,
                               static_cast<const ArrayQueryNode&>(node));
        break;
      case SemanticNodeKind::Assign:
        validateAssignNode(program, static_cast<const AssignNode&>(node));
        break;
      case SemanticNodeKind::RawMemory:
        validateRawMemoryNode(program, static_cast<const RawMemoryNode&>(node));
        break;
      case SemanticNodeKind::StaticPointerQuery:
        validateStaticPointerQueryNode(
            program, static_cast<const StaticPointerQueryNode&>(node));
        break;
      case SemanticNodeKind::Intrinsic:
        validateIntrinsicNode(program, static_cast<const IntrinsicNode&>(node),
                              nodeId);
        break;
      case SemanticNodeKind::TypeTest:
        validateTypeTestNode(program, static_cast<const TypeTestNode&>(node));
        break;
      case SemanticNodeKind::TypeQuery:
        validateTypeQueryNode(program, static_cast<const TypeQueryNode&>(node));
        break;
      case SemanticNodeKind::Compare:
        validateCompareNode(program, static_cast<const CompareNode&>(node));
        break;
      case SemanticNodeKind::Floating:
        validateFloatingNode(program, static_cast<const FloatingNode&>(node));
        break;
      case SemanticNodeKind::IntegerBinary:
        validateIntegerBinaryNode(program,
                                  static_cast<const IntegerBinaryNode&>(node));
        break;
      case SemanticNodeKind::Convert:
        validateConvertNode(program, static_cast<const ConvertNode&>(node));
        break;
      case SemanticNodeKind::Evaluate:
        validateEvaluateNode(program, static_cast<const EvaluateNode&>(node));
        break;
      case SemanticNodeKind::FunctionValue:
        validateFunctionValueNode(program,
                                  static_cast<const FunctionValueNode&>(node));
        break;
      case SemanticNodeKind::Call:
        validateCallNode(program, static_cast<const CallNode&>(node));
        break;
      case SemanticNodeKind::Construct:
        validateConstructNode(program, static_cast<const ConstructNode&>(node));
        break;
      case SemanticNodeKind::Closure:
        validateClosureNode(program, static_cast<const ClosureNode&>(node));
        break;
      case SemanticNodeKind::Block:
        validateBlockNode(program, static_cast<const BlockNode&>(node));
        break;
      case SemanticNodeKind::Branch:
        validateBranchNode(program, static_cast<const BranchNode&>(node));
        break;
      case SemanticNodeKind::Loop:
        validateLoopNode(program, static_cast<const LoopNode&>(node));
        break;
      case SemanticNodeKind::Iterate:
        validateIterateNode(program, static_cast<const IterateNode&>(node));
        break;
      case SemanticNodeKind::Match:
        validateMatchNode(program, static_cast<const MatchNode&>(node));
        break;
      case SemanticNodeKind::Unsafe:
        validateUnsafeNode(program, static_cast<const UnsafeNode&>(node));
        break;
      case SemanticNodeKind::Return:
        validateReturnNode(program, static_cast<const ReturnNode&>(node));
        break;
      case SemanticNodeKind::Throw:
        validateThrowNode(program, static_cast<const ThrowNode&>(node));
        break;
      case SemanticNodeKind::Try:
        validateTryNode(program, static_cast<const TryNode&>(node));
        break;
      case SemanticNodeKind::LoopExit:
        validateLoopExitNode(program, static_cast<const LoopExitNode&>(node));
        break;
    }
  }
}

void SemanticUnitBuilder::validateEvaluationDependencies() const {
  const auto& program = active();
  // Evaluation edges must be acyclic; recursive calls and loop exits refer to
  // declarations or targets instead of recursively embedding their bodies.
  std::vector<unsigned char> visited(program.tree_.records_.size(), 0);
  for (size_t root = 0; root < program.tree_.records_.size(); ++root) {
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
      for (auto child : program.tree().children(
               SemanticNodeId(program.programId_, index + 1))) {
        pending.emplace_back(child.checkedIndex(program.programId_,
                                                program.tree_.records_.size()),
                             false);
      }
    }
  }
}

void SemanticUnitBuilder::validateTargetAssertions() const {
  const auto& program = active();
  std::set<size_t> assertions;
  for (auto assertion : program.targetAssertions_) {
    const auto* intrinsic =
        dynamic_cast<const IntrinsicNode*>(&program.tree().node(assertion));
    require(intrinsic && (intrinsic->operation ==
                              sun::intrinsics::Intrinsic::AssertCLayout ||
                          intrinsic->operation ==
                              sun::intrinsics::Intrinsic::AssertCTarget),
            "Module target assertion requires a supported target check");
    require(assertions.insert(assertion.index()).second,
            "Duplicate module target assertion");
  }
}

void SemanticUnitBuilder::validateInitializationOrder() const {
  const auto& program = active();
  std::set<size_t> initialized;
  for (const auto& initialization : program.initialization_) {
    const auto& declarationRecord =
        program.declarations().getDefinedRecord(initialization.declaration);
    require(declarationRecord.getKind() == DeclarationKind::Variable &&
                declarationRecord.definition != DefinitionKind::Foreign &&
                (declarationRecord.definition != DefinitionKind::Imported ||
                 initialization.constantEvalResult.has_value()),
            "Initializer does not target a global variable");
    if (declarationRecord.owner) {
      require(program.declarations()
                      .getDefinedRecord(declarationRecord.owner)
                      .getKind() == DeclarationKind::Module,
              "Runtime initializer targets a local");
    }
    require(bool(initialization.operation) !=
                initialization.constantEvalResult.has_value(),
            "Global initialization requires exactly one constant value or "
            "runtime operation");
    if (initialization.constantEvalResult) {
      validateConstantEvalResult(program, *initialization.constantEvalResult,
                                 declarationRecord.getType());
      require(
          initialization.startupReason.empty() && !initialization.refusalOrigin,
          "Constant value carries a startup refusal");
    } else {
      validateBlockRoot(program, initialization.operation);
    }
    require(
        initialization.startupReason.empty() == !initialization.refusalOrigin,
        "Startup refusal lacks its message or source");
    if (initialization.refusalOrigin) {
      validateSourceOrigin(program, *initialization.refusalOrigin);
    }
    for (auto dependency : initialization.dependencies) {
      program.declarations().getDefinedRecord(dependency);
      require(initialized.count(dependency.index()) != 0,
              "Global initializer precedes its dependency");
    }
    require(initialized.insert(initialization.declaration.index()).second,
            "Global initialized more than once");
  }
}

SemanticNodeId SemanticUnitBuilder::buildCompare(
    TypeId type, SourceOrigin origin, ComparisonOperation operation,
    bool isUnsigned, SemanticNodeId left, SemanticNodeId right) {
  CompareNode node(type, origin, operation, isUnsigned, left, right);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildConstant(
    TypeId type, ValueCategory category, SourceOrigin origin,
    std::string spelling, std::optional<ConstantEvalResult> evaluated) {
  ConstantNode node(type, category, origin, spelling);
  node.constantEvalResult = std::move(evaluated);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildConstruct(
    TypeId type, ValueCategory category, SourceOrigin origin,
    DeclarationId constructor, std::vector<SemanticNodeId> arguments,
    ConstructOptions options) {
  ConstructNode node(type, category, origin, constructor, arguments);
  node.variant = std::move(options.variant);
  node.fields = std::move(options.fields);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildFloating(TypeId type,
                                                  SourceOrigin origin,
                                                  FloatingOperation operation,
                                                  SemanticNodeId left,
                                                  SemanticNodeId right) {
  FloatingNode node(type, origin, operation, left, right);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildIntegerBinary(
    TypeId type, SourceOrigin origin, IntegerBinaryOperation operation,
    SemanticNodeId left, SemanticNodeId right) {
  IntegerBinaryNode node(type, origin, operation, left, right);
  return add(node);
}

SemanticNodeId SemanticUnitBuilder::buildConstruct(
    const ResolvedConstruction& input) {
  return buildConstruct(input.type, ValueCategory::Value, input.origin,
                        input.constructor, input.arguments,
                        {input.variant, input.fields});
}

SemanticNodeId SemanticUnitBuilder::constant(TypeId type, SourceOrigin source,
                                             uint64_t bits) {
  ConstantNode node(type, ValueCategory::Value, source);
  const auto width = scalarWidth(type);
  if (width < 64) {
    bits &= (uint64_t(1) << width) - 1;
  }
  node.constantEvalResult =
      ConstantEvalResult{type,
                         this->type(type).kind == TypeKind::Float
                             ? ConstantEvalResultKind::Float
                             : ConstantEvalResultKind::Integer,
                         bits,
                         {},
                         {}};
  return add(node);
}

ComparisonOperation SemanticUnitBuilder::comparison(
    ComparisonOperation operation, TypeId type) const {
  if (this->type(type).kind != TypeKind::Float) {
    return operation;
  }

  switch (operation) {
    case ComparisonOperation::Equal:
      return ComparisonOperation::FloatEqual;
    case ComparisonOperation::NotEqual:
      return ComparisonOperation::FloatNotEqual;
    case ComparisonOperation::Less:
      return ComparisonOperation::FloatLess;
    case ComparisonOperation::LessEqual:
      return ComparisonOperation::FloatLessEqual;
    case ComparisonOperation::Greater:
      return ComparisonOperation::FloatGreater;
    case ComparisonOperation::GreaterEqual:
      return ComparisonOperation::FloatGreaterEqual;
    default:
      support::logAndThrowError("Unsupported floating-point comparison");
  }
}

void SemanticUnitBuilder::completeOwnershipEffects() {
  auto& program = active();
  builder_detail::completeOwnershipEffects(program, program.ownershipTransfers_,
                                           program.cleanupSuppressions_);
}

}  // namespace sun::semantic_analysis::program
