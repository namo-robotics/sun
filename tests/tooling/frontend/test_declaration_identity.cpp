#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ast/ast_children.h"
#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/lambda_ast.h"
#include "ast/member_access_ast.h"
#include "ast/module_ast.h"
#include "ast/return_expr_ast.h"
#include "ast/variable_reference_ast.h"
#include "borrow_checker/borrow_checker.h"
#include "codegen/codegen.h"
#include "codegen/codegen_visitor.h"
#include "driver/driver.h"
#include "parsing/parser.h"
#include "semantic_analysis/access_checker.h"
#include "semantic_analysis/call_analysis/callable_signature.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/passes/declaration_identity_pass.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/declarations/declaration_kind.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/storage_node.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analysis_state.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_context.h"
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "semantic_analysis/type_registry.h"
#include "semantic_analysis/visibility.h"
#include "serialization/ast_deserializer.h"
#include "serialization/ast_serializer.h"
#include "types/pointer_types.h"
#include "types/type_factory.h"
#include "types/type_parameter_type.h"

using sun::semantic_analysis::CallableSignature;
using sun::semantic_analysis::DeclarationId;
using sun::semantic_analysis::DeclarationKind;
using sun::semantic_analysis::DeclarationRegistry;
using sun::semantic_analysis::PersistentDeclarationId;
using sun::semantic_analysis::SemanticAnalysisState;
using sun::semantic_analysis::SpecializationKey;
using sun::semantic_analysis::TypeRegistry;
using sun::semantic_analysis::passes::DeclarationIdentityPass;
using sun::types::Types;

using sun::ast::ASTNodeType;
using sun::ast::ClassDefinitionAST;
using sun::ast::ExprAST;
using sun::ast::forEachChild;
using sun::ast::FunctionAST;
using sun::ast::LambdaAST;
using sun::ast::ModuleAST;
using sun::driver::Driver;
using sun::semantic_analysis::SemanticAnalyzer;
using sun::semantic_analysis::SemanticContext;

/** Keeps test fixtures and helpers local to this source file. */
namespace {

/** Parse syntax without resolving any declaration signatures. */
std::unique_ptr<sun::ast::BlockExprAST> parse(const std::string& source) {
  std::istringstream input(source);
  sun::parsing::Parser parser(input);
  return parser.parseString(source);
}

}  // namespace

TEST(Tooling_Frontend_DeclarationIdentity,
     nested_types_exist_before_signatures) {
  sun::semantic_analysis::PrototypeFacts prototypeFacts;
  auto ast = parse(R"(
    function work(x: i32) void { class Local {} }
    function work(x: bool) void { class Local {} }
  )");
  DeclarationRegistry table;
  DeclarationIdentityPass pass(table, prototypeFacts);
  pass.run(*ast);
  const auto& first = static_cast<const FunctionAST&>(*ast->getBody()[0]);
  const auto& second = static_cast<const FunctionAST&>(*ast->getBody()[1]);
  const auto& firstLocal = *first.getBody().getBody()[0];
  const auto& secondLocal = *second.getBody().getBody()[0];
  EXPECT_NE(table.getDeclarationId(firstLocal),
            table.getDeclarationId(secondLocal));
  EXPECT_EQ(
      table.getDeclarationRecord(table.getDeclarationId(firstLocal)).owner,
      table.getDeclarationId(first));
  EXPECT_EQ(
      table.getDeclarationRecord(table.getDeclarationId(secondLocal)).owner,
      table.getDeclarationId(second));
  EXPECT_FALSE(prototypeFacts.get(first.getProto()).hasResolvedParamTypes());
  EXPECT_EQ(table.getDeclarationId(first),
            table.getDeclarationId(first.getProto()));
  auto size = table.getDeclarationCount();
  pass.run(*ast);
  EXPECT_EQ(table.getDeclarationCount(), size);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     independent_sessions_keep_separate_bindings) {
  sun::semantic_analysis::PrototypeFacts prototypeFacts;
  auto ast = parse("function f(x: i32) i32 { return x; }");
  DeclarationRegistry table;
  DeclarationIdentityPass(table, prototypeFacts).run(*ast);
  auto& function = static_cast<FunctionAST&>(*ast->getBody()[0]);
  const auto id = table.getDeclarationId(function);
  const auto parameter = table.getDeclarationIdentity(function).parameters[0];
  EXPECT_EQ(table.getDeclarationId(function), id);
  EXPECT_EQ(table.getDeclarationIdentity(function).parameters[0], parameter);
  DeclarationRegistry next;
  DeclarationIdentityPass(next, prototypeFacts).run(*ast);
  EXPECT_TRUE(next.getDeclarationId(function));
  EXPECT_EQ(table.getDeclarationId(function), id);
  EXPECT_NE(table.getDeclarationIdentity(function).session.lock(),
            next.getDeclarationIdentity(function).session.lock());
  EXPECT_EQ(next.getDeclarationCount(), table.getDeclarationCount());
}

TEST(Tooling_Frontend_DeclarationIdentity, cloning_does_not_copy_session_ids) {
  sun::semantic_analysis::PrototypeFacts prototypeFacts;
  auto ast = parse("function f<T>(x: T) T { class Local {} return x; }");
  DeclarationRegistry table;
  DeclarationIdentityPass pass(table, prototypeFacts);
  pass.run(*ast);
  const auto& original = static_cast<const FunctionAST&>(*ast->getBody()[0]);
  auto clone = original.clone();
  EXPECT_FALSE(table.getDeclarationId(*(clone)));
  pass.run(*clone);
  const auto& copied = static_cast<const FunctionAST&>(*clone);
  EXPECT_NE(table.getDeclarationId(copied), table.getDeclarationId(original));
  EXPECT_NE(table.getDeclarationId(*(copied.getBody().getBody()[0])),
            table.getDeclarationId(*(original.getBody().getBody()[0])));
  EXPECT_NE(table.getDeclarationIdentity(copied).parameters[0],
            table.getDeclarationIdentity(original).parameters[0]);
}

