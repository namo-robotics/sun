#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "../../support/analysis_construction.h"
#include "ast/ast_children.h"
#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/variable_creation_ast.h"
#include "driver/execution_utils.h"
#include "parsing/parser.h"
#include "semantic_analysis/analysis_context.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_names.h"
#include "semantic_analysis/passes/declaration_naming_pass.h"
#include "semantic_analysis/passes/field_initializer_preparation_pass.h"
#include "semantic_analysis/passes/type_registration_pass.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/type_analysis/type_checking.h"
#include "support/error.h"

using sun::semantic_analysis::ProgramInterface;
using sun::semantic_analysis::passes::DeclarationNamingPass;
using sun::semantic_analysis::passes::FieldInitializerPreparationPass;

using sun::ast::ClassDefinitionAST;
using sun::ast::EnumDefinitionAST;
using sun::ast::FunctionAST;
using sun::ast::ModuleAST;
using sun::driver::executeString;
using sun::semantic_analysis::SemanticAnalyzer;

/** Keeps test fixtures and helpers local to this source file. */
namespace {

/** Parse declarations without performing semantic analysis. */
std::unique_ptr<sun::ast::BlockExprAST> parseDeclarations(
    const std::string& source) {
  std::istringstream input(source);
  sun::parsing::Parser parser(input);
  return parser.parseString(source);
}

}  // namespace

TEST(Tooling_Frontend_DeclarationNames, names_do_not_require_resolved_types) {
  sun::semantic_analysis::DeclarationNames declarationNames;
  auto program = parseDeclarations(R"(
    module library {
      class Box<T> {
        var value: T;
        init(value: T) { this.value = value; }
        method get() T { return this.value; }
      }
      interface Shape { method size() i32; }
      enum Color { Red, Blue }
      var storage: Unknown = 0;
      function consume(value: Unknown) Unknown { return value; }
    }
  )");
  DeclarationNamingPass{declarationNames}.run(*program);
  const auto& module = static_cast<ModuleAST&>(*program->getBody()[0]);
  const auto& declarations = module.getBody().getBody();
  const auto& box = static_cast<ClassDefinitionAST&>(*declarations[0]);
  EXPECT_EQ(declarationNames.name(module).display(), "library");
  EXPECT_EQ(declarationNames.name(box).display(), "library.Box");
  EXPECT_EQ(
      declarationNames.name(box.getMethods()[0].function->getProto()).display(),
      "library.Box.init");
  const auto& method = box.getMethods()[1].function->getProto();
  EXPECT_EQ(declarationNames.name(method).display(), "library.Box.get");
  const auto& shape =
      static_cast<sun::ast::InterfaceDefinitionAST&>(*declarations[1]);
  EXPECT_EQ(declarationNames.name(shape).display(), "library.Shape");
  EXPECT_EQ(declarationNames.name(shape.getMethods()[0].function->getProto())
                .display(),
            "library.Shape.size");
  EXPECT_EQ(
      declarationNames.name(static_cast<EnumDefinitionAST&>(*declarations[2]))
          .display(),
      "library.Color");
  EXPECT_EQ(
      declarationNames
          .name(static_cast<sun::ast::VariableCreationAST&>(*declarations[3]))
          .display(),
      "library.storage");
  const auto& function = static_cast<FunctionAST&>(*declarations[4]);
  EXPECT_EQ(declarationNames.name(function.getProto()).display(),
            "library.consume");
}

TEST(Tooling_Frontend_DeclarationNames, nested_and_reopened_modules) {
  sun::semantic_analysis::DeclarationNames declarationNames;
  auto program = parseDeclarations(R"(
    module outer { module inner { function first<T>(x: T) T { return x; } } }
    module outer { module inner { function second<T>(x: T) T { return x; } } }
  )");
  DeclarationNamingPass{declarationNames}.run(*program);
  for (const auto& declaration : program->getBody()) {
    const auto& outer = static_cast<ModuleAST&>(*declaration);
    const auto& inner = static_cast<ModuleAST&>(*outer.getBody().getBody()[0]);
    const auto& function =
        static_cast<FunctionAST&>(*inner.getBody().getBody()[0]);
    EXPECT_EQ(declarationNames.name(inner).display(), "outer.inner");
    EXPECT_EQ(declarationNames.name(function.getProto()).scopePath,
              std::vector<std::string>({"outer", "inner"}));
  }
}

