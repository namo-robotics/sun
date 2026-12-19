/** @file Constructs resolved calls, intrinsic operations and unsafe memory
 * accesses. */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/call_expr_ast.h"
#include "ast/expr_ast.h"
#include "ast/generic_call_ast.h"
#include "ast/member_access_ast.h"
#include "intrinsics/intrinsic.h"
#include "semantic_analysis/program/builder/call_inputs.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/declarations/definition_kind.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/compare_node.h"
#include "semantic_analysis/program/nodes/conversion_kind.h"
#include "semantic_analysis/program/nodes/integer_binary_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/semantic_context.h"
#include "support/error.h"
#include "types/enum_type.h"
#include "types/function_type.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

/** Resolves declarations and constructs owned semantic operations. */
namespace sun::semantic_analysis::program {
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
    arguments.push_back(this->buildConvert(
        signature.parameters.front(), ValueCategory::Value, source, pointer,
        ConversionKind::RawPointerAsReference));
    for (size_t index = 1; index < call.getArgs().size(); ++index) {
      arguments.push_back(this->argument(
          *call.getArgs()[index], signature.parameters.at(index), source));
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

  ensureImportedDeclaration(target);
  if (!construction_.functions.contains(target)) {
    support::logAndThrowError(
        "Call has no published signature: " + call.getCallee()->toString(),
        call.getLocation());
  }
  const auto& function = semanticFunction(target);
  const auto signature = this->type(function.type);
  std::vector<SemanticNodeId> arguments;
  auto calleeSignature = signature;
  if (construction_.receivers.contains(target)) {
    calleeSignature.parameters.erase(calleeSignature.parameters.begin());
  }
  this->addSourceValue({this->origin(*call.getCallee()),
                        this->internType(calleeSignature),
                        this->reserveSemanticDeclaration(target)});
  size_t parameterOffset = 0;
  if (construction_.receivers.contains(target)) {
    const auto* member =
        dynamic_cast<const ast::MemberAccessAST*>(call.getCallee());
    if (!member) {
      support::logAndThrowError("Method call requires its selected receiver",
                                call.getLocation());
    }
    arguments.push_back(this->argument(*member->getObject(),
                                       signature.parameters.front(), source));
    parameterOffset = 1;
  }
  for (size_t i = 0; i < call.getArgs().size(); ++i) {
    if (i + parameterOffset < signature.parameters.size()) {
      arguments.push_back(
          this->argument(*call.getArgs()[i],
                         signature.parameters.at(i + parameterOffset), source));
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
        this->type(this->type(signature.parameters.front()).element).members;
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

}  // namespace sun::semantic_analysis::program