TEST(Tooling_Frontend_DeclarationIdentity, members_retain_module_ownership) {
  sun::semantic_analysis::PrototypeFacts prototypeFacts;
  auto ast = parse(R"(
    module m {
      class Box<T> { var value: T; method get() T { return this.value; } }
      enum Choice { A, B }
    }
  )");
  DeclarationRegistry table;
  DeclarationIdentityPass(table, prototypeFacts).run(*ast);
  const auto& module = static_cast<const ModuleAST&>(*ast->getBody()[0]);
  const auto& cls =
      static_cast<const ClassDefinitionAST&>(*module.getBody().getBody()[0]);
  const auto& field = cls.getFields()[0];
  EXPECT_EQ(table
                .getDeclarationRecord(
                    table.getDeclarationIdentity(field.declaration).id)
                .owner,
            table.getDeclarationId(cls));
  EXPECT_EQ(table
                .getDeclarationRecord(
                    table.getDeclarationIdentity(field.declaration).id)
                .module,
            table.getDeclarationId(module));
  const auto& method = *cls.getMethods()[0].function;
  EXPECT_EQ(table.getDeclarationRecord(table.getDeclarationId(method)).owner,
            table.getDeclarationId(cls));
  auto fieldId = table.getDeclarationIdentity(field.declaration).id;
  EXPECT_EQ(table.getDeclarationIdentity(field.declaration).id, fieldId);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     reused_tree_supports_independent_sessions) {
  sun::semantic_analysis::PrototypeFacts prototypeFacts;
  auto ast = parse("function f() void {}");
  DeclarationRegistry first;
  DeclarationRegistry second;
  DeclarationIdentityPass(first, prototypeFacts).run(*ast);
  second.registerDeclaration(DeclarationKind::Function, "unrelated");
  EXPECT_NO_THROW(DeclarationIdentityPass(second, prototypeFacts).run(*ast));
  EXPECT_NO_THROW(DeclarationIdentityPass(second, prototypeFacts).run(*ast));
}

TEST(Tooling_Frontend_DeclarationIdentity, reopened_modules_share_identity) {
  sun::semantic_analysis::PrototypeFacts prototypeFacts;
  auto ast = parse(
      "module m { function a() void {} } module m { function b() void {} }");
  DeclarationRegistry table;
  DeclarationIdentityPass(table, prototypeFacts).run(*ast);
  EXPECT_EQ(table.getDeclarationId(*(ast->getBody()[0])),
            table.getDeclarationId(*(ast->getBody()[1])));
}

TEST(Tooling_Frontend_DeclarationIdentity,
     resolved_calls_and_parameters_carry_ids) {
  auto driver = Driver::createForJIT();
  auto result = driver->analyzeString(R"(
    function twice(x: i32) i32 { return x + x; }
    function main() i32 { var value: i32 = 7; return twice(value); }
  )");
  ASSERT_FALSE(result.error.has_value());
  const auto& function =
      static_cast<const FunctionAST&>(*result.ast->getBody()[0]);
  const auto& main = static_cast<const FunctionAST&>(*result.ast->getBody()[1]);
  const auto variableId = result.state->declarationRegistry.getDeclarationId(
      *(main.getBody().getBody()[0]));
  size_t checked = 0;
  std::function<void(const ExprAST&)> visit = [&](const ExprAST& node) {
    if (node.getType() == ASTNodeType::CALL) {
      EXPECT_EQ(result.state->expressions.target(node),
                result.state->declarationRegistry.getDeclarationId(function));
      ++checked;
    }
    if (node.getType() == ASTNodeType::VARIABLE_REFERENCE) {
      const auto& reference =
          static_cast<const sun::ast::VariableReferenceAST&>(node);
      if (reference.getName() == "x") {
        EXPECT_EQ(
            result.state->expressions.target(reference),
            result.state->declarationRegistry.getDeclarationIdentity(function)
                .parameters[0]);
        ++checked;
      }
      if (reference.getName() == "value") {
        EXPECT_EQ(result.state->expressions.target(reference), variableId);
        ++checked;
      }
    }
    forEachChild(node, visit);
  };
  visit(*result.ast);
  EXPECT_EQ(checked, 4u);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     analyzed_snapshots_own_their_session) {
  sun::semantic_analysis::PrototypeFacts prototypeFacts;
  auto driver = Driver::createForJIT();
  auto first = driver->analyzeString("function f() i32 { return 1; }");
  auto second = driver->analyzeString("function f() i32 { return 2; }");
  ASSERT_FALSE(first.error);
  ASSERT_FALSE(second.error);
  ASSERT_TRUE(first.state->types);
  ASSERT_TRUE(second.state->types);
  EXPECT_NE(first.state->types, second.state->types);
  driver.reset();
  const auto& function = *first.ast->getBody()[0];
  EXPECT_EQ(first.state->declarationRegistry
                .getDeclarationRecord(
                    first.state->declarationRegistry.getDeclarationId(function))
                .name,
            "f");
  EXPECT_FALSE(first.state->declarationRegistry.getDeclarationIdentity(function)
                   .session.expired());
  EXPECT_NO_THROW(
      DeclarationIdentityPass(second.state->declarationRegistry, prototypeFacts)
          .run(*first.ast));
}

TEST(Tooling_Frontend_DeclarationIdentity, nominal_types_precede_names) {
  auto ast = parse(R"(
    function work(x: i32) void { class Local {} }
    function work(x: bool) void { class Local {} }
  )");
  SemanticAnalysisState results;
  TypeRegistry& types = *results.types;
  DeclarationIdentityPass(results.declarationRegistry, results.prototypes)
      .run(*ast);
  auto& first = static_cast<FunctionAST&>(*ast->getBody()[0]);
  auto& second = static_cast<FunctionAST&>(*ast->getBody()[1]);
  auto a = results.declarationRegistry.getDeclarationId(
      *(first.getBody().getBody()[0]));
  auto b = results.declarationRegistry.getDeclarationId(
      *(second.getBody().getBody()[0]));
  auto firstType = types.getClass(a);
  auto secondType = types.getClass(b);
  EXPECT_NE(firstType, secondType);
  EXPECT_FALSE(firstType->equals(*secondType));
  EXPECT_EQ(types.getClass(a, {{"work_i32"}, "Local"}), firstType);
  EXPECT_EQ(types.getClass(a), firstType);
  EXPECT_TRUE(firstType->equals(*firstType));
}

TEST(Tooling_Frontend_DeclarationIdentity, nominal_types_distinguish_sessions) {
  SemanticAnalysisState firstResults;
  TypeRegistry& first = *firstResults.types;
  SemanticAnalysisState secondResults;
  TypeRegistry& second = *secondResults.types;
  auto a = firstResults.declarationRegistry.registerDeclaration(
      DeclarationKind::Interface, "Local");
  auto b = secondResults.declarationRegistry.registerDeclaration(
      DeclarationKind::Interface, "Local");
  ASSERT_NE(a, b);
  EXPECT_FALSE(first.getInterface(a)->equals(*second.getInterface(b)));
  auto e = firstResults.declarationRegistry.registerDeclaration(
      DeclarationKind::Enum, "Value");
  auto f = firstResults.declarationRegistry.registerDeclaration(
      DeclarationKind::Enum, "Value");
  EXPECT_FALSE(first.getEnum(e)->equals(*first.getEnum(f)));
  EXPECT_ANY_THROW(first.getClass(a));
  EXPECT_ANY_THROW(first.getEnum(DeclarationId{}));
}