TEST(Tooling_Frontend_DeclarationNames, preserves_bundle_identity_under_alias) {
  sun::semantic_analysis::DeclarationNames declarationNames;
  auto program = parseDeclarations(R"(
    module alias { function identity<T>(x: T) T { return x; } }
  )");
  auto& module = static_cast<ModuleAST&>(*program->getBody()[0]);
  module.setImportedName({{"$bundle$"}, "original"});
  auto moon =
      sun::ast::MoonScopeAST::forOwnBundle("$bundle$", std::move(program));
  DeclarationNamingPass{declarationNames}.run(*moon);
  const auto& function =
      static_cast<FunctionAST&>(*module.getBody().getBody()[0]);
  EXPECT_EQ(declarationNames.name(module).display(), "original");
  EXPECT_EQ(declarationNames.name(function.getProto()).scopePath,
            std::vector<std::string>({"$bundle$", "original"}));
}

TEST(Tooling_Frontend_DeclarationNames,
     repeated_naming_preserves_existing_source_names) {
  sun::semantic_analysis::DeclarationNames declarationNames;
  auto program =
      parseDeclarations("function identity<T>(x: T) T { return x; }");
  const auto& proto =
      static_cast<const FunctionAST&>(*program->getBody()[0]).getProto();
  sun::semantic_analysis::QualifiedName specialized({"library"}, "identity");
  declarationNames.setName(proto, specialized);
  DeclarationNamingPass{declarationNames}.run(*program);
  DeclarationNamingPass{declarationNames}.run(*program);
  EXPECT_EQ(declarationNames.name(proto), specialized);
}

TEST(Tooling_Frontend_DeclarationNames,
     bodies_wait_for_the_enclosing_signature) {
  sun::semantic_analysis::DeclarationNames declarationNames;
  auto program = parseDeclarations(R"(
    function work(x: i32) i32 {
      enum Choice { First, Second }
      var local: i32 = x;
      return local;
    }
  )");
  DeclarationNamingPass{declarationNames}.run(*program);
  const auto& function =
      static_cast<const FunctionAST&>(*program->getBody()[0]);
  const auto& body = function.getBody();
  const auto& choice =
      static_cast<const EnumDefinitionAST&>(*body.getBody()[0]);
  const auto& local =
      static_cast<const sun::ast::VariableCreationAST&>(*body.getBody()[1]);
  EXPECT_FALSE(declarationNames.hasName(choice));
  sun::semantic_analysis::AnalysisContext context(
      std::make_shared<ProgramInterface>());
  context.enterFunctionScope("work(i32)",
                             sun::semantic_analysis::QualifiedName({}, "work"));
  sun::semantic_analysis::passes::assignLocalDeclarationName(
      declarationNames, choice, context.getCurrentScopePath());
  EXPECT_EQ(declarationNames.name(choice).scopePath,
            std::vector<std::string>({"work"}));
  EXPECT_FALSE(declarationNames.hasName(local));
}

TEST(Tooling_Frontend_DeclarationNames,
     local_types_in_overloads_stay_distinct) {
  EXPECT_EQ(executeString(R"(
    function value(x: i32) i32 {
      enum Choice { First, Second }
      var choice: Choice = Choice.First;
      if (choice == Choice.First) { return 20; }
      return 0;
    }
    function value(x: bool) i32 {
      enum Choice { First, Second }
      var choice: Choice = Choice.Second;
      if (choice == Choice.Second) { return 22; }
      return 0;
    }
    function main() i32 { return value(1) + value(true); }
  )"),
            42);
}

