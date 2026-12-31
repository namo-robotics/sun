#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../../support/analysis_construction.h"
#include "ast/ast_children.h"
#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/exception_ast.h"
#include "ast/function_ast.h"
#include "ast/lambda_ast.h"
#include "ast/member_access_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/return_expr_ast.h"
#include "ast/source_file_ast.h"
#include "ast/variable_reference_ast.h"
#include "borrow_checker/borrow_checker.h"
#include "codegen/codegen.h"
#include "codegen/codegen_visitor.h"
#include "driver/driver.h"
#include "parsing/parser.h"
#include "semantic_analysis/access_checker.h"
#include "semantic_analysis/analysis_context.h"
#include "semantic_analysis/call_analysis/callable_signature.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/passes/declaration_identity_pass.h"
#include "semantic_analysis/passes/import_library_declarations_pass.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/storage_node.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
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
using sun::semantic_analysis::ProgramInterface;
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
using sun::semantic_analysis::AnalysisContext;
using sun::semantic_analysis::SemanticAnalyzer;

/** Keeps test fixtures and helpers local to this source file. */
namespace {

/** Parse syntax without resolving any declaration signatures. */
std::unique_ptr<sun::ast::BlockExprAST> parse(const std::string& source) {
  std::istringstream input(source);
  sun::parsing::Parser parser(input);
  return parser.parseString(source);
}

/** Read declarations from the single source file in a driver fixture. */
const auto& sourceStatements(const Driver::AnalyzedProgram& program) {
  return dynamic_cast<const sun::ast::SourceFileAST&>(
             *program.ast->getBody().at(0))
      .getBody();
}

}  // namespace

TEST(Tooling_Frontend_DeclarationIdentity,
     nested_types_exist_before_signatures) {
  auto ast = parse(R"(
    function work(x: i32) void { class Local {} }
    function work(x: bool) void { class Local {} }
  )");
  sun::semantic_analysis::ProgramInterface tableState;
  auto& table = tableState.declarationRegistry;
  DeclarationIdentityPass pass(tableState);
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
  EXPECT_FALSE(tableState.hasCallableParamTypes(
      tableState.declarationRegistry.getDeclarationId(first.getProto())));
  EXPECT_EQ(table.getDeclarationId(first),
            table.getDeclarationId(first.getProto()));
  auto size = table.getDeclarationCount();
  pass.run(*ast);
  EXPECT_EQ(table.getDeclarationCount(), size);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     independent_sessions_keep_separate_bindings) {
  auto ast = parse("function f(x: i32) i32 { return x; }");
  sun::semantic_analysis::ProgramInterface tableState;
  auto& table = tableState.declarationRegistry;
  DeclarationIdentityPass(tableState).run(*ast);
  auto& function = static_cast<FunctionAST&>(*ast->getBody()[0]);
  const auto id = table.getDeclarationId(function);
  const auto parameter = table.getSourceParameters(function)[0];
  sun::semantic_analysis::ProgramInterface nextState;
  auto& next = nextState.declarationRegistry;
  DeclarationIdentityPass(nextState).run(*ast);
  EXPECT_TRUE(next.getDeclarationId(function));
  EXPECT_EQ(table.getDeclarationId(function), id);
  EXPECT_EQ(table.getSourceParameters(function)[0], parameter);
  EXPECT_NE(table.getDeclarationId(function), next.getDeclarationId(function));
  EXPECT_EQ(next.getDeclarationCount(), table.getDeclarationCount());
}

TEST(Tooling_Frontend_DeclarationIdentity, cloning_does_not_copy_session_ids) {
  auto ast = parse("function f<T>(x: T) T { class Local {} return x; }");
  sun::semantic_analysis::ProgramInterface tableState;
  auto& table = tableState.declarationRegistry;
  DeclarationIdentityPass pass(tableState);
  pass.run(*ast);
  const auto& original = static_cast<const FunctionAST&>(*ast->getBody()[0]);
  auto clone = original.clone();
  EXPECT_FALSE(table.getDeclarationId(*(clone)));
  pass.run(*clone);
  const auto& copied = static_cast<const FunctionAST&>(*clone);
  EXPECT_NE(table.getDeclarationId(copied), table.getDeclarationId(original));
  EXPECT_NE(table.getDeclarationId(*(copied.getBody().getBody()[0])),
            table.getDeclarationId(*(original.getBody().getBody()[0])));
  EXPECT_NE(table.getSourceParameters(copied)[0],
            table.getSourceParameters(original)[0]);
}

TEST(Tooling_Frontend_DeclarationIdentity, members_retain_module_ownership) {
  auto ast = parse(R"(
    module m {
      class Box<T> { var value: T; method get() T { return this.value; } }
      enum Choice { A, B }
    }
  )");
  sun::semantic_analysis::ProgramInterface tableState;
  auto& table = tableState.declarationRegistry;
  DeclarationIdentityPass(tableState).run(*ast);
  const auto& module = static_cast<const ModuleAST&>(*ast->getBody()[0]);
  const auto& cls =
      static_cast<const ClassDefinitionAST&>(*module.getBody().getBody()[0]);
  const auto& field = cls.getFields()[0];
  EXPECT_EQ(
      table.getDeclarationRecord(table.getDeclarationId(field.declaration))
          .owner,
      table.getDeclarationId(cls));
  EXPECT_EQ(
      table.getDeclarationRecord(table.getDeclarationId(field.declaration))
          .module,
      table.getDeclarationId(module));
  const auto& method = *cls.getMethods()[0].function;
  EXPECT_EQ(table.getDeclarationRecord(table.getDeclarationId(method)).owner,
            table.getDeclarationId(cls));
}

TEST(Tooling_Frontend_DeclarationIdentity,
     reused_tree_supports_independent_sessions) {
  auto ast = parse("function f() void {}");
  sun::semantic_analysis::ProgramInterface firstState;
  sun::semantic_analysis::ProgramInterface secondState;
  auto& second = secondState.declarationRegistry;
  DeclarationIdentityPass(firstState).run(*ast);
  second.registerDeclaration(DeclarationKind::Function, "unrelated");
  EXPECT_NO_THROW(DeclarationIdentityPass(secondState).run(*ast));
  EXPECT_NO_THROW(DeclarationIdentityPass(secondState).run(*ast));
}

TEST(Tooling_Frontend_DeclarationIdentity, reopened_modules_share_identity) {
  auto ast = parse(
      "module m { function a() void {} } module m { function b() void {} }");
  sun::semantic_analysis::ProgramInterface tableState;
  auto& table = tableState.declarationRegistry;
  DeclarationIdentityPass(tableState).run(*ast);
  EXPECT_EQ(table.getDeclarationId(*(ast->getBody()[0])),
            table.getDeclarationId(*(ast->getBody()[1])));
}

TEST(Tooling_Frontend_DeclarationIdentity,
     resolved_calls_and_parameters_carry_ids) {
  auto ast = parse(R"(
    function twice(x: i32) i32 { return x + x; }
    function main() i32 { var value: i32 = 7; return twice(value); }
  )");
  auto state = std::make_shared<sun::semantic_analysis::ProgramInterface>();
  SemanticAnalyzer analyzer(state);
  sun::test::analyzeAndBuild(analyzer, *ast, std::string(64, 'f'));
  const auto& function =
      static_cast<const FunctionAST&>(*ast->getBody()[0]);
  const auto& main = static_cast<const FunctionAST&>(*ast->getBody()[1]);
  const auto variableId = state->declarationRegistry.getDeclarationId(
      *(main.getBody().getBody()[0]));
  size_t checked = 0;
  std::function<void(const ExprAST&)> visit = [&](const ExprAST& node) {
    if (node.getType() == ASTNodeType::CALL) {
      EXPECT_EQ(analyzer.state().expressionFacts().target(node),
                state->declarationRegistry.getDeclarationId(function));
      ++checked;
    }
    if (node.getType() == ASTNodeType::VARIABLE_REFERENCE) {
      const auto& reference =
          static_cast<const sun::ast::VariableReferenceAST&>(node);
      if (reference.getName() == "x") {
        EXPECT_EQ(analyzer.state().expressionFacts().target(reference),
                  state->declarationRegistry.getSourceParameters(function)[0]);
        ++checked;
      }
      if (reference.getName() == "value") {
        EXPECT_EQ(analyzer.state().expressionFacts().target(reference),
                  variableId);
        ++checked;
      }
    }
    forEachChild(node, visit);
  };
  visit(*ast);
  EXPECT_EQ(checked, 4u);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     analyzed_snapshots_own_their_session) {
  auto driver = Driver::createForJIT();
  auto first = driver->analyzeString("function f() i32 { return 1; }");
  auto second = driver->analyzeString("function f() i32 { return 2; }");
  ASSERT_FALSE(first.error);
  ASSERT_FALSE(second.error);
  ASSERT_TRUE(first.programInterface->types);
  ASSERT_TRUE(second.programInterface->types);
  EXPECT_NE(first.programInterface->types, second.programInterface->types);
  driver.reset();
  const auto& function = *sourceStatements(first)[0];
  EXPECT_EQ(
      first.programInterface->declarationRegistry
          .getDeclarationRecord(
              first.programInterface->declarationRegistry.getDeclarationId(
                  function))
          .name,
      "f");
  EXPECT_TRUE(
      first.programInterface->declarationRegistry.getDeclarationId(function));
  EXPECT_NO_THROW(
      DeclarationIdentityPass(*second.programInterface).run(*first.ast));
}