TEST(Tooling_Frontend_DeclarationIdentity,
     generated_function_preparation_belongs_to_pipeline) {
  auto ast = parse("function work(x: i32) i32 { return x; }");
  auto results = std::make_shared<SemanticAnalysisState>();
  auto types = results->types;
  SemanticAnalyzer analyzer(results);
  auto& function = static_cast<FunctionAST&>(*ast->getBody()[0]);
  analyzer.prepareGenerated(function, std::vector<std::string>{}, {});
  EXPECT_EQ(results->prototypes.get(function.getProto()).definitionScope,
            analyzer.context().scope());
  auto id = results->declarationRegistry.getDeclarationId(function);
  ASSERT_TRUE(id);
  auto count = results->declarationRegistry.getDeclarationCount();
  auto info = analyzer.declarations().getFunctionInfo(function);
  EXPECT_EQ(info.declarationId, id);
  EXPECT_EQ(results->declarationRegistry.getDeclarationCount(), count);
  analyzer.prepareGenerated(function, std::vector<std::string>{}, {});
  EXPECT_EQ(results->declarationRegistry.getDeclarationId(function), id);
  EXPECT_EQ(results->declarationRegistry.getDeclarationCount(), count);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     inferred_and_explicit_generic_calls_share_a_target) {
  auto driver = Driver::createForJIT();
  auto result = driver->analyzeString(R"(
    function identity<T>(value: T) T { return value; }
    function main() i32 { return identity(1) + identity<i32>(2); }
  )");
  ASSERT_FALSE(result.error);
  const auto& generic =
      static_cast<const FunctionAST&>(*result.ast->getBody()[0]);
  ASSERT_EQ(result.state->functions
                .instances(
                    result.state->declarationRegistry.getDeclarationId(generic))
                .size(),
            1u);
  const auto target = result.state->declarationRegistry.getDeclarationId(
      *(result.state->functions
            .instances(
                result.state->declarationRegistry.getDeclarationId(generic))
            .begin()
            ->second));
  ASSERT_TRUE(target);
  size_t checked = 0;
  std::function<void(const ExprAST&)> visit = [&](const ExprAST& node) {
    if (node.getType() == ASTNodeType::CALL ||
        node.getType() == ASTNodeType::GENERIC_CALL) {
      EXPECT_EQ(result.state->expressions.target(node), target);
      ++checked;
    }
    forEachChild(node, visit);
  };
  visit(*result.ast->getBody()[1]);
  EXPECT_EQ(checked, 2u);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     generic_interface_templates_use_ids) {
  auto driver = Driver::createForJIT();
  auto result = driver->analyzeString(R"(
    module first { interface Item<T> { method get() T; } }
    module second { interface Item<T> { method get() T; } }
  )");
  ASSERT_FALSE(result.error);
  const auto& first = static_cast<const ModuleAST&>(*result.ast->getBody()[0]);
  const auto& second = static_cast<const ModuleAST&>(*result.ast->getBody()[1]);
  auto firstId = result.state->declarationRegistry.getDeclarationId(
      *(first.getBody().getBody()[0]));
  auto secondId = result.state->declarationRegistry.getDeclarationId(
      *(second.getBody().getBody()[0]));
  auto firstType = result.state->types->getInterface(firstId);
  auto secondType = result.state->types->getInterface(secondId);
  EXPECT_NE(firstType, secondType);
  EXPECT_FALSE(firstType->equals(*secondType));
  EXPECT_EQ(firstType->getDeclarationId(), firstId);
  EXPECT_EQ(secondType->getDeclarationId(), secondId);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     specialization_keys_distinguish_nominal_arguments_and_templates) {
  SemanticAnalysisState results;
  TypeRegistry& types = *results.types;
  auto templateId = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Box");
  auto otherTemplate = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Box");
  auto first = types.getClass(results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Local"));
  auto second = types.getClass(results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Local"));
  SpecializationKey key{templateId, {}, {first}, std::nullopt};
  auto instance = types.specialize(key);
  EXPECT_EQ(types.specialize(key), instance);
  EXPECT_NE(types.specialize({templateId, {}, {second}, std::nullopt}),
            instance);
  EXPECT_NE(types.specialize({otherTemplate, {}, {first}, std::nullopt}),
            instance);
  ASSERT_TRUE(results.declarationRegistry.getSourceDeclaration(instance)
                  .specialization);
  EXPECT_EQ(results.declarationRegistry.getSourceDeclaration(instance)
                .specialization->source,
            templateId);
  first->addField("recursive", Types::Reference(first));
  EXPECT_EQ(types.specialize(key), instance);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     specialization_keys_compare_structure_and_variadic_packs) {
  SemanticAnalysisState results;
  TypeRegistry& types = *results.types;
  auto source = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Function, "work");
  auto owner = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Owner");
  SpecializationKey key{
      source, {}, {Types::Reference(Types::Int32())}, std::nullopt};
  auto instance = types.specialize(key);
  SpecializationKey equal{
      source, {}, {Types::Reference(Types::Int32())}, std::nullopt};
  EXPECT_EQ(types.specialize(equal), instance);
  EXPECT_EQ(sun::semantic_analysis::SpecializationKeyHash{}(key),
            sun::semantic_analysis::SpecializationKeyHash{}(equal));
  equal.arguments = {Types::Reference(Types::Int32(), false)};
  EXPECT_NE(types.specialize(equal), instance);
  equal = key;
  equal.enclosing = owner;
  auto owned = types.specialize(equal);
  EXPECT_NE(owned, instance);
  EXPECT_EQ(results.declarationRegistry.getDeclarationRecord(owned).owner,
            owner);
  equal = key;
  equal.variadic = std::vector<sun::types::TypePtr>{};
  auto emptyPack = types.specialize(equal);
  EXPECT_NE(emptyPack, instance);
  equal.variadic = std::vector<sun::types::TypePtr>{Types::Int32()};
  EXPECT_NE(types.specialize(equal), emptyPack);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     specialized_members_belong_to_the_concrete_class) {
  auto driver = Driver::createForJIT();
  auto result = driver->analyzeString(R"(
    class Box<T> { var value: T; init(value: T) { this.value = value; } }
    function main() i32 { var box = Box<i32>(7); return box.value; }
  )");
  ASSERT_FALSE(result.error);
  const auto& generic =
      static_cast<const ClassDefinitionAST&>(*result.ast->getBody()[0]);
  ASSERT_EQ(result.state->classes
                .instances(
                    result.state->declarationRegistry.getDeclarationId(generic))
                .size(),
            1u);
  const auto& [id, instance] =
      *result.state->classes
           .instances(
               result.state->declarationRegistry.getDeclarationId(generic))
           .begin();
  EXPECT_EQ(result.state->declarationRegistry.getDeclarationId(*(instance)),
            id);
  EXPECT_EQ(result.state->types->getClass(id)->getDeclarationId(), id);
  ASSERT_TRUE(result.semantic);
  ASSERT_TRUE(result.semantic->declarations().get(id).specialization);
  EXPECT_EQ(result.semantic->declarations().get(id).specialization->origin,
            result.state->declarationRegistry.getDeclarationId(generic));
  EXPECT_EQ(result.state->declarationRegistry.getSourceDeclaration(id)
                .specialization->source,
            result.state->declarationRegistry.getDeclarationId(generic));
  for (const auto& method : instance->getMethods()) {
    EXPECT_EQ(result.state->declarationRegistry
                  .getDeclarationRecord(
                      result.state->declarationRegistry.getDeclarationId(
                          *(method.function)))
                  .owner,
              id);
  }
  for (const auto& field : instance->getFields()) {
    EXPECT_EQ(
        result.state->declarationRegistry
            .getDeclarationRecord(result.state->declarationRegistry
                                      .getDeclarationIdentity(field.declaration)
                                      .id)
            .owner,
        id);
  }
}

TEST(Tooling_Frontend_DeclarationIdentity,
     recursive_generic_types_reuse_the_allocated_instance) {
  auto driver = Driver::createForJIT();
  auto result = driver->analyzeString(R"(
    class Node<T> { var next: raw_ptr<Node<T>>; }
    function inspect(node: ref Node<i32>) void {}
  )");
  ASSERT_FALSE(result.error);
  const auto& generic =
      static_cast<const ClassDefinitionAST&>(*result.ast->getBody()[0]);
  ASSERT_EQ(result.state->classes
                .instances(
                    result.state->declarationRegistry.getDeclarationId(generic))
                .size(),
            1u);
  const auto id =
      result.state->classes
          .instances(
              result.state->declarationRegistry.getDeclarationId(generic))
          .begin()
          ->first;
  auto type = result.state->types->getClass(id);
  ASSERT_EQ(type->getFields().size(), 1u);
  auto next = std::static_pointer_cast<sun::types::RawPointerType>(
      type->getFields()[0].type);
  EXPECT_EQ(next->getPointeeType(), type);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     interface_conformance_uses_session_ids) {
  SemanticAnalysisState results;
  TypeRegistry& types = *results.types;
  auto first =
      types.getInterface(results.declarationRegistry.registerDeclaration(
          DeclarationKind::Interface, "Readable"));
  auto second =
      types.getInterface(results.declarationRegistry.registerDeclaration(
          DeclarationKind::Interface, "Readable"));
  auto implementation =
      types.getClass(results.declarationRegistry.registerDeclaration(
          DeclarationKind::Class, "Value"));
  implementation->addImplementedInterface(*first);
  EXPECT_TRUE(implementation->implementsInterface(*first));
  EXPECT_FALSE(implementation->implementsInterface(*second));
  first->setQualifiedName({{"renamed"}, "Readable"});
  EXPECT_TRUE(implementation->convertibleToInterface(*first));
  implementation->markStaticOnlyInterface(*first);
  EXPECT_FALSE(implementation->convertibleToInterface(*first));
  EXPECT_TRUE(implementation->implementsInterface(*first));
  SemanticAnalysisState otherResults;
  TypeRegistry& other = *otherResults.types;
  auto foreign =
      other.getInterface(otherResults.declarationRegistry.registerDeclaration(
          DeclarationKind::Interface, "Readable"));
  ASSERT_NE(first->getDeclarationId(), foreign->getDeclarationId());
  EXPECT_FALSE(implementation->implementsInterface(*foreign));
  EXPECT_ANY_THROW(implementation->addImplementedInterface(*foreign));
}

TEST(Tooling_Frontend_DeclarationIdentity,
     abstract_arguments_use_binder_identity) {
  SemanticAnalysisState results;
  TypeRegistry& types = *results.types;
  sun::ast::TypeParameter parameter("T");
  auto a = results.declarationRegistry.registerDeclaration(
      DeclarationKind::TypeParameter, "T");
  auto b = results.declarationRegistry.registerDeclaration(
      DeclarationKind::TypeParameter, "T");
  auto first = sun::semantic_analysis::makeTypeParameter(
      parameter, results.declarationRegistry, a);
  auto repeated = sun::semantic_analysis::makeTypeParameter(
      parameter, results.declarationRegistry, a);
  auto second = sun::semantic_analysis::makeTypeParameter(
      parameter, results.declarationRegistry, b);
  EXPECT_TRUE(first->equals(*repeated));
  EXPECT_FALSE(first->equals(*second));
  auto source = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Box");
  auto instance = types.specialize({source, {}, {first}, std::nullopt});
  EXPECT_EQ(instance, types.specialize({source, {}, {repeated}, std::nullopt}));
  EXPECT_NE(instance, types.specialize({source, {}, {second}, std::nullopt}));
  auto projection =
      static_cast<const sun::types::TypeParameterType&>(*first).project(
          sun::types::TypeProjection::ReturnType);
  auto repeatedProjection =
      static_cast<const sun::types::TypeParameterType&>(*repeated).project(
          sun::types::TypeProjection::ReturnType);
  EXPECT_TRUE(projection->equals(*repeatedProjection));
  EXPECT_FALSE(projection->equals(*first));
}

TEST(Tooling_Frontend_DeclarationIdentity,
     generated_binders_retain_their_source) {
  sun::semantic_analysis::PrototypeFacts prototypeFacts;
  auto ast = parse(R"(
    function outer<T>(value: T) T {
      class Local { var field: i32; }
      var copy = value;
      return copy;
    }
  )");
  DeclarationRegistry table;
  DeclarationIdentityPass pass(table, prototypeFacts);
  pass.run(*ast);
  const auto& source = static_cast<const FunctionAST&>(*ast->getBody()[0]);
  auto clone = source.clone();
  pass.run(*clone, {}, {}, &source);
  const auto& generated = static_cast<const FunctionAST&>(*clone);
  EXPECT_EQ(
      table.getSourceDeclaration(table.getDeclarationId(generated)).origin,
      table.getDeclarationId(source));
  EXPECT_EQ(table
                .getSourceDeclaration(
                    table.getDeclarationIdentity(generated).parameters[0])
                .origin,
            table.getDeclarationIdentity(source).parameters[0]);
  EXPECT_EQ(table
                .getSourceDeclaration(
                    table.getDeclarationIdentity(generated).typeParameters[0])
                .origin,
            table.getDeclarationIdentity(source).typeParameters[0]);
  auto& local =
      static_cast<const ClassDefinitionAST&>(*generated.getBody().getBody()[0]);
  auto& originalLocal =
      static_cast<const ClassDefinitionAST&>(*source.getBody().getBody()[0]);
  EXPECT_EQ(table.getDeclarationRecord(table.getDeclarationId(local)).owner,
            table.getDeclarationId(generated));
  EXPECT_EQ(table.getSourceDeclaration(table.getDeclarationId(local)).origin,
            table.getDeclarationId(originalLocal));
  EXPECT_EQ(
      table
          .getSourceDeclaration(
              table.getDeclarationIdentity(local.getFields()[0].declaration).id)
          .origin,
      table.getDeclarationIdentity(originalLocal.getFields()[0].declaration)
          .id);
  auto size = table.getDeclarationCount();
  pass.run(*clone, {}, {}, &source);
  EXPECT_EQ(table.getDeclarationCount(), size);
}

/** Template identity and method scopes survive renamed instances and callers. */
TEST(Tooling_Frontend_DeclarationIdentity,
     resolved_generic_templates_ignore_names_and_request_scope) {
  auto ast = parse(R"(
    module first { public class Box<T> { method echo<U>(value: U) U { return value; } } }
    module second { class Box<T> {} }
    function use(value: ref first.Box<i32>) void {}
  )");
  auto results = std::make_shared<SemanticAnalysisState>();
  auto types = results->types;
  SemanticAnalyzer analyzer(results);
  analyzer.analyzeProgram(*ast, std::string(64, 'f'));
  const auto& first = static_cast<const ModuleAST&>(*ast->getBody()[0]);
  const auto& generic =
      static_cast<const ClassDefinitionAST&>(*first.getBody().getBody()[0]);
  ASSERT_EQ(
      results->classes
          .instances(results->declarationRegistry.getDeclarationId(generic))
          .size(),
      1u);
  auto instance = types->getClass(
      results->classes
          .instances(results->declarationRegistry.getDeclarationId(generic))
          .begin()
          ->first);
  instance->setGenericQualifiedName({{"second"}, "Box"});
  instance->setQualifiedName({{"second"}, "Box"});
  analyzer.context().enterModuleScope("second");
  auto* info = analyzer.generics().lookupGenericClassOf(*instance);
  ASSERT_NE(info, nullptr);
  EXPECT_EQ(info->AST, &generic);
  auto* method = analyzer.generics().findGenericMethodAST(instance.get(), "echo");
  ASSERT_NE(method, nullptr);
  auto* scope = results->prototypes.get(method->getProto()).definitionScope;
  ASSERT_NE(scope, nullptr);
  EXPECT_EQ(scope->parent, SemanticContext::definitionScopeOf(*info));
  auto unknown =
      types->getClass(results->declarationRegistry.registerDeclaration(
          DeclarationKind::Class, "Box"));
  unknown->setQualifiedName({{"first"}, "Box"});
  EXPECT_EQ(analyzer.generics().lookupGenericClassOf(*unknown), nullptr);
  analyzer.context().exitScope();
}

TEST(Tooling_Frontend_DeclarationIdentity,
     resolved_local_generic_definitions_survive_closed_scopes) {
  auto ast = parse(R"(
    function first() void { class Local { method echo<T>(x: T) T { return x; } } }
    function second() void { class Local { method echo<T>(x: T) T { return x; } } }
  )");
  auto results = std::make_shared<SemanticAnalysisState>();
  auto types = results->types;
  SemanticAnalyzer analyzer(results);
  analyzer.analyzeProgram(*ast, std::string(64, 'f'));
  for (const auto& declaration : ast->getBody()) {
    const auto& function = static_cast<const FunctionAST&>(*declaration);
    const auto& local = static_cast<const ClassDefinitionAST&>(
        *function.getBody().getBody()[0]);
    auto type =
        types->getClass(results->declarationRegistry.getDeclarationId(local));
    type->setQualifiedName({{}, "unrelated"});
    auto* info = analyzer.generics().lookupGenericClassOf(*type);
    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->AST, &local);
    EXPECT_EQ(analyzer.generics().findGenericMethodAST(type.get(), "echo"),
              local.getMethods()[0].function.get());
  }
}