TEST(Tooling_Frontend_DeclarationNames, synthesized_constructors_are_named) {
  sun::semantic_analysis::DeclarationNames declarationNames;
  auto program = parseDeclarations(R"(
    module library { class Box { var value: i32 = 42; } }
  )");
  FieldInitializerPreparationPass{}.run(*program);
  DeclarationNamingPass{declarationNames}.run(*program);
  const auto& module = static_cast<ModuleAST&>(*program->getBody()[0]);
  const auto& box =
      static_cast<ClassDefinitionAST&>(*module.getBody().getBody()[0]);
  ASSERT_EQ(box.getMethods().size(), 1u);
  const auto& constructor = *box.getMethods()[0].function;
  EXPECT_TRUE(constructor.isSynthesizedConstructor());
  EXPECT_EQ(declarationNames.name(constructor.getProto()).display(),
            "library.Box.init");
}

TEST(Tooling_Frontend_DeclarationNames,
     local_types_in_specializations_stay_distinct) {
  EXPECT_EQ(executeString(R"(
    function value<T>(x: T) i32 {
      enum Choice { First, Second }
      var choice: Choice = Choice.Second;
      if (choice == Choice.Second) { return 21; }
      return 0;
    }
    function main() i32 { return value<i32>(1) + value<bool>(true); }
  )"),
            42);
}

TEST(Tooling_Frontend_DeclarationNames,
     analyzer_prepares_names_and_registers_before_bodies) {
  auto program = parseDeclarations(R"(
    function answer() i32 {
      var counter = Counter();
      return identity(counter.value);
    }
    class Counter { var value: i32 = 42; }
    function identity<T>(value: T) T { return value; }
  )");
  SemanticAnalyzer analyzer(std::make_shared<ProgramInterface>());
  sun::test::analyzeAndBuild(analyzer, *program, std::string(64, 'f'));

  const auto& counter =
      static_cast<ClassDefinitionAST&>(*program->getBody()[1]);
  ASSERT_EQ(counter.getMethods().size(), 1u);
  EXPECT_TRUE(counter.getMethods()[0].function->isSynthesizedConstructor());
  EXPECT_EQ(analyzer.state()
                .declarationNames()
                .name(counter.getMethods()[0].function->getProto())
                .display(),
            "Counter.init");
  auto* identity = static_cast<FunctionAST*>(program->getBody()[2].get());
  const auto registered = analyzer.state().lookupGenericFunction("identity");
  ASSERT_TRUE(registered);
  EXPECT_EQ(
      analyzer.state().programInterface().getDeclarationSyntax(registered),
      identity);
  EXPECT_EQ(analyzer.state().programInterface().getDeclarationName(registered),
            analyzer.state().declarationNames().name(identity->getProto()));
  EXPECT_TRUE(analyzer.state().expressionFacts().get(counter));
}

/** Registered signatures are available before invalid bodies are checked. */
TEST(Tooling_Frontend_DeclarationNames,
     collection_does_not_check_function_bodies) {
  auto program = parseDeclarations(R"(
    function answer() i32 { return missing; }
  )");
  FieldInitializerPreparationPass{}.run(*program);
  SemanticAnalyzer analyzer(std::make_shared<ProgramInterface>());
  DeclarationNamingPass{analyzer.state().declarationNames()}.run(*program);
  analyzer.prepareGenerated(*program);

  sun::semantic_analysis::passes::TypeRegistrationPass(analyzer.state())
      .run(*program);
  analyzer.declarations().bindUsingStatements(*program);
  analyzer.declarations().mergePartialClasses(*program);
  EXPECT_NO_THROW(analyzer.declarations().collectDeclarations(*program));
  EXPECT_EQ(analyzer.state().getAllFunctions("answer").size(), 1u);

  EXPECT_SUN_ERROR_WITH_MESSAGE(analyzer.bodies().analyzeBlock(*program),
                                "Unknown variable");
}