TEST(Tooling_Frontend_DeclarationIdentity, nominal_types_precede_names) {
  auto ast = parse(R"(
    function work(x: i32) void { class Local {} }
    function work(x: bool) void { class Local {} }
  )");
  ProgramInterface results;
  TypeRegistry& types = *results.types;
  DeclarationIdentityPass(results).run(*ast);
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
  EXPECT_EQ(types.bindClassName(a, {{"work_i32"}, "Local"}), firstType);
  EXPECT_EQ(types.getClass(a), firstType);
  EXPECT_TRUE(firstType->equals(*firstType));
}

TEST(Tooling_Frontend_DeclarationIdentity, nominal_types_distinguish_sessions) {
  ProgramInterface firstResults;
  TypeRegistry& first = *firstResults.types;
  ProgramInterface secondResults;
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
  auto results = std::make_shared<ProgramInterface>();
  auto types = results->types;
  SemanticAnalyzer analyzer(results);
  auto& function = static_cast<FunctionAST&>(*ast->getBody()[0]);
  analyzer.prepareGenerated(function, std::vector<std::string>{}, {});
  EXPECT_EQ(results
                ->getDeclarationConstruction(
                    results->declarationRegistry.getDeclarationId(
                        function.getProto()))
                .definitionScope,
            &results->getFileScope(function.getSourceFileId()));
  auto id = results->declarationRegistry.getDeclarationId(function);
  ASSERT_TRUE(id);
  auto count = results->declarationRegistry.getDeclarationCount();
  auto info = analyzer.declarations().resolveCallableInputs(function);
  EXPECT_EQ(info.declarationId, id);
  EXPECT_EQ(results->declarationRegistry.getDeclarationCount(), count);
  analyzer.prepareGenerated(function, std::vector<std::string>{}, {});
  EXPECT_EQ(results->declarationRegistry.getDeclarationId(function), id);
  EXPECT_EQ(results->declarationRegistry.getDeclarationCount(), count);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     inferred_and_explicit_generic_calls_share_a_target) {
  auto ast = parse(R"(
    function identity<T>(value: T) T { return value; }
    function main() i32 { return identity(1) + identity<i32>(2); }
  )");
  auto state = std::make_shared<sun::semantic_analysis::ProgramInterface>();
  SemanticAnalyzer analyzer(state);
  sun::test::analyzeAndBuild(analyzer, *ast, std::string(64, 'f'));
  const auto& generic =
      static_cast<const FunctionAST&>(*ast->getBody()[0]);
  const auto& instances = state->specializer.getFunctionInstances(
      state->declarationRegistry.getDeclarationId(generic));
  ASSERT_EQ(instances.size(), 1u);
  const auto target = state->declarationRegistry.getDeclarationId(
      *instances.begin()->second);
  ASSERT_TRUE(target);
  size_t checked = 0;
  std::function<void(const ExprAST&)> visit = [&](const ExprAST& node) {
    if (node.getType() == ASTNodeType::CALL ||
        node.getType() == ASTNodeType::GENERIC_CALL) {
      EXPECT_EQ(analyzer.state().expressionFacts().target(node), target);
      ++checked;
    }
    forEachChild(node, visit);
  };
  visit(*ast->getBody()[1]);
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
  const auto& first = static_cast<const ModuleAST&>(*sourceStatements(result)[0]);
  const auto& second = static_cast<const ModuleAST&>(*sourceStatements(result)[1]);
  auto firstId = result.programInterface->declarationRegistry.getDeclarationId(
      *(first.getBody().getBody()[0]));
  auto secondId = result.programInterface->declarationRegistry.getDeclarationId(
      *(second.getBody().getBody()[0]));
  auto firstType = result.programInterface->types->getInterface(firstId);
  auto secondType = result.programInterface->types->getInterface(secondId);
  EXPECT_NE(firstType, secondType);
  EXPECT_FALSE(firstType->equals(*secondType));
  EXPECT_EQ(firstType->getDeclarationId(), firstId);
  EXPECT_EQ(secondType->getDeclarationId(), secondId);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     specialization_keys_distinguish_nominal_arguments_and_templates) {
  ProgramInterface results;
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
  auto instance = results.specializer.reserveSpecialization(key);
  EXPECT_EQ(results.specializer.reserveSpecialization(key), instance);
  EXPECT_NE(results.specializer.reserveSpecialization(
                {templateId, {}, {second}, std::nullopt}),
            instance);
  EXPECT_NE(results.specializer.reserveSpecialization(
                {otherTemplate, {}, {first}, std::nullopt}),
            instance);
  ASSERT_TRUE(results.declarationRegistry.isSpecialization(instance));
  EXPECT_EQ(results.declarationRegistry.getSpecializationOrigin(instance),
            templateId);
  first->addField("recursive", Types::Reference(first));
  EXPECT_EQ(results.specializer.reserveSpecialization(key), instance);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     specialization_keys_compare_structure_and_variadic_packs) {
  ProgramInterface results;
  TypeRegistry& types = *results.types;
  auto source = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Function, "work");
  auto owner = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Owner");
  SpecializationKey key{
      source, {}, {Types::Reference(Types::Int32())}, std::nullopt};
  auto instance = results.specializer.reserveSpecialization(key);
  SpecializationKey equal{
      source, {}, {Types::Reference(Types::Int32())}, std::nullopt};
  EXPECT_EQ(results.specializer.reserveSpecialization(equal), instance);
  EXPECT_EQ(sun::semantic_analysis::SpecializationKeyHash{}(key),
            sun::semantic_analysis::SpecializationKeyHash{}(equal));
  equal.arguments = {Types::Reference(Types::Int32(), false)};
  EXPECT_NE(results.specializer.reserveSpecialization(equal), instance);
  equal = key;
  equal.enclosing = owner;
  auto owned = results.specializer.reserveSpecialization(equal);
  EXPECT_NE(owned, instance);
  EXPECT_EQ(results.declarationRegistry.getDeclarationRecord(owned).owner,
            owner);
  equal = key;
  equal.variadic = std::vector<sun::types::TypePtr>{};
  auto emptyPack = results.specializer.reserveSpecialization(equal);
  EXPECT_NE(emptyPack, instance);
  equal.variadic = std::vector<sun::types::TypePtr>{Types::Int32()};
  EXPECT_NE(results.specializer.reserveSpecialization(equal), emptyPack);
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
      static_cast<const ClassDefinitionAST&>(*sourceStatements(result)[0]);
  ASSERT_EQ(result.programInterface->specializer
                .getClassInstances(result.programInterface->declarationRegistry
                                       .getDeclarationId(generic))
                .size(),
            1u);
  const auto instances = result.programInterface->specializer.getClassInstances(
      result.programInterface->declarationRegistry.getDeclarationId(generic));
  const auto& [id, instance] = *instances.begin();
  EXPECT_EQ(result.programInterface->declarationRegistry.getDeclarationId(
                *(instance)),
            id);
  EXPECT_EQ(result.programInterface->types->getClass(id)->getDeclarationId(),
            id);
  ASSERT_TRUE(result.semantic);
  ASSERT_TRUE(
      result.semantic->declarations().getDefinedRecord(id).getSpecialization());
  EXPECT_EQ(
      result.semantic->declarations()
          .getDefinedRecord(id)
          .getSpecialization()
          ->origin,
      result.programInterface->declarationRegistry.getDeclarationId(generic));
  EXPECT_EQ(
      result.programInterface->specializer.getSpecialization(id)->source,
      result.programInterface->declarationRegistry.getDeclarationId(generic));
  for (const auto& method : instance->getMethods()) {
    EXPECT_EQ(
        result.programInterface->declarationRegistry
            .getDeclarationRecord(
                result.programInterface->declarationRegistry.getDeclarationId(
                    *(method.function)))
            .owner,
        id);
  }
  for (const auto& field : instance->getFields()) {
    EXPECT_EQ(
        result.programInterface->declarationRegistry
            .getDeclarationRecord(
                result.programInterface->declarationRegistry.getDeclarationId(
                    field.declaration))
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
      static_cast<const ClassDefinitionAST&>(*sourceStatements(result)[0]);
  ASSERT_EQ(result.programInterface->specializer
                .getClassInstances(result.programInterface->declarationRegistry
                                       .getDeclarationId(generic))
                .size(),
            1u);
  const auto id =
      result.programInterface->specializer
          .getClassInstances(
              result.programInterface->declarationRegistry.getDeclarationId(
                  generic))
          .begin()
          ->first;
  auto type = result.programInterface->types->getClass(id);
  ASSERT_EQ(type->getFields().size(), 1u);
  auto next = std::static_pointer_cast<sun::types::RawPointerType>(
      type->getFields()[0].type);
  EXPECT_EQ(next->getPointeeType(), type);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     interface_conformance_uses_session_ids) {
  ProgramInterface results;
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
  ProgramInterface otherResults;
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
  ProgramInterface results;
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
  auto instance = results.specializer.reserveSpecialization(
      {source, {}, {first}, std::nullopt});
  EXPECT_EQ(instance, results.specializer.reserveSpecialization(
                          {source, {}, {repeated}, std::nullopt}));
  EXPECT_NE(instance, results.specializer.reserveSpecialization(
                          {source, {}, {second}, std::nullopt}));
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
  auto ast = parse(R"(
    function outer<T>(value: T) T {
      class Local { var field: i32; }
      var copy = value;
      return copy;
    }
  )");
  sun::semantic_analysis::ProgramInterface tableState;
  auto& table = tableState.declarationRegistry;
  DeclarationIdentityPass pass(tableState);
  pass.run(*ast);
  const auto& source = static_cast<const FunctionAST&>(*ast->getBody()[0]);
  auto clone = source.clone();
  pass.run(*clone, {}, {}, &source);
  const auto& generated = static_cast<const FunctionAST&>(*clone);
  EXPECT_EQ(table.getDeclarationRecord(table.getDeclarationId(generated))
                .generatedOrigin,
            table.getDeclarationId(source));
  EXPECT_EQ(table.getDeclarationRecord(table.getSourceParameters(generated)[0])
                .generatedOrigin,
            table.getSourceParameters(source)[0]);
  EXPECT_EQ(
      table
          .getDeclarationRecord(
              table.getSourceDeclaration(generated).getTypeParameters()[0])
          .generatedOrigin,
      table.getSourceDeclaration(source).getTypeParameters()[0]);
  auto& local =
      static_cast<const ClassDefinitionAST&>(*generated.getBody().getBody()[0]);
  auto& originalLocal =
      static_cast<const ClassDefinitionAST&>(*source.getBody().getBody()[0]);
  EXPECT_EQ(table.getDeclarationRecord(table.getDeclarationId(local)).owner,
            table.getDeclarationId(generated));
  EXPECT_EQ(
      table.getDeclarationRecord(table.getDeclarationId(local)).generatedOrigin,
      table.getDeclarationId(originalLocal));
  EXPECT_EQ(table
                .getDeclarationRecord(
                    table.getDeclarationId(local.getFields()[0].declaration))
                .generatedOrigin,
            table.getDeclarationId(originalLocal.getFields()[0].declaration));
  auto size = table.getDeclarationCount();
  pass.run(*clone, {}, {}, &source);
  EXPECT_EQ(table.getDeclarationCount(), size);
}

/** Template identity and method scopes survive renamed instances and callers.
 */
TEST(Tooling_Frontend_DeclarationIdentity,
     resolved_generic_templates_ignore_names_and_request_scope) {
  auto ast = parse(R"(
    module first { public class Box<T> { method echo<U>(value: U) U { return value; } } }
    module second { class Box<T> {} }
    function use(value: ref first.Box<i32>) void {}
  )");
  auto results = std::make_shared<ProgramInterface>();
  auto types = results->types;
  SemanticAnalyzer analyzer(results);
  sun::test::analyzeAndBuild(analyzer, *ast, std::string(64, 'f'));
  const auto& first = static_cast<const ModuleAST&>(*ast->getBody()[0]);
  const auto& generic =
      static_cast<const ClassDefinitionAST&>(*first.getBody().getBody()[0]);
  ASSERT_EQ(results->specializer
                .getClassInstances(
                    results->declarationRegistry.getDeclarationId(generic))
                .size(),
            1u);
  auto instance = types->getClass(
      results->specializer
          .getClassInstances(
              results->declarationRegistry.getDeclarationId(generic))
          .begin()
          ->first);
  instance->setGenericQualifiedName({{"second"}, "Box"});
  instance->setQualifiedName({{"second"}, "Box"});
  analyzer.state().enterScope(*analyzer.state().lookupModuleScope("second"));
  const auto templateDeclaration =
      analyzer.generics().lookupGenericClassOf(analyzer, *instance);
  ASSERT_TRUE(templateDeclaration);
  EXPECT_EQ(templateDeclaration,
            results->declarationRegistry.getDeclarationId(generic));
  auto* method = analyzer.generics().findGenericMethodAST(
      analyzer, instance.get(), "echo");
  ASSERT_NE(method, nullptr);
  auto* scope =
      results
          ->getDeclarationConstruction(
              results->declarationRegistry.getDeclarationId(method->getProto()))
          .definitionScope;
  ASSERT_NE(scope, nullptr);
  ASSERT_NE(scope->parent, nullptr);
  EXPECT_EQ(scope->parent->parent,
            results->getDeclarationDefinitionScope(templateDeclaration));
  auto unknown =
      types->getClass(results->declarationRegistry.registerDeclaration(
          DeclarationKind::Class, "Box"));
  unknown->setQualifiedName({{"first"}, "Box"});
  EXPECT_FALSE(analyzer.generics().lookupGenericClassOf(analyzer, *unknown));
  analyzer.state().exitScope();
}

TEST(Tooling_Frontend_DeclarationIdentity,
     resolved_local_generic_definitions_survive_closed_scopes) {
  auto ast = parse(R"(
    function first() void { class Local { method echo<T>(x: T) T { return x; } } }
    function second() void { class Local { method echo<T>(x: T) T { return x; } } }
  )");
  auto results = std::make_shared<ProgramInterface>();
  auto types = results->types;
  SemanticAnalyzer analyzer(results);
  sun::test::analyzeAndBuild(analyzer, *ast, std::string(64, 'f'));
  for (const auto& declaration : ast->getBody()) {
    const auto& function = static_cast<const FunctionAST&>(*declaration);
    const auto& local = static_cast<const ClassDefinitionAST&>(
        *function.getBody().getBody()[0]);
    auto type =
        types->getClass(results->declarationRegistry.getDeclarationId(local));
    type->setQualifiedName({{}, "unrelated"});
    const auto templateDeclaration =
        analyzer.generics().lookupGenericClassOf(analyzer, *type);
    ASSERT_TRUE(templateDeclaration);
    EXPECT_EQ(templateDeclaration,
              results->declarationRegistry.getDeclarationId(local));
    EXPECT_EQ(
        analyzer.generics().findGenericMethodAST(analyzer, type.get(), "echo"),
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
      *sourceStatements(result)[0]);
  auto plainType = result.programInterface->types->getEnum(
      result.programInterface->declarationRegistry.getDeclarationId(plain));
  for (size_t i = 0; i < plain.getVariants().size(); ++i) {
    EXPECT_EQ(plainType->getVariants()[i].declarationId,
              result.programInterface->declarationRegistry.getDeclarationId(
                  plain.getVariants()[i].declaration));
  }
  const auto& generic = static_cast<const sun::ast::EnumDefinitionAST&>(
      *sourceStatements(result)[1]);
  size_t instances = 0;
  std::set<DeclarationId> variants;
  for (const auto id :
       result.programInterface->declarationRegistry.getDeclarationIds()) {
    const auto& instance =
        result.programInterface->declarationRegistry.getDeclarationRecord(id);
    if (!result.programInterface->specializer.getSpecialization(id) ||
        result.programInterface->specializer.getSpecialization(id)->source !=
            result.programInterface->declarationRegistry.getDeclarationId(
                generic)) {
      continue;
    }
    ++instances;
    const auto type = result.programInterface->types->getEnum(id);
    for (size_t i = 0; i < type->getVariants().size(); ++i) {
      auto variantId = type->getVariants()[i].declarationId;
      EXPECT_TRUE(variants.insert(variantId).second);
      const auto& record =
          result.programInterface->declarationRegistry.getDeclarationRecord(
              variantId);
      EXPECT_EQ(record.owner, id);
      EXPECT_EQ(result.programInterface->declarationRegistry
                    .getDeclarationRecord(variantId)
                    .generatedOrigin,
                result.programInterface->declarationRegistry.getDeclarationId(
                    generic.getVariants()[i].declaration));
    }
  }
  EXPECT_EQ(instances, 2u);
}

TEST(Tooling_Frontend_DeclarationIdentity,
     cloned_method_lifetimes_retain_their_source_binder) {
  auto ast = parse(R"(
    class Box<T> {
      method apply<'a, U>(callback: <'a>(U) => U, value: U) U {
        return callback(value);
      }
    }
  )");
  sun::semantic_analysis::ProgramInterface tableState;
  auto& table = tableState.declarationRegistry;
  DeclarationIdentityPass pass(tableState);
  pass.run(*ast);
  const auto& original =
      static_cast<const ClassDefinitionAST&>(*ast->getBody()[0]);
  auto clone = original.clone();
  pass.run(*clone, {}, {}, &original);
  const auto& instance = static_cast<const ClassDefinitionAST&>(*clone);
  const auto& sourceMethod = *original.getMethods()[0].function;
  const auto& method = *instance.getMethods()[0].function;
  ASSERT_EQ(table.getSourceDeclaration(method).getLifetimeParameters().size(),
            1u);
  auto lifetime = table.getSourceDeclaration(method).getLifetimeParameters()[0];
  EXPECT_EQ(table.getDeclarationRecord(lifetime).owner,
            table.getDeclarationId(method));
  EXPECT_EQ(
      table.getDeclarationRecord(lifetime).generatedOrigin,
      table.getSourceDeclaration(sourceMethod).getLifetimeParameters()[0]);
  EXPECT_EQ(table.getDeclarationRecord(table.getDeclarationId(method)).owner,
            table.getDeclarationId(instance));
}

TEST(Tooling_Frontend_DeclarationIdentity,
     captures_survive_frontend_construction) {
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
  ASSERT_EQ(
      first.programInterface
          ->getCallableCaptures(
              first.programInterface->declarationRegistry.getDeclarationId(
                  proto))
          .size(),
      1u);
  const auto capture = first.programInterface->getCallableCaptures(
      first.programInterface->declarationRegistry.getDeclarationId(proto))[0];
  const auto id =
      first.programInterface->declarationRegistry.getDeclarationId(*(lambda));
  EXPECT_EQ(first.programInterface->declarationRegistry
                .getDeclarationRecord(capture.declarationId)
                .name,
            "value");
  EXPECT_TRUE(capture.type->equals(*Types::Int32()));

  auto clone = lambda->clone();
  const auto& cloned = static_cast<const LambdaAST&>(*clone).getProto();
  EXPECT_FALSE(first.programInterface->hasCallableClosure(
      first.programInterface->declarationRegistry.getDeclarationId(cloned)));
  EXPECT_EQ(cloned.getRefCaptureNames(), proto.getRefCaptureNames());
  EXPECT_EQ(cloned.getConstRefCaptureNames(), proto.getConstRefCaptureNames());

  auto second = driver->analyzeString(source);
  ASSERT_FALSE(second.error);
  driver.reset();
  EXPECT_EQ(
      first.programInterface
          ->getCallableCaptures(
              first.programInterface->declarationRegistry.getDeclarationId(
                  proto))[0]
          .declarationId,
      capture.declarationId);
  EXPECT_EQ(first.programInterface->declarationRegistry
                .getDeclarationRecord(capture.declarationId)
                .name,
            "value");
  EXPECT_TRUE(
      first.programInterface->declarationRegistry.getDeclarationId(proto));
  EXPECT_NE(first.programInterface->types, second.programInterface->types);

  first.programInterface->pendingCallables.clear();
  EXPECT_EQ(
      first.programInterface->declarationRegistry.getDeclarationId(*(lambda)),
      id);
  EXPECT_TRUE(first.programInterface->hasCallableClosure(
      first.programInterface->declarationRegistry.getDeclarationId(proto)));
  EXPECT_TRUE(first.programInterface->hasCallableRefCaptures(
      first.programInterface->declarationRegistry.getDeclarationId(proto)));
  EXPECT_EQ(proto.getConstRefCaptureNames(), std::vector<std::string>{"value"});
  first.programInterface->declarations.clear();
  const auto signature = first.programInterface->getCallableSignature(id);
  EXPECT_TRUE(signature.returnType->equals(*Types::Int32()));
  ASSERT_EQ(signature.captures.size(), 1u);
  EXPECT_EQ(signature.captures.front().declarationId, capture.declarationId);
  EXPECT_EQ(signature.captures.front().kind,
            sun::semantic_analysis::CaptureKind::Borrow);

  visit(*second.ast);
  ASSERT_EQ(
      second.programInterface
          ->getCallableCaptures(
              second.programInterface->declarationRegistry.getDeclarationId(
                  lambda->getProto()))
          .size(),
      1u);
  second.programInterface->pendingCallables.clear();
  EXPECT_TRUE(
      second.programInterface->declarationRegistry.getDeclarationId(*(lambda)));
  EXPECT_TRUE(second.programInterface->hasCallableClosure(
      second.programInterface->declarationRegistry.getDeclarationId(
          lambda->getProto())));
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
  using sun::semantic_analysis::DeclarationKind;
  TypeId cls;
  std::vector<TypeId> interfaces;
  for (auto id : checked->declarations().ids()) {
    const auto& declaration = checked->declarations().getDefinedRecord(id);
    if (declaration.name == "Box") {
      cls = declaration.getType();
    }
    if (declaration.getKind() ==
        sun::semantic_analysis::DeclarationKind::Interface) {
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
    const auto& declaration =
        foreign.semantic->declarations().getDefinedRecord(id);
    if (declaration.name == "Box") {
      foreignClass = declaration.getType();
    }
    if (declaration.getKind() ==
        sun::semantic_analysis::DeclarationKind::Interface) {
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
  auto results = std::make_shared<ProgramInterface>();
  auto types = results->types;
  SemanticAnalyzer analyzer(results);
  sun::test::analyzeAndBuild(analyzer, *ast, std::string(64, 'f'));
  const auto& function = static_cast<const FunctionAST&>(*ast->getBody()[0]);
  const auto& enumeration = *function.getBody().getBody()[0];
  const auto& interface = *function.getBody().getBody()[1];
  const auto enumTemplate = analyzer.state().lookupGenericEnum(
      results->declarationRegistry.getDeclarationId(enumeration));
  const auto interfaceTemplate = analyzer.state().lookupGenericInterface(
      results->declarationRegistry.getDeclarationId(interface));
  ASSERT_TRUE(enumTemplate);
  ASSERT_TRUE(interfaceTemplate);
  auto binder = results->declarationRegistry.registerDeclaration(
      DeclarationKind::TypeParameter, "U");
  auto argument = Types::TypeParameter(
      "U", {}, binder, results->declarationRegistry.getSessionIdentity());
  auto abstractEnum = analyzer.generics().instantiateGenericEnum(
      analyzer, enumTemplate, {argument});
  auto abstractInterface = analyzer.generics().instantiateGenericInterface(
      analyzer, interfaceTemplate, {argument});
  abstractEnum->setGenericQualifiedName({{}, "unrelated"});
  abstractInterface->setGenericQualifiedName({{}, "unrelated"});
  analyzer.state().enterTypeParamScope({"U"}, {Types::Int32()});
  auto concreteEnum =
      analyzer.typeResolver().substituteTypeParameters(abstractEnum);
  auto concreteInterface =
      analyzer.typeResolver().substituteTypeParameters(abstractInterface);
  EXPECT_EQ(concreteEnum, analyzer.generics().instantiateGenericEnum(
                              analyzer, enumTemplate, {Types::Int32()}));
  EXPECT_EQ(concreteInterface,
            analyzer.generics().instantiateGenericInterface(
                analyzer, interfaceTemplate, {Types::Int32()}));
  analyzer.state().exitScope();

  auto borrowed = analyzer.generics().instantiateGenericEnum(
      analyzer, enumTemplate, {Types::Reference(Types::Int32())});
  borrowed->setGenericQualifiedName({{}, "unrelated"});
  EXPECT_EQ(
      analyzer.typeResolver().createConstView(borrowed),
      analyzer.generics().instantiateGenericEnum(
          analyzer, enumTemplate, {Types::Reference(Types::Int32(), false)}));
  auto variant = parse("Choice.None;");
  {
    sun::semantic_analysis::AnalysisContext::ScopeSwitchGuard scope(
        analyzer.state(),
        analyzer.state().programInterface().getDeclarationDefinitionScope(
            enumTemplate));
    EXPECT_TRUE(analyzer.enums().tryAnalyzeGenericEnumUnitVariant(
        static_cast<sun::ast::MemberAccessAST&>(*variant->getBody()[0]),
        borrowed));
    EXPECT_EQ(analyzer.state().expressionFacts().get(*variant->getBody()[0]),
              borrowed);
  }
  ProgramInterface foreignResults;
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
  const std::string source = R"(
    public module lib {
      public function work<T>(value: T) i32 {
        class Local { var n: i32; }
        return 1;
      }
    }
  )";
  auto first = parse(source), second = parse(source);
  sun::semantic_analysis::ProgramInterface aState, bState;
  auto& a = aState.declarationRegistry;
  auto& b = bState.declarationRegistry;
  b.registerDeclaration(DeclarationKind::Variable, "unrelated");
  DeclarationIdentityPass(aState).run(*first);
  DeclarationIdentityPass(bState).run(*second);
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
  auto source = parse("function work<T>(value: T) i32 { return 1; }");
  sun::semantic_analysis::ProgramInterface originalState;
  auto& original = originalState.declarationRegistry;
  DeclarationIdentityPass(originalState).run(*source);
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
  sun::semantic_analysis::ProgramInterface firstState;
  auto& first = firstState.declarationRegistry;
  first.importLibraryDeclarationRecords(records);
  DeclarationIdentityPass(firstState).run(*imported);
  auto& function =
      *static_cast<sun::ast::BlockExprAST&>(*imported).getBody()[0];
  const auto persistent = PersistentDeclarationId::fromDeclaration(
      first.getDeclarationId(function), first);
  const auto oldId = first.getDeclarationId(function);
  ASSERT_TRUE(function.sourceDeclaration().imported);
  sun::semantic_analysis::ProgramInterface secondState;
  auto& second = secondState.declarationRegistry;
  second.registerDeclaration(DeclarationKind::Variable, "unrelated");
  second.importLibraryDeclarationRecords(records);
  DeclarationIdentityPass(secondState).run(*imported);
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
  ProgramInterface results;
  TypeRegistry& types = *results.types;
  auto& table = results.declarationRegistry;
  auto library = table.getOrCreateModule("library");
  auto child = table.getOrCreateModule("nested", library);
  auto unrelated = table.getOrCreateModule("unrelated");
  auto source = table.registerDeclaration(DeclarationKind::Class, "Box",
                                          library, library);
  auto type =
      types.bindClassName(source, {{"unrelated", "SomeClass"}, "Renamed"});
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

  auto instance = results.specializer.reserveSpecialization(
      {source, {}, {Types::Int32()}, std::nullopt});
  auto specialized = types.bindClassName(instance, {{"alias"}, "Box_i32"});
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
  ProgramInterface results;
  TypeRegistry& types = *results.types;
  auto firstId = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Same");
  auto secondId = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Same");
  auto first = types.bindClassName(firstId, {{}, "Same"});
  auto second = types.bindClassName(secondId, {{}, "Same"});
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
      static_cast<const FunctionAST&>(*sourceStatements(analyzed)[0]);
  const auto& variable = *function.getBody().getBody()[0];
  const auto id =
      analyzed.programInterface->declarationRegistry.getDeclarationId(variable);
  EXPECT_EQ(analyzed.semantic->declarations().getDefinedRecord(id).name, "x");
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

/** Registration stores binders on records before any signature is resolved. */
TEST(Tooling_Frontend_DeclarationIdentity,
     records_own_binders_before_signature_resolution) {
  auto syntax = parse("function identity<T>(value: T) T { return value; }");
  ProgramInterface state;
  DeclarationIdentityPass(state).run(*syntax);
  const auto& function = static_cast<const FunctionAST&>(*syntax->getBody()[0]);
  auto& registry = state.declarationRegistry;
  const auto id = registry.getDeclarationId(function);
  const auto& record =
      dynamic_cast<const sun::semantic_analysis::CallableDeclarationRecord&>(
          registry.getDeclarationRecord(id));
  ASSERT_EQ(record.parameters.size(), 1u);
  ASSERT_EQ(record.typeParameters.size(), 1u);
  EXPECT_FALSE(record.type);
  EXPECT_EQ(record.fixedParameterCount, 1u);
  EXPECT_EQ(registry.getDeclarationRecord(record.parameters.front()).owner, id);
  EXPECT_EQ(registry.getDeclarationRecord(record.typeParameters.front()).owner,
            id);
  EXPECT_EQ(registry.getSourceParameters(function), record.parameters);
}

/** A receiver added during preparation does not change source parameter lookup.
 */
TEST(Tooling_Frontend_DeclarationIdentity,
     source_parameters_exclude_prepared_receiver) {
  auto driver = Driver::createForJIT();
  auto result = driver->analyzeString(R"(
    class Box {
      method take(value: i32) i32 { return value; }
    }
  )");
  ASSERT_FALSE(result.error);
  const auto& definition =
      static_cast<const ClassDefinitionAST&>(*sourceStatements(result)[0]);
  const auto& function = *definition.getMethods()[0].function;
  const auto& registry = result.programInterface->declarationRegistry;
  const auto& record =
      dynamic_cast<const sun::semantic_analysis::CallableDeclarationRecord&>(
          registry.getSourceDeclaration(function));
  ASSERT_TRUE(record.receiver);
  ASSERT_EQ(record.parameters.size(), 1u);
  EXPECT_EQ(registry.getSourceParameters(function), record.parameters);
  EXPECT_EQ(registry.getDeclarationRecord(record.receiver).name, "this");
  const auto& signature =
      result.programInterface->types->getTypeRecord(record.type);
  EXPECT_EQ(signature.receiver,
            registry.getDeclarationRecord(record.receiver).getType());
  ASSERT_EQ(signature.parameters.size(), 1u);
  EXPECT_EQ(signature.parameters[0],
            registry.getDeclarationRecord(record.parameters[0]).getType());
}

/** Syntax bindings reject declaration handles from an unrelated registry. */
TEST(Tooling_Frontend_DeclarationIdentity,
     syntax_bindings_reject_foreign_declaration_ids) {
  auto syntax = parse("function f() void {}");
  ProgramInterface first;
  ProgramInterface second;
  DeclarationIdentityPass(first).run(*syntax);
  const auto& function = *syntax->getBody()[0];
  EXPECT_ANY_THROW(second.declarationRegistry.setDeclarationId(
      function, first.declarationRegistry.getDeclarationId(function)));
  EXPECT_FALSE(second.declarationRegistry.getDeclarationId(function));
}

/** Pack expansion adds executable parameters without replacing the source
 * binder. */
TEST(Tooling_Frontend_DeclarationIdentity,
     pack_expansion_preserves_source_parameter_identity) {
  auto syntax =
      parse("function count(first: i32, rest...) i32 { return first; }");
  ProgramInterface state;
  DeclarationIdentityPass pass(state);
  pass.run(*syntax);
  const auto& function = static_cast<const FunctionAST&>(*syntax->getBody()[0]);
  auto& registry = state.declarationRegistry;
  const auto source = registry.getSourceParameters(function);
  ASSERT_EQ(source.size(), 2u);
  state.setCallableVariadicTypes(
      state.declarationRegistry.getDeclarationId(function.getProto()),
      {Types::Int32(), Types::Bool()});
  pass.run(*syntax);
  const auto& record =
      dynamic_cast<const sun::semantic_analysis::CallableDeclarationRecord&>(
          registry.getSourceDeclaration(function));
  EXPECT_EQ(record.variadicParameter, source[1]);
  EXPECT_EQ(registry.getSourceParameters(function), source);
  ASSERT_EQ(record.parameters.size(), 3u);
  EXPECT_EQ(record.parameters[0], source[0]);
  EXPECT_EQ(
      registry.getVariadicParameters(function),
      (std::vector<DeclarationId>{record.parameters[1], record.parameters[2]}));
  EXPECT_NE(record.parameters[1], record.variadicParameter);
  pass.run(*syntax);
  EXPECT_EQ(record.parameters.size(), 3u);
}

/** All control-flow bindings receive their final kind before type resolution.
 */
TEST(Tooling_Frontend_DeclarationIdentity,
     control_flow_bindings_register_with_final_kind) {
  auto syntax = parse(R"(
    /** Introduces each control-flow binding without resolving its types. */
    function work() void {
      for (var item: i32 in items) {}
      match value { Choice.Some(payload) => {} };
      try {} catch (error: Failure) {}
    }
  )");
  ProgramInterface state;
  DeclarationIdentityPass pass(state);
  pass.run(*syntax);
  auto& registry = state.declarationRegistry;
  std::set<std::string> names;
  for (auto id : registry.getDeclarationIds()) {
    const auto& record = registry.getDeclarationRecord(id);
    if (record.getKind() == DeclarationKind::Binding) {
      names.insert(record.name);
      EXPECT_EQ(registry.getSourceKind(id), DeclarationKind::Binding);
      EXPECT_EQ(record.getSourceKind(), record.getKind());
    }
  }
  EXPECT_EQ(names, (std::set<std::string>{"item", "payload", "error"}));

  auto clone = syntax->clone();
  pass.run(*clone, {}, {}, syntax.get());
  size_t generatedBindings = 0;
  for (auto id : registry.getDeclarationIds()) {
    const auto& record = registry.getDeclarationRecord(id);
    if (record.getKind() == DeclarationKind::Binding &&
        record.generatedOrigin) {
      ++generatedBindings;
      const auto& original =
          registry.getDeclarationRecord(record.generatedOrigin);
      EXPECT_EQ(original.getKind(), DeclarationKind::Binding);
      EXPECT_EQ(original.name, record.name);
      EXPECT_EQ(record.getSourceKind(), record.getKind());
    }
  }
  EXPECT_EQ(generatedBindings, names.size());
}

/** Legacy catch metadata is normalized before any source records are created.
 */
TEST(Tooling_Frontend_DeclarationIdentity,
     imported_catches_normalize_legacy_variable_kind) {
  auto syntax = parse(R"(
    /** Retains a catch declaration in serialized source. */
    function work() void { try {} catch (error: Failure) {} }
  )");
  ProgramInterface originalState;
  auto& original = originalState.declarationRegistry;
  DeclarationIdentityPass(originalState).run(*syntax);
  PersistentDeclarationId::assignOriginals(*syntax, original,
                                           std::string(64, 'a'));
  sun::serialization::ASTSerializer serializer({.declarations = &original});
  sun::serialization::ASTDeserializer deserializer(
      {.import_declarations = true});
  auto restored = deserializer.deserialize(serializer.serialize(*syntax));
  sun::ast::MoonScopeAST moon(
      "", "", std::nullopt, "",
      std::unique_ptr<sun::ast::BlockExprAST>(
          static_cast<sun::ast::BlockExprAST*>(restored.release())));
  /** Encode the original identities without changing their ownership. */
  const auto key = [&](DeclarationId id) {
    return id ? original.requirePersistentId(id).encoding() : std::string{};
  };
  PersistentDeclarationId catchKey;
  for (auto id : original.getDeclarationIds()) {
    const auto& record = original.getDeclarationRecord(id);
    const bool isCatch = record.getKind() == DeclarationKind::Binding;
    if (isCatch) {
      catchKey = original.requirePersistentId(id);
    }
    moon.importedDeclarations.push_back(
        {key(id),
         static_cast<uint32_t>(isCatch ? DeclarationKind::Variable
                                       : record.getKind()),
         record.name, key(record.owner), key(record.module)});
  }
  ProgramInterface state;
  sun::semantic_analysis::passes::ImportLibraryDeclarationsPass imports(
      state.declarationRegistry);
  imports.run({&moon});
  DeclarationIdentityPass(state).run(moon);
  auto& registry = state.declarationRegistry;
  const auto id = registry.findDeclarationByPersistentId(catchKey);
  ASSERT_TRUE(id);
  const auto& record = registry.getDeclarationRecord(id);
  EXPECT_EQ(record.getKind(), DeclarationKind::Binding);
  EXPECT_EQ(registry.getSourceKind(id), DeclarationKind::Binding);
  EXPECT_EQ(record.getSourceKind(), record.getKind());
  EXPECT_NO_THROW(imports.run({&moon}));
  EXPECT_EQ(&registry.getDeclarationRecord(id), &record);
}

/** Module bindings expose only explicitly registered members in source order.
 */
TEST(Tooling_Frontend_DeclarationIdentity, module_bindings_are_explicit) {
  DeclarationRegistry registry;
  const auto module = registry.getOrCreateModule("app");
  const auto first = registry.registerDeclaration(DeclarationKind::Function,
                                                  "read", module, module);
  const auto second = registry.registerDeclaration(DeclarationKind::Function,
                                                   "read", module, module);
  EXPECT_TRUE(registry.lookupModuleBindings(module, "read").empty());
  registry.registerModuleBinding(module, "read", first);
  const auto earlier = registry.lookupModuleBindings(module, "read");
  registry.registerModuleBinding(module, "read", second);
  registry.registerModuleBinding(module, "read", first);
  EXPECT_EQ(earlier, std::vector<DeclarationId>{first});
  EXPECT_EQ(registry.lookupModuleBindings(module, "read"),
            (std::vector<DeclarationId>{first, second}));
  EXPECT_TRUE(registry.lookupModuleBindings({}, "read").empty());

  const auto root =
      registry.registerDeclaration(DeclarationKind::Class, "Root");
  registry.registerModuleBinding({}, "Root", root);
  EXPECT_EQ(registry.lookupModuleBindings({}, "Root"),
            std::vector<DeclarationId>{root});
}

/** Failed or active prerequisite work leaves the session open for preparation.
 */
TEST(Tooling_Frontend_DeclarationIdentity,
     preparation_failure_preserves_mutability) {
  using sun::semantic_analysis::DeclarationState;
  for (const auto unfinished :
       {DeclarationState::Resolving, DeclarationState::Defining,
        DeclarationState::Failed}) {
    SCOPED_TRACE(static_cast<int>(unfinished));
    ProgramInterface state;
    auto& registry = state.declarationRegistry;
    const auto id =
        registry.registerDeclaration(DeclarationKind::Function, "unfinished");
    if (unfinished == DeclarationState::Resolving) {
      registry.setDeclarationState(id, DeclarationState::Pending);
    } else if (unfinished == DeclarationState::Defining) {
      registry.setDeclarationState(id, DeclarationState::Declared);
    }
    registry.setDeclarationState(id, unfinished);
    EXPECT_THROW(state.finishDeclarationPreparation(), sun::support::SunError);
    EXPECT_FALSE(state.rootScope->areLookupBindingsFrozen());
    EXPECT_NO_THROW(state.prepareFileScope(42));
    EXPECT_NO_THROW(registry.markFunctionTemplate(id));
    EXPECT_NO_THROW(registry.registerModuleBinding({}, "unfinished", id));
  }
}

/** Frozen binders reject changes while identical registrations remain valid. */
TEST(Tooling_Frontend_DeclarationIdentity, frozen_declaration_binders) {
  ProgramInterface state;
  auto& registry = state.declarationRegistry;
  const auto declaration =
      registry.registerDeclaration(DeclarationKind::Function, "read");
  const auto type = registry.registerDeclaration(DeclarationKind::TypeParameter,
                                                 "T", declaration);
  const auto lifetime = registry.registerDeclaration(
      DeclarationKind::LifetimeParameter, "a", declaration);
  registry.setTypeParameters(declaration, {type});
  registry.setLifetimeParameters(declaration, {lifetime});
  const auto& record = registry.getDeclarationRecord(declaration);
  state.finishDeclarationPreparation();
  EXPECT_NO_THROW(registry.setTypeParameters(declaration, {type}));
  EXPECT_NO_THROW(registry.setLifetimeParameters(declaration, {lifetime}));
  EXPECT_THROW(registry.setTypeParameters(declaration, {}),
               sun::support::SunError);
  EXPECT_THROW(registry.setLifetimeParameters(declaration, {}),
               sun::support::SunError);
  EXPECT_EQ(record.getTypeParameters(), (std::vector<DeclarationId>{type}));
  EXPECT_EQ(record.getLifetimeParameters(),
            (std::vector<DeclarationId>{lifetime}));
}

/** Invalid relationships leave all previously registered parameter lists
 * intact. */
TEST(Tooling_Frontend_DeclarationIdentity,
     declaration_parameters_validate_ownership_and_layout) {
  ProgramInterface state;
  auto& registry = state.declarationRegistry;
  const auto function =
      registry.registerDeclaration(DeclarationKind::Function, "read");
  const auto other =
      registry.registerDeclaration(DeclarationKind::Function, "other");
  const auto parameter =
      registry.registerDeclaration(DeclarationKind::Parameter, "x", function);
  const auto pack = registry.registerDeclaration(DeclarationKind::Parameter,
                                                 "args", function);
  const auto element = registry.registerDeclaration(DeclarationKind::Parameter,
                                                    "_args_0", function);
  const auto foreignOwner =
      registry.registerDeclaration(DeclarationKind::TypeParameter, "T", other);
  EXPECT_THROW(registry.setTypeParameters(function, {foreignOwner}),
               sun::support::SunError);
  EXPECT_THROW(registry.setLifetimeParameters(function, {parameter}),
               sun::support::SunError);
  EXPECT_TRUE(
      registry.getDeclarationRecord(function).getTypeParameters().empty());
  EXPECT_TRUE(
      registry.getDeclarationRecord(function).getLifetimeParameters().empty());
  registry.setCallableParameters(function, {parameter, element}, 1, pack);
  EXPECT_THROW(registry.setCallableParameters(function, {parameter}, 2, pack),
               sun::support::SunError);
  EXPECT_THROW(registry.setCallableParameters(function, {parameter}, 0),
               sun::support::SunError);
  EXPECT_THROW(
      registry.setCallableParameters(function, {parameter, pack}, 1, pack),
      sun::support::SunError);
  EXPECT_THROW(
      registry.setCallableParameters(function, {parameter, parameter}, 2),
      sun::support::SunError);
  state.finishDeclarationPreparation();
  EXPECT_NO_THROW(
      registry.setCallableParameters(function, {parameter, element}, 1, pack));
  EXPECT_THROW(registry.setCallableParameters(function, {parameter}, 1),
               sun::support::SunError);
  EXPECT_EQ(registry.getSourceParameters(function),
            (std::vector<DeclarationId>{parameter, pack}));
  EXPECT_EQ(registry.getVariadicParameters(function),
            (std::vector<DeclarationId>{element}));
}

/** Template classification cannot change once registration is frozen. */
TEST(Tooling_Frontend_DeclarationIdentity,
     frozen_declaration_template_classification) {
  ProgramInterface state;
  auto& registry = state.declarationRegistry;
  const auto function =
      registry.registerDeclaration(DeclarationKind::Function, "read");
  const auto ordinary =
      registry.registerDeclaration(DeclarationKind::Function, "ordinary");
  const auto nominal =
      registry.registerDeclaration(DeclarationKind::Class, "Box");
  registry.markFunctionTemplate(function);
  registry.setClassHasGenericMethods(nominal, true);
  state.finishDeclarationPreparation();
  EXPECT_NO_THROW(registry.markFunctionTemplate(function));
  EXPECT_NO_THROW(registry.setClassHasGenericMethods(nominal, true));
  EXPECT_THROW(registry.markFunctionTemplate(ordinary), sun::support::SunError);
  EXPECT_THROW(registry.setClassHasGenericMethods(nominal, false),
               sun::support::SunError);
  EXPECT_EQ(registry.getDeclarationRecord(ordinary).definition,
            sun::semantic_analysis::DefinitionKind::Data);
  EXPECT_TRUE(registry.isNominalTemplate(nominal, DeclarationKind::Class));

  sun::semantic_analysis::BlockScope scope(registry, *state.types);
  EXPECT_THROW(scope.declareGenericFunction("rejected", ordinary),
               sun::support::SunError);
  EXPECT_FALSE(scope.findGenericFunction("rejected"));
}

/** Frozen module names preserve overload order and permit private reservations. */
TEST(Tooling_Frontend_DeclarationIdentity, frozen_module_bindings_preserve_lookup) {
  ProgramInterface state;
  auto& registry = state.declarationRegistry;
  const auto module = registry.getOrCreateModule("app");
  const auto first = registry.registerDeclaration(DeclarationKind::Function,
                                                 "read", module, module);
  const auto second = registry.registerDeclaration(DeclarationKind::Function,
                                                  "read", module, module);
  registry.registerModuleBinding(module, "read", first);
  registry.registerModuleBinding(module, "read", second);
  state.finishDeclarationPreparation();
  const auto generated = registry.registerDeclaration(DeclarationKind::Function,
                                                     "generated", module, module);
  EXPECT_NO_THROW(registry.registerModuleBinding(module, "read", first));
  EXPECT_NO_THROW(registry.registerModuleBinding(module, "read", second, second));
  EXPECT_THROW(registry.registerModuleBinding(module, "read", generated),
               sun::support::SunError);
  EXPECT_THROW(registry.registerModuleBinding(module, "read", generated, first),
               sun::support::SunError);
  EXPECT_THROW(registry.registerModuleBinding(module, "generated", generated),
               sun::support::SunError);
  EXPECT_EQ(registry.lookupModuleBindings(module, "read"),
            (std::vector<DeclarationId>{first, second}));
  EXPECT_TRUE(registry.lookupModuleBindings(module, "generated").empty());
}

/** Frozen lookup metadata preserves variables shared by root and module scopes.
 */
TEST(Tooling_Frontend_DeclarationIdentity,
     frozen_module_lookup_metadata_variables) {
  ProgramInterface state;
  auto& registry = state.declarationRegistry;
  const auto module = registry.getOrCreateModule("app");
  for (const auto owner : {DeclarationId{}, module}) {
    const auto variable = registry.registerDeclaration(
        DeclarationKind::Variable, "value", owner, owner);
    registry.registerModuleVariable(owner, "value",
                                    {.type = sun::types::Types::Int32(),
                                     .isGlobal = true,
                                     .isFunctionParam = false,
                                     .declarationId = variable});
    registry.setModuleVariableMetadata(
        owner, {{}, "value"}, sun::semantic_analysis::Visibility::Public, false,
        variable);
  }
  state.finishDeclarationPreparation();
  for (const auto owner : {DeclarationId{}, module}) {
    const auto& metadata = registry.getModuleLookupMetadata(owner);
    const auto& info = metadata.variables.begin()->second;
    EXPECT_NO_THROW(registry.setModuleVariableMetadata(
        owner, info.qualifiedName, info.visibility, info.isCExtern,
        info.declarationId));
    EXPECT_THROW(registry.setModuleVariableMetadata(
                     owner, info.qualifiedName,
                     sun::semantic_analysis::Visibility::Private, false,
                     info.declarationId),
                 sun::support::SunError);
    EXPECT_THROW(registry.setModuleVariableMetadata(owner, info.qualifiedName,
                                                    info.visibility, true,
                                                    info.declarationId),
                 sun::support::SunError);
    auto later = info;
    later.declarationId = registry.registerDeclaration(
        DeclarationKind::Variable, "later", owner, owner);
    EXPECT_THROW(registry.registerModuleVariable(owner, "later", later),
                 sun::support::SunError);
    EXPECT_TRUE(registry.lookupModuleBindings(owner, "later").empty());
    EXPECT_EQ(metadata.variables.size(), 1u);
    EXPECT_EQ(info.visibility, sun::semantic_analysis::Visibility::Public);
    EXPECT_FALSE(info.isCExtern);
  }
}

/** Reads do not prepare storage, and frozen visibility remains shared. */
TEST(Tooling_Frontend_DeclarationIdentity,
     frozen_module_lookup_metadata_visibility) {
  ProgramInterface state;
  auto& registry = state.declarationRegistry;
  const auto module = registry.getOrCreateModule("app");
  const auto unprepared = registry.getOrCreateModule("unprepared");
  const auto& metadata = registry.prepareModuleLookupMetadata(module);
  registry.setModuleVisibility(module,
                               sun::semantic_analysis::Visibility::Public);
  EXPECT_TRUE(registry.getModuleLookupMetadata(unprepared).variables.empty());
  state.finishDeclarationPreparation();
  EXPECT_EQ(&registry.prepareModuleLookupMetadata(module), &metadata);
  EXPECT_NO_THROW(registry.setModuleVisibility(
      module, sun::semantic_analysis::Visibility::Public));
  EXPECT_THROW(registry.setModuleVisibility(
                   module, sun::semantic_analysis::Visibility::Private),
               sun::support::SunError);
  EXPECT_EQ(metadata.visibility, sun::semantic_analysis::Visibility::Public);
  EXPECT_THROW(registry.prepareModuleLookupMetadata(unprepared),
               sun::support::SunError);
  EXPECT_FALSE(registry.getModuleLookupMetadata(unprepared).visibility);
}

/** Frozen aliases cannot expose a new name or add another module candidate. */
TEST(Tooling_Frontend_DeclarationIdentity, frozen_module_aliases_preserve_lookup) {
  ProgramInterface state;
  auto& registry = state.declarationRegistry;
  const auto first = registry.getOrCreateModule("first");
  const auto second = registry.getOrCreateModule("second");
  registry.registerModuleAlias({}, "selected", first);
  state.finishDeclarationPreparation();
  EXPECT_NO_THROW(registry.registerModuleAlias({}, "selected", first));
  EXPECT_THROW(registry.registerModuleAlias({}, "selected", second),
               sun::support::SunError);
  EXPECT_THROW(registry.registerModuleAlias({}, "added", second),
               sun::support::SunError);
  EXPECT_EQ(registry.getChildModules({}),
            (std::map<std::string, DeclarationId>{{"selected", first}}));
}

/** Invalid replacements leave the registered overload candidates unchanged. */
TEST(Tooling_Frontend_DeclarationIdentity,
     rejects_invalid_module_binding_replacements) {
  DeclarationRegistry registry;
  const auto first =
      registry.registerDeclaration(DeclarationKind::Function, "read");
  const auto second =
      registry.registerDeclaration(DeclarationKind::Function, "read");
  const auto replacement =
      registry.registerDeclaration(DeclarationKind::Function, "read");
  registry.registerModuleBinding({}, "read", first);
  registry.registerModuleBinding({}, "read", second);
  EXPECT_THROW(
      registry.registerModuleBinding({}, "read", replacement, replacement),
      sun::support::SunError);
  EXPECT_THROW(registry.registerModuleBinding({}, "read", second, first),
               sun::support::SunError);
  EXPECT_EQ(registry.lookupModuleBindings({}, "read"),
            (std::vector<DeclarationId>{first, second}));
}

/** Equal module names under different parents have independent member bindings.
 */
TEST(Tooling_Frontend_DeclarationIdentity,
     module_bindings_distinguish_parent_modules) {
  DeclarationRegistry registry;
  const auto a = registry.getOrCreateModule("a");
  const auto c = registry.getOrCreateModule("c");
  const auto ab = registry.getOrCreateModule("b", a);
  const auto cb = registry.getOrCreateModule("b", c);
  ASSERT_NE(ab, cb);
  EXPECT_EQ(registry.getOrCreateModule("b", a), ab);
  EXPECT_EQ(registry.getOrCreateModule("b", c), cb);
  registry.registerModuleBinding(a, "b", ab);
  registry.registerModuleBinding(c, "b", cb);
  const auto first =
      registry.registerDeclaration(DeclarationKind::Class, "Item", ab, ab);
  const auto second =
      registry.registerDeclaration(DeclarationKind::Class, "Item", cb, cb);
  registry.registerModuleBinding(ab, "Item", first);
  registry.registerModuleBinding(cb, "Item", second);
  EXPECT_EQ(registry.lookupModuleBindings(a, "b"),
            std::vector<DeclarationId>{ab});
  EXPECT_EQ(registry.lookupModuleBindings(c, "b"),
            std::vector<DeclarationId>{cb});
  EXPECT_EQ(registry.lookupModuleBindings(ab, "Item"),
            std::vector<DeclarationId>{first});
  EXPECT_EQ(registry.lookupModuleBindings(cb, "Item"),
            std::vector<DeclarationId>{second});
}

/** An import alias changes lookup spelling without changing module ownership.
 */
TEST(Tooling_Frontend_DeclarationIdentity,
     module_alias_preserves_target_identity_and_parent) {
  DeclarationRegistry registry;
  const auto outer = registry.getOrCreateModule("outer");
  const auto inner = registry.getOrCreateModule("inner", outer);
  registry.registerModuleAlias({}, "mapped", inner);
  registry.registerModuleAlias({}, "mapped", inner);
  EXPECT_EQ(registry.lookupModuleBindings({}, "mapped"),
            std::vector<DeclarationId>{inner});
  EXPECT_EQ(registry.getChildModules({}).at("mapped"), inner);
  EXPECT_EQ(registry.getDeclarationRecord(inner).owner, outer);
  EXPECT_THROW(registry.registerModuleBinding({}, "mapped", inner),
               sun::support::SunError);
  EXPECT_THROW(registry.registerModuleAlias({}, "", inner),
               sun::support::SunError);
}

/** Invalid registration cannot introduce names into the wrong module. */
TEST(Tooling_Frontend_DeclarationIdentity,
     module_bindings_validate_membership) {
  DeclarationRegistry registry;
  DeclarationRegistry other;
  const auto module = registry.getOrCreateModule("app");
  const auto function = registry.registerDeclaration(DeclarationKind::Function,
                                                     "run", module, module);
  const auto local = registry.registerDeclaration(DeclarationKind::Class,
                                                  "Local", function, module);
  const auto parameter = registry.registerDeclaration(
      DeclarationKind::Parameter, "parameter", module, module);
  const auto foreign =
      other.registerDeclaration(DeclarationKind::Class, "Foreign");
  EXPECT_THROW(registry.registerModuleBinding({}, "run", function),
               sun::support::SunError);
  EXPECT_THROW(registry.registerModuleBinding(module, "Local", local),
               sun::support::SunError);
  EXPECT_THROW(registry.registerModuleBinding(module, "parameter", parameter),
               sun::support::SunError);
  EXPECT_THROW(registry.registerModuleBinding(module, "Foreign", foreign),
               sun::support::SunError);
  EXPECT_THROW(registry.registerModuleBinding(module, "", function),
               sun::support::SunError);
  EXPECT_THROW(registry.lookupModuleBindings(function, "Local"),
               sun::support::SunError);
  EXPECT_THROW(
      registry.lookupModuleBindings(other.getOrCreateModule("app"), "run"),
      sun::support::SunError);
  EXPECT_TRUE(registry.lookupModuleBindings(module, "Local").empty());
  EXPECT_TRUE(registry.lookupModuleBindings({}, "run").empty());
}

/** Published bindings are selected copies independent of later frontend work.
 */
TEST(Tooling_Frontend_DeclarationIdentity,
     published_module_bindings_are_isolated) {
  auto syntax = parse(R"(
    /** Supplies a module with a concrete nominal declaration. */
    module app {
      /** A published nominal contract. */
      class Item {}
    }
  )");
  auto state = std::make_shared<ProgramInterface>();
  auto& registry = state->declarationRegistry;
  const auto omitted =
      registry.registerDeclaration(DeclarationKind::Class, "Omitted");
  registry.registerModuleBinding({}, "Omitted", omitted);
  const auto omittedModule = registry.getOrCreateModule("Unused");
  registry.registerModuleBinding({}, "Unused", omittedModule);
  const auto omittedMember = registry.registerDeclaration(
      DeclarationKind::Class, "Member", omittedModule, omittedModule);
  registry.registerModuleBinding(omittedModule, "Member", omittedMember);
  SemanticAnalyzer analyzer(state);
  const auto program =
      sun::test::analyzeAndBuild(analyzer, *syntax, std::string(64, 'b'));
  const auto module = static_cast<sun::semantic_analysis::ModuleScope*>(
                          analyzer.state().lookupModuleScope("app"))
                          ->declarationId;
  const auto item = registry.lookupModuleBindings(module, "Item");
  ASSERT_EQ(item.size(), 1u);
  EXPECT_EQ(program->declarations().lookupModuleBindings(module, "Item"), item);
  EXPECT_FALSE(program->declarations().contains(omitted));
  EXPECT_FALSE(program->declarations().contains(omittedModule));
  EXPECT_TRUE(
      program->declarations().lookupModuleBindings({}, "Omitted").empty());
  EXPECT_TRUE(
      program->declarations().lookupModuleBindings({}, "Unused").empty());
  const auto later = registry.registerDeclaration(DeclarationKind::Class,
                                                  "Later", module, module);
  EXPECT_THROW(registry.registerModuleBinding(module, "Later", later),
               sun::support::SunError);
  EXPECT_FALSE(program->declarations().contains(later));
  EXPECT_TRUE(
      program->declarations().lookupModuleBindings(module, "Later").empty());
}