TEST(Tooling_Frontend_DeclarationIdentity,
     enum_variants_retain_concrete_owners_and_source_origins) {
  auto driver = Driver::createForJIT();
  auto result = driver->analyzeString(R"(
    enum Color { Red, Blue }
    enum Choice<T> { Some(T), None }
    function integer(value: Choice<i32>) void {}
    function boolean(value: Choice<bool>) void {}
  )");
  ASSERT_FALSE(result.error);
  const auto& plain = static_cast<const sun::ast::EnumDefinitionAST&>(
      *result.ast->getBody()[0]);
  auto plainType = result.state->types->getEnum(
      result.state->declarationRegistry.getDeclarationId(plain));
  for (size_t i = 0; i < plain.getVariants().size(); ++i) {
    EXPECT_EQ(plainType->getVariants()[i].declarationId,
              result.state->declarationRegistry
                  .getDeclarationIdentity(plain.getVariants()[i].declaration)
                  .id);
  }
  const auto& generic = static_cast<const sun::ast::EnumDefinitionAST&>(
      *result.ast->getBody()[1]);
  size_t instances = 0;
  std::set<DeclarationId> variants;
  for (const auto id : result.state->declarationRegistry.getDeclarationIds()) {
    const auto& instance =
        result.state->declarationRegistry.getDeclarationRecord(id);
    if (!result.state->declarationRegistry.getSourceDeclaration(id)
             .specialization ||
        result.state->declarationRegistry.getSourceDeclaration(id)
                .specialization->source !=
            result.state->declarationRegistry.getDeclarationId(generic)) {
      continue;
    }
    ++instances;
    const auto type = result.state->types->getEnum(id);
    for (size_t i = 0; i < type->getVariants().size(); ++i) {
      auto variantId = type->getVariants()[i].declarationId;
      EXPECT_TRUE(variants.insert(variantId).second);
      const auto& record =
          result.state->declarationRegistry.getDeclarationRecord(variantId);
      EXPECT_EQ(record.owner, id);
      EXPECT_EQ(
          result.state->declarationRegistry.getSourceDeclaration(variantId)
              .origin,
          result.state->declarationRegistry
              .getDeclarationIdentity(generic.getVariants()[i].declaration)
              .id);
    }
  }
  EXPECT_EQ(instances, 2u);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     cloned_method_lifetimes_retain_their_source_binder) {
  sun::semantic_analysis::PrototypeFacts prototypeFacts;
  auto ast = parse(R"(
    class Box<T> {
      method apply<'a, U>(callback: <'a>(U) => U, value: U) U {
        return callback(value);
      }
    }
  )");
  DeclarationRegistry table;
  DeclarationIdentityPass pass(table, prototypeFacts);
  pass.run(*ast);
  const auto& original =
      static_cast<const ClassDefinitionAST&>(*ast->getBody()[0]);
  auto clone = original.clone();
  pass.run(*clone, {}, {}, &original);
  const auto& instance = static_cast<const ClassDefinitionAST&>(*clone);
  const auto& sourceMethod = *original.getMethods()[0].function;
  const auto& method = *instance.getMethods()[0].function;
  ASSERT_EQ(table.getDeclarationIdentity(method).lifetimeParameters.size(), 1u);
  auto lifetime = table.getDeclarationIdentity(method).lifetimeParameters[0];
  EXPECT_EQ(table.getDeclarationRecord(lifetime).owner,
            table.getDeclarationId(method));
  EXPECT_EQ(table.getSourceDeclaration(lifetime).origin,
            table.getDeclarationIdentity(sourceMethod).lifetimeParameters[0]);
  EXPECT_EQ(table.getDeclarationRecord(table.getDeclarationId(method)).owner,
            table.getDeclarationId(instance));
}