TEST(Tooling_Frontend_DeclarationNames,
     field_preparation_reaches_function_method_and_lambda_bodies) {
  auto program = parseDeclarations(R"(
    function work() void {
      class Local { var value: Unknown = 1; }
      var callback = () => void {
        class InLambda { var value: Unknown = 2; }
      };
    }
    class Host {
      method work() void {
        class InMethod { var value: Unknown = 3; }
      }
    }
  )");
  FieldInitializerPreparationPass{}.run(*program);
  size_t preparedClasses = 0;
  const auto inspect = [&](auto&& self, const sun::ast::ExprAST& node) -> void {
    if (node.getType() == sun::ast::ASTNodeType::CLASS_DEFINITION) {
      const auto& declaration = static_cast<const ClassDefinitionAST&>(node);
      if (declaration.getName() != "Host") {
        ++preparedClasses;
        ASSERT_EQ(declaration.getMethods().size(), 1u);
        const auto& constructor = *declaration.getMethods()[0].function;
        EXPECT_TRUE(constructor.isSynthesizedConstructor());
        EXPECT_EQ(constructor.getFieldInitializerCount(), 1u);
        EXPECT_EQ(constructor.getBody().getBody().size(), 1u);
      }
    }
    sun::ast::forEachChild(
        node, [&](const sun::ast::ExprAST& child) { self(self, child); });
  };
  inspect(inspect, *program);
  EXPECT_EQ(preparedClasses, 3u);
}

TEST(Tooling_Frontend_DeclarationNames,
     analyzer_checks_local_classes_without_lowering) {
  auto program = parseDeclarations(R"(
    function value<T>(x: T) i32 {
      class Local { var value: i32 = 21; }
      var local = Local();
      return local.value;
    }
    class Host {
      init() {}
      method value() i32 {
        class Local { var value: i32 = 21; }
        var local = Local();
        return local.value;
      }
    }
    function answer() i32 {
      var callback = () => i32 {
        class Local { var value: i32 = 21; }
        var local = Local();
        return local.value;
      };
      var host = Host();
      return value(1) + value(true) + host.value() + callback();
    }
  )");
  SemanticAnalyzer analyzer(std::make_shared<ProgramInterface>());
  EXPECT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *program, std::string(64, 'f')));
}

TEST(Tooling_Frontend_DeclarationNames,
     distinct_ids_do_not_allow_duplicate_names) {
  auto program = parseDeclarations(R"(
    class Item { var value: i32; }
    class Item { var value: i32; }
  )");
  SemanticAnalyzer analyzer(std::make_shared<ProgramInterface>());
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      sun::test::analyzeAndBuild(analyzer, *program, std::string(64, 'f')),
      "Redefinition of class 'Item'");
}

TEST(Tooling_Frontend_DeclarationNames,
     local_naming_does_not_walk_method_bodies) {
  sun::semantic_analysis::DeclarationNames declarationNames;
  auto program = parseDeclarations(R"(
    class Local {
      method work() void { enum Inner { First, Second } }
    }
  )");
  auto& local = static_cast<ClassDefinitionAST&>(*program->getBody()[0]);
  sun::semantic_analysis::passes::assignLocalDeclarationName(declarationNames,
                                                             local, {"owner"});
  EXPECT_TRUE(declarationNames.hasName(local));
  const auto& method = *local.getMethods()[0].function;
  EXPECT_TRUE(declarationNames.hasName(method.getProto()));
  const auto& inner =
      static_cast<const EnumDefinitionAST&>(*method.getBody().getBody()[0]);
  EXPECT_FALSE(declarationNames.hasName(inner));
}

