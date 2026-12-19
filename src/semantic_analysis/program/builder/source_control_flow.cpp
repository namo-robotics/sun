/** @file Constructs semantic blocks, loops, matches and exception operations.
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/exception_ast.h"
#include "ast/expr_ast.h"
#include "ast/for_in_expr_ast.h"
#include "ast/match_expr_ast.h"
#include "ast/return_expr_ast.h"
#include "ast/unsafe_block_ast.h"
#include "ast/variable_creation_ast.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/declarations/binding_declaration_record.h"
#include "semantic_analysis/program/declarations/function_declaration_record.h"
#include "semantic_analysis/program/declarations/variable_declaration_record.h"
#include "semantic_analysis/program/nodes/compare_node.h"
#include "semantic_analysis/program/nodes/constant_node.h"
#include "semantic_analysis/program/nodes/conversion_kind.h"
#include "semantic_analysis/program/nodes/handler.h"
#include "semantic_analysis/program/nodes/match_arm.h"
#include "semantic_analysis/program/nodes/pattern_binding.h"
#include "semantic_analysis/program/nodes/pattern_kind.h"
#include "semantic_analysis/program/nodes/semantic_node_kind.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/semantic_context.h"
#include "support/error.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

/** Resolves declarations and constructs owned semantic operations. */
namespace sun::semantic_analysis::program {
using ast::ExprAST;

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
  program::BindingDeclarationRecord binding;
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
        {borrow(container, signature.parameters.at(0))});
    iterator = retain(call, "iteration.iterator");
  }
  const auto& function = semanticFunction(next.declarationId);
  const auto signature = this->type(function.type);
  auto value = this->buildCall(
      signature.result, ValueCategory::Value, source,
      this->reserveSemanticDeclaration(next.declarationId), function.type,
      {borrow(iterator, signature.parameters.at(0)),
       borrow(container, signature.parameters.at(1))});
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
      const auto local = sourceContext()
                             .declarationRegistry()
                             .getDeclarationIdentity(binding.declaration)
                             .id;
      const auto& identity =
          sourceContext().declarationRegistry().getDeclarationRecord(local);
      program::BindingDeclarationRecord record;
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
    const auto local = sourceContext()
                           .declarationRegistry()
                           .getDeclarationIdentity(binding.declaration)
                           .id;
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(local);
    program::BindingDeclarationRecord record;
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
  program::BindingDeclarationRecord record;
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

}  // namespace sun::semantic_analysis::program