TEST(Tooling_Frontend_DeclarationIdentity, captures_follow_analysis_lifetime) {
  auto driver = Driver::createForJIT();
  const std::string source = R"(
    function main() i32 {
      var value: i32 = 7;
      var read = [const ref value]() => i32 { return value; };
      return read();
    }
  )";
  auto first = driver->analyzeString(source);
  ASSERT_FALSE(first.error);
  const LambdaAST* lambda = nullptr;
  std::function<void(const ExprAST&)> visit = [&](const ExprAST& node) {
    if (node.getType() == ASTNodeType::LAMBDA) {
      lambda = &static_cast<const LambdaAST&>(node);
    }
    forEachChild(node, visit);
  };
  visit(*first.ast);
  ASSERT_NE(lambda, nullptr);
  const auto& proto = lambda->getProto();
  ASSERT_EQ(first.state->prototypes.get(proto).getCaptures().size(), 1u);
  const auto capture = first.state->prototypes.get(proto).getCaptures()[0];
  const auto id = first.state->declarationRegistry.getDeclarationId(*(lambda));
  EXPECT_EQ(first.state->declarationRegistry
                .getDeclarationRecord(capture.declarationId)
                .name,
            "value");
  EXPECT_TRUE(capture.type->equals(*Types::Int32()));

  auto clone = lambda->clone();
  const auto& cloned = static_cast<const LambdaAST&>(*clone).getProto();
  EXPECT_FALSE(first.state->prototypes.get(cloned).hasClosure());
  EXPECT_EQ(cloned.getRefCaptureNames(), proto.getRefCaptureNames());
  EXPECT_EQ(cloned.getConstRefCaptureNames(), proto.getConstRefCaptureNames());

  auto second = driver->analyzeString(source);
  ASSERT_FALSE(second.error);
  driver.reset();
  EXPECT_EQ(first.state->prototypes.get(proto).getCaptures()[0].declarationId,
            capture.declarationId);
  EXPECT_EQ(first.state->declarationRegistry
                .getDeclarationRecord(capture.declarationId)
                .name,
            "value");
  EXPECT_FALSE(first.state->declarationRegistry.getDeclarationIdentity(proto)
                   .session.expired());
  EXPECT_NE(first.state->types, second.state->types);

  first.state->prototypes.erase(proto);
  EXPECT_EQ(first.state->declarationRegistry.getDeclarationId(*(lambda)), id);
  EXPECT_FALSE(first.state->prototypes.get(proto).hasClosure());
  EXPECT_FALSE(first.state->prototypes.get(proto).hasRefCaptures());
  EXPECT_EQ(proto.getConstRefCaptureNames(), std::vector<std::string>{"value"});

  visit(*second.ast);
  ASSERT_EQ(
      second.state->prototypes.get(lambda->getProto()).getCaptures().size(),
      1u);
  second.state->prototypes.erase(lambda->getProto());
  EXPECT_TRUE(second.state->declarationRegistry.getDeclarationId(*(lambda)));
  EXPECT_FALSE(second.state->prototypes.get(lambda->getProto()).hasClosure());
  EXPECT_EQ(lambda->getProto().getConstRefCaptureNames(),
            std::vector<std::string>{"value"});
}