TEST(Tooling_Frontend_DeclarationNames,
     overloaded_functions_share_names_but_not_local_type_identity) {
  auto program = parseDeclarations(R"(
    function work(x: i32) void {
      class Local {}
      interface Shape { method size() i32; }
      enum Choice { First, Second }
    }
    function work(x: bool) void {
      class Local {}
      interface Shape { method size() i32; }
      enum Choice { First, Second }
    }
  )");
  auto results = std::make_shared<ProgramInterface>();
  auto types = results->types;
  SemanticAnalyzer analyzer(results);
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *program, std::string(64, 'f')));
  const auto& first = static_cast<const FunctionAST&>(*program->getBody()[0]);
  const auto& second = static_cast<const FunctionAST&>(*program->getBody()[1]);
  EXPECT_EQ(analyzer.state().declarationNames().name(first.getProto()),
            analyzer.state().declarationNames().name(second.getProto()));
  EXPECT_EQ(
      analyzer.state().declarationNames().name(first.getProto()).lookupName(),
      "work");
  EXPECT_NE(analyzer.state().declarationRegistry().getDeclarationId(first),
            analyzer.state().declarationRegistry().getDeclarationId(second));
  for (size_t i = 0; i < first.getBody().getBody().size(); ++i) {
    const auto& a = *first.getBody().getBody()[i];
    const auto& b = *second.getBody().getBody()[i];
    EXPECT_NE(analyzer.state().declarationRegistry().getDeclarationId(a),
              analyzer.state().declarationRegistry().getDeclarationId(b));
  }
  auto a =
      types->getClass(analyzer.state().declarationRegistry().getDeclarationId(
          *(first.getBody().getBody()[0])));
  auto b =
      types->getClass(analyzer.state().declarationRegistry().getDeclarationId(
          *(second.getBody().getBody()[0])));
  EXPECT_EQ(a->getQualifiedName(), b->getQualifiedName());
  EXPECT_FALSE(sun::semantic_analysis::type_analysis::isAssignableTo(a, b));
  EXPECT_FALSE(sun::semantic_analysis::type_analysis::isAssignableTo(b, a));
  EXPECT_TRUE(sun::semantic_analysis::type_analysis::isAssignableTo(a, a));
}

TEST(Tooling_Frontend_DeclarationNames,
     module_overloads_emit_distinct_local_classes_and_methods) {
  EXPECT_EQ(executeString(R"(
    module library {
      public function value(x: i32) i32 {
        class Local {
          var value: i32 = 20;
          method read() i32 { return this.value; }
        }
        var local = Local();
        return local.read();
      }
      public function value(x: bool) i32 {
        class Local {
          var flag: bool = true;
          var value: i32 = 22;
          method read() i32 { return this.value; }
        }
        var local = Local();
        return local.read();
      }
    }
    function main() i32 { return library.value(1) + library.value(true); }
  )"),
            42);
}

TEST(Tooling_Frontend_DeclarationNames, duplicate_local_types_are_rejected) {
  EXPECT_SUN_ERROR_WITH_MESSAGE(executeString(R"(
    function main() i32 {
      class Local {}
      class Local {}
      return 0;
    }
  )"),
                                "Redefinition of class 'Local'");
}

TEST(Tooling_Frontend_DeclarationNames,
     overloaded_functions_keep_distinct_payload_enum_layouts) {
  EXPECT_EQ(executeString(R"(
    function value(x: i32) i32 {
      enum Local { Some(i32), None }
      var local = Local.Some(20);
      return match local { Local.Some(v) => v, Local.None => 0 };
    }
    function value(x: bool) i32 {
      enum Local { Some(i64, i64), None }
      var local = Local.Some(10, 12);
      return match local { Local.Some(a, b) => a + b, Local.None => 0 };
    }
    function main() i32 { return value(1) + value(true); }
  )"),
            42);
}

TEST(Tooling_Frontend_DeclarationNames,
     reopened_modules_reject_duplicate_source_names) {
  auto program = parseDeclarations(R"(
    module library { class Local {} }
    module library { class Local {} }
  )");
  SemanticAnalyzer analyzer(std::make_shared<ProgramInterface>());
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      sun::test::analyzeAndBuild(analyzer, *program, std::string(64, 'f')),
      "Redefinition of class 'Local'");
}

