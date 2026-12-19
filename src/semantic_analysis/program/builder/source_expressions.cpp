/** @file Constructs semantic values, storage accesses and conversions during
 * analysis. */
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <tuple>
#include <vector>

#include "ast/array_literal_ast.h"
#include "ast/ast_common.h"
#include "ast/binary_expr_ast.h"
#include "ast/bool_literal_ast.h"
#include "ast/call_expr_ast.h"
#include "ast/char_literal_ast.h"
#include "ast/compound_assignment_ast.h"
#include "ast/expr_ast.h"
#include "ast/index_ast.h"
#include "ast/indexed_assignment_ast.h"
#include "ast/member_access_ast.h"
#include "ast/member_assignment_ast.h"
#include "ast/null_literal_ast.h"
#include "ast/number_expr_ast.h"
#include "ast/reference_creation_ast.h"
#include "ast/string_literal_ast.h"
#include "ast/struct_literal_ast.h"
#include "ast/unary_expr_ast.h"
#include "ast/variable_assignment_ast.h"
#include "ast/variable_creation_ast.h"
#include "parsing/lexer.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/program/builder/expression_inputs.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/declarations/declaration_kind.h"
#include "semantic_analysis/program/declarations/definition_kind.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/initialization.h"
#include "semantic_analysis/program/nodes/compare_node.h"
#include "semantic_analysis/program/nodes/conversion_kind.h"
#include "semantic_analysis/program/nodes/floating_node.h"
#include "semantic_analysis/program/nodes/integer_binary_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/semantic_context.h"
#include "support/error.h"
#include "types/argument_compatibility.h"
#include "types/class_type.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

/** Resolves declarations and constructs owned semantic operations. */
namespace sun::semantic_analysis::program {
using ast::ExprAST;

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
  if (signature.parameters.size() < 2) {
    support::logAndThrowError(
        "Index method requires receiver and index parameters");
  }
  const auto receiver = this->type(signature.parameters[0]);
  const auto indices = this->type(signature.parameters[1]);
  if (receiver.kind != TypeKind::Reference ||
      indices.kind != TypeKind::Reference ||
      this->type(indices.element).kind != TypeKind::Array ||
      !this->type(indices.element).dimensions.empty()) {
    support::logAndThrowError("Index method requires a borrowed index array");
  }
  return {
      this->buildConvert(signature.parameters[0], ValueCategory::Value, source,
                         index.receiverStorage,
                         receiver.isMutable ? ConversionKind::BorrowMutable
                                            : ConversionKind::Borrow),
      this->buildConvert(signature.parameters[1], ValueCategory::Value, source,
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
        this->convertCheckedValue(value, signature.parameters.at(2), source));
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
          *arguments[index], signature.parameters.at(index + 1), value.origin));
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
  static_cast<DeclarationIdentity&>(record) = canonical;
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

program::VariableDeclarationRecord SemanticUnitBuilder::resolveSemanticVariable(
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
        computed, signature.parameters.at(2), source));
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

}  // namespace sun::semantic_analysis::program