TEST(Tooling_Frontend_DeclarationIdentity,
     vtables_distinguish_ids_and_sessions) {
  const std::string source = R"(
    /** Provides the first interface identity. */
    module a { public interface View {} }
    /** Provides a distinct interface with the same unqualified name. */
    module b { public interface View {} }
    /** Implements both independently selected interfaces. */
    class Box implements a.View, b.View {}
  )";
  auto driver = sun::driver::Driver::createForAOT();
  auto analyzed = driver->analyzeString(source);
  ASSERT_FALSE(analyzed.error);
  ASSERT_TRUE(analyzed.semantic);
  sun::borrow_checker::BorrowChecker().check(*analyzed.semantic);
  auto checked = std::move(analyzed.semantic);
  using namespace sun::semantic_analysis::program;
  TypeId cls;
  std::vector<TypeId> interfaces;
  for (auto id : checked->declarations().ids()) {
    const auto& declaration = checked->declarations().get(id);
    if (declaration.name == "Box") {
      cls = declaration.getType();
    }
    if (declaration.getKind() ==
        sun::semantic_analysis::program::DeclarationKind::Interface) {
      interfaces.push_back(declaration.getType());
    }
  }
  ASSERT_TRUE(cls);
  ASSERT_EQ(interfaces.size(), 2u);
  sun::codegen::CodegenContext context("vtable_identity", nullptr);
  sun::codegen::CodegenVisitor gen(context);
  gen.state().activeProgram = checked.get();
  auto& classes = gen.classGenerator();
  auto* firstTable = classes.getOrCreateInterfaceVtable(cls, interfaces[0]);
  auto* secondTable = classes.getOrCreateInterfaceVtable(cls, interfaces[1]);
  EXPECT_NE(firstTable, secondTable);
  EXPECT_EQ(firstTable, classes.getOrCreateInterfaceVtable(cls, interfaces[0]));

  auto foreign = driver->analyzeString(source);
  ASSERT_FALSE(foreign.error);
  TypeId foreignClass, foreignInterface;
  for (auto id : foreign.semantic->declarations().ids()) {
    const auto& declaration = foreign.semantic->declarations().get(id);
    if (declaration.name == "Box") {
      foreignClass = declaration.getType();
    }
    if (declaration.getKind() ==
        sun::semantic_analysis::program::DeclarationKind::Interface) {
      foreignInterface = declaration.getType();
    }
  }
  EXPECT_ANY_THROW(
      classes.getOrCreateInterfaceVtable(foreignClass, interfaces[0]));
  EXPECT_ANY_THROW(classes.getOrCreateInterfaceVtable(cls, foreignInterface));
}