TEST(Tooling_Frontend_DeclarationNames,
     underscores_do_not_merge_module_variables) {
  EXPECT_EQ(executeString(R"(
    module a_b { public var c: i32 = 10; }
    module a { public var b_c: i32 = 20; }
    var a_b_c: i32 = 12;
    function main() i32 { return a_b.c + a.b_c + a_b_c; }
  )"),
            42);
}

TEST(Tooling_Frontend_DeclarationNames, specializations_keep_source_names) {
  auto program = parseDeclarations(R"(
    function identity<T>(x: T) T { return x; }
    function main() i32 {
      var first = identity<i32>(42);
      var second = identity<bool>(true);
      return first;
    }
  )");
  SemanticAnalyzer analyzer(std::make_shared<ProgramInterface>());
  sun::test::analyzeAndBuild(analyzer, *program, std::string(64, 'f'));
  const auto& source = static_cast<const FunctionAST&>(*program->getBody()[0]);
  ASSERT_EQ(
      analyzer.state()
          .programInterface()
          .specializer
          .getFunctionInstances(
              analyzer.state().declarationRegistry().getDeclarationId(source))
          .size(),
      2u);
  sun::semantic_analysis::DeclarationId previous;
  for (const auto& [id, instance] :
       analyzer.state().programInterface().specializer.getFunctionInstances(
           analyzer.state().declarationRegistry().getDeclarationId(source))) {
    ASSERT_TRUE(instance);
    EXPECT_EQ(analyzer.state().declarationNames().name(instance->getProto()),
              analyzer.state().declarationNames().name(source.getProto()));
    EXPECT_NE(id,
              analyzer.state().declarationRegistry().getDeclarationId(source));
    EXPECT_NE(id, previous);
    previous = id;
  }
}

TEST(Tooling_Frontend_DeclarationNames,
     duplicate_generic_methods_compare_binder_positions) {
  for (const auto& source :
       {"interface View { method value<T>(x: T) T; method value<U>(x: U) U; }",
        "class Box { method value<T>(x: T) T { return x; } method value<U>(x: "
        "U) U { return x; } }",
        "class Box<A> { method value<T>(x: T) T { return x; } method "
        "value<U>(x: U) U { return x; } } function main() i32 { var box = "
        "Box<i32>(); return 0; }"}) {
    auto program = parseDeclarations(source);
    SemanticAnalyzer analyzer(std::make_shared<ProgramInterface>());
    EXPECT_THROW(
        sun::test::analyzeAndBuild(analyzer, *program, std::string(64, 'f')),
        sun::support::SunError);
  }
}

/** Clearing a checked body must preserve names used by declaration lookup. */
TEST(Tooling_Frontend_DeclarationNames,
     clearing_body_facts_preserves_declaration_names) {
  auto program = parseDeclarations(R"(
    /** Return a value after declaring a body-local type. */
    function work() i32 {
      /** A local type whose name includes the enclosing callable. */
      enum Choice { First, Second }
      return 42;
    }
  )");
  auto state = std::make_shared<ProgramInterface>();
  SemanticAnalyzer analyzer(state);
  sun::test::analyzeAndBuild(analyzer, *program, std::string(64, 'f'));
  const auto& function =
      static_cast<const FunctionAST&>(*program->getBody()[0]);
  const auto& choice =
      static_cast<const EnumDefinitionAST&>(*function.getBody().getBody()[0]);
  const auto choiceId = state->declarationRegistry.getDeclarationId(choice);
  ASSERT_TRUE(choiceId);
  const auto preparedName = state->getDeclarationName(choiceId);
  ASSERT_FALSE(preparedName.empty());
  ASSERT_TRUE(analyzer.state().expressionFacts().get(choice));

  analyzer.state().expressionFacts().clearTree(function);

  EXPECT_FALSE(analyzer.state().expressionFacts().get(choice));
  EXPECT_EQ(state->getDeclarationName(choiceId), preparedName);
}