TEST(Tooling_Frontend_DeclarationIdentity,
     resolved_enum_and_interface_templates_survive_closed_scopes) {
  auto ast = parse(R"(
    function define() void {
      enum Choice<T> { Some(T), None }
      interface View<T> { method get() T; }
    }
  )");
  auto results = std::make_shared<SemanticAnalysisState>();
  auto types = results->types;
  SemanticAnalyzer analyzer(results);
  analyzer.analyzeProgram(*ast, std::string(64, 'f'));
  const auto& function = static_cast<const FunctionAST&>(*ast->getBody()[0]);
  const auto& enumeration = *function.getBody().getBody()[0];
  const auto& interface = *function.getBody().getBody()[1];
  auto* enumInfo = analyzer.context().lookupGenericEnum(
      results->declarationRegistry.getDeclarationId(enumeration));
  auto* interfaceInfo = analyzer.context().lookupGenericInterface(
      results->declarationRegistry.getDeclarationId(interface));
  ASSERT_NE(enumInfo, nullptr);
  ASSERT_NE(interfaceInfo, nullptr);
  auto binder = results->declarationRegistry.registerDeclaration(
      DeclarationKind::TypeParameter, "U");
  auto argument = Types::TypeParameter(
      "U", {}, binder, results->declarationRegistry.getSessionIdentity());
  auto abstractEnum =
      analyzer.generics().instantiateGenericEnum(*enumInfo, {argument});
  auto abstractInterface = analyzer.generics().instantiateGenericInterface(
      *interfaceInfo, {argument});
  abstractEnum->setGenericQualifiedName({{}, "unrelated"});
  abstractInterface->setGenericQualifiedName({{}, "unrelated"});
  analyzer.context().enterTypeParamScope({"U"}, {Types::Int32()});
  auto concreteEnum =
      analyzer.typeResolver().substituteTypeParameters(abstractEnum);
  auto concreteInterface =
      analyzer.typeResolver().substituteTypeParameters(abstractInterface);
  EXPECT_EQ(concreteEnum, analyzer.generics().instantiateGenericEnum(
                              *enumInfo, {Types::Int32()}));
  EXPECT_EQ(concreteInterface, analyzer.generics().instantiateGenericInterface(
                                   *interfaceInfo, {Types::Int32()}));
  analyzer.context().exitScope();

  auto borrowed = analyzer.generics().instantiateGenericEnum(
      *enumInfo, {Types::Reference(Types::Int32())});
  borrowed->setGenericQualifiedName({{}, "unrelated"});
  EXPECT_EQ(analyzer.typeResolver().createConstView(borrowed),
            analyzer.generics().instantiateGenericEnum(
                *enumInfo, {Types::Reference(Types::Int32(), false)}));
  auto variant = parse("Choice.None;");
  {
    sun::semantic_analysis::SemanticContext::ScopeSwitchGuard scope(
        analyzer.context(), SemanticContext::definitionScopeOf(*enumInfo));
    EXPECT_TRUE(analyzer.enums().tryAnalyzeGenericEnumUnitVariant(
        static_cast<sun::ast::MemberAccessAST&>(*variant->getBody()[0]),
        borrowed));
    EXPECT_EQ(analyzer.context().expressionFacts().get(*variant->getBody()[0]),
              borrowed);
  }
  SemanticAnalysisState foreignResults;
  TypeRegistry& foreign = *foreignResults.types;
  EXPECT_ANY_THROW(
      borrowed->sourceDeclaration(foreignResults.declarationRegistry));
  EXPECT_ANY_THROW(
      abstractInterface->sourceDeclaration(foreignResults.declarationRegistry));
}

TEST(Tooling_Frontend_DeclarationIdentity,
     enum_patterns_do_not_match_shadowed_template_names) {
  auto driver = Driver::createForJIT();
  auto result = driver->analyzeString(R"(
    enum Choice<T> { Some(T), None }
    function main() i32 {
      var item = Choice.Some(7);
      if (true) {
        enum Choice<T> { Some(T), None }
        return match item {
          Choice.Some(value) => value,
          Choice.None => 0
        };
      }
      return 0;
    }
  )");
  ASSERT_TRUE(result.error);
  EXPECT_NE(std::string(result.error->what()).find("Pattern does not match"),
            std::string::npos);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     persistent_source_ordinals_ignore_session_allocations) {
  sun::semantic_analysis::PrototypeFacts prototypeFacts;
  const std::string source = R"(
    public module lib {
      public function work<T>(value: T) i32 {
        class Local { var n: i32; }
        return 1;
      }
    }
  )";
  auto first = parse(source), second = parse(source);
  DeclarationRegistry a, b;
  b.registerDeclaration(DeclarationKind::Variable, "unrelated");
  DeclarationIdentityPass(a, prototypeFacts).run(*first);
  DeclarationIdentityPass(b, prototypeFacts).run(*second);
  PersistentDeclarationId::assignOriginals(*first, a, std::string(64, 'a'));
  PersistentDeclarationId::assignOriginals(*second, b, std::string(64, 'a'));
  for (auto id : a.getDeclarationIds()) {
    const auto key = PersistentDeclarationId::fromDeclaration(id, a);
    const auto imported = b.findDeclarationByPersistentId(key);
    ASSERT_TRUE(imported);
    EXPECT_NE(imported, id);
    EXPECT_EQ(a.getDeclarationRecord(id).name,
              b.getDeclarationRecord(imported).name);
  }
}

TEST(Tooling_Frontend_DeclarationIdentity,
     imported_declarations_support_independent_sessions_but_not_cloning) {
  sun::semantic_analysis::PrototypeFacts prototypeFacts;
  auto source = parse("function work<T>(value: T) i32 { return 1; }");
  DeclarationRegistry original;
  DeclarationIdentityPass(original, prototypeFacts).run(*source);
  PersistentDeclarationId::assignOriginals(*source, original,
                                           std::string(64, 'a'));
  sun::serialization::ASTSerializer serializer({.declarations = &original});
  sun::serialization::ASTDeserializer deserializer(
      {.import_declarations = true});
  auto imported = deserializer.deserialize(serializer.serialize(*source));
  std::vector<sun::semantic_analysis::LibraryDeclarationRecord> records;
  auto key = [&](DeclarationId id) {
    return id ? PersistentDeclarationId::fromDeclaration(id, original)
                    .encoding()
              : std::string{};
  };
  for (auto id : original.getDeclarationIds()) {
    const auto& record = original.getDeclarationRecord(id);
    records.push_back({key(id),
                       static_cast<uint32_t>(original.getSourceKind(id)),
                       record.name, key(record.owner), key(record.module)});
  }
  DeclarationRegistry first;
  first.importLibraryDeclarationRecords(records);
  DeclarationIdentityPass(first, prototypeFacts).run(*imported);
  auto& function =
      *static_cast<sun::ast::BlockExprAST&>(*imported).getBody()[0];
  const auto persistent = PersistentDeclarationId::fromDeclaration(
      first.getDeclarationId(function), first);
  const auto oldId = first.getDeclarationId(function);
  ASSERT_TRUE(function.sourceDeclaration().imported);
  DeclarationRegistry second;
  second.registerDeclaration(DeclarationKind::Variable, "unrelated");
  second.importLibraryDeclarationRecords(records);
  DeclarationIdentityPass(second, prototypeFacts).run(*imported);
  EXPECT_NE(second.getDeclarationId(function), oldId);
  EXPECT_EQ(PersistentDeclarationId::fromDeclaration(
                second.getDeclarationId(function), second),
            persistent);
  auto clone = function.clone();
  EXPECT_FALSE(second.getDeclarationId(*(clone)));
  EXPECT_FALSE(clone->sourceDeclaration().imported);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     visibility_follows_module_ids_instead_of_qualified_names) {
  SemanticAnalysisState results;
  TypeRegistry& types = *results.types;
  auto& table = results.declarationRegistry;
  auto library = table.getOrCreateModule("library");
  auto child = table.getOrCreateModule("nested", library);
  auto unrelated = table.getOrCreateModule("unrelated");
  auto source = table.registerDeclaration(DeclarationKind::Class, "Box",
                                          library, library);
  auto type = types.getClass(source, {{"unrelated", "SomeClass"}, "Renamed"});
  auto& field = type->addField("hidden", Types::Int32());
  field.visibility = sun::semantic_analysis::Visibility::Private;
  const auto item = sun::semantic_analysis::fieldRef(*type, field);
  EXPECT_TRUE(sun::semantic_analysis::isAccessible(library, item, table));
  EXPECT_TRUE(sun::semantic_analysis::isAccessible(child, item, table));
  EXPECT_FALSE(sun::semantic_analysis::isAccessible(unrelated, item, table));
  EXPECT_FALSE(sun::semantic_analysis::isAccessible({}, item, table));
  EXPECT_NE(sun::semantic_analysis::denialMessage(item, table)
                .find("module 'library'"),
            std::string::npos);

  auto instance =
      types.specialize({source, {}, {Types::Int32()}, std::nullopt});
  auto specialized = types.getClass(instance, {{"alias"}, "Box_i32"});
  auto& specializedField = specialized->addField("hidden", Types::Int32());
  specializedField.visibility = sun::semantic_analysis::Visibility::Private;
  const auto specializedItem =
      sun::semantic_analysis::fieldRef(*specialized, specializedField);
  EXPECT_EQ(table.getDeclarationRecord(instance).module, library);
  EXPECT_TRUE(
      sun::semantic_analysis::isAccessible(child, specializedItem, table));
  EXPECT_FALSE(
      sun::semantic_analysis::isAccessible(unrelated, specializedItem, table));
}

TEST(Tooling_Frontend_DeclarationIdentity,
     overload_keys_use_exact_type_identity) {
  SemanticAnalysisState results;
  TypeRegistry& types = *results.types;
  auto firstId = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Same");
  auto secondId = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Same");
  auto first = types.getClass(firstId, {{}, "Same"});
  auto second = types.getClass(secondId, {{}, "Same"});
  std::unordered_map<CallableSignature, int,
                     sun::semantic_analysis::CallableSignatureHash>
      keys;
  keys.emplace(CallableSignature{"accept", {first}}, 1);
  keys.emplace(CallableSignature{"accept", {second}}, 2);
  first->setQualifiedName({{"renamed"}, "Display"});
  EXPECT_EQ(keys.size(), 2u);
  EXPECT_EQ(keys.at(CallableSignature{"accept", {first}}), 1);
  EXPECT_EQ(keys.at(CallableSignature{"accept", {second}}), 2);
  EXPECT_FALSE(
      (CallableSignature{"accept", {Types::RawPointer(Types::Int32())}} ==
       CallableSignature{"accept", {Types::RawPointer(Types::Void())}}));
}

/** Return conversions belong to the session and can be explicitly cleared. */
TEST(Tooling_Frontend_DeclarationIdentity, return_target_is_computed_metadata) {
  sun::ast::ReturnExprAST node;
  sun::semantic_analysis::ExpressionFacts facts;
  EXPECT_FALSE(facts.returnTarget(node));
  facts.setReturnTarget(node, Types::Int32());
  EXPECT_EQ(facts.returnTarget(node), Types::Int32());
  facts.clearTree(node);
  EXPECT_FALSE(facts.returnTarget(node));
  sun::semantic_analysis::ExpressionFacts independent;
  facts.setReturnTarget(node, Types::Int32());
  EXPECT_FALSE(independent.returnTarget(node));
}

/** A source variable keeps its identity in published declarations and storage.
 */
TEST(Tooling_Frontend_DeclarationIdentity,
     publication_preserves_variable_identity) {
  auto driver = Driver::createForJIT();
  auto analyzed = driver->analyzeString(R"(
    /** Initialize and read a local value. */
    function main() i32 { var x: i32 = 40; return x + 2; }
  )");
  ASSERT_FALSE(analyzed.error);
  ASSERT_TRUE(analyzed.semantic);
  const auto& function =
      static_cast<const FunctionAST&>(*analyzed.ast->getBody()[0]);
  const auto& variable = *function.getBody().getBody()[0];
  const auto id =
      analyzed.state->declarationRegistry.getDeclarationId(variable);
  EXPECT_EQ(analyzed.semantic->declarations().get(id).name, "x");
  bool found = false;
  for (auto nodeId : analyzed.semantic->tree().ids()) {
    if (const auto* storage =
            dynamic_cast<const sun::semantic_analysis::program::StorageNode*>(
                &analyzed.semantic->tree().node(nodeId));
        storage && storage->declaration == id) {
      found = true;
    }
  }
  EXPECT_TRUE(found);
}

/** Separate frontend sessions reject each other's identities despite equal
 * sizes. */
TEST(Tooling_Frontend_DeclarationIdentity,
     independent_tables_reject_foreign_identity) {
  DeclarationRegistry first, second;
  const auto a = first.registerDeclaration(DeclarationKind::Variable, "x");
  const auto b = second.registerDeclaration(DeclarationKind::Variable, "x");
  EXPECT_NE(a, b);
  EXPECT_ANY_THROW(first.getDeclarationRecord(b));
  EXPECT_ANY_THROW(second.getDeclarationRecord(a));
}
