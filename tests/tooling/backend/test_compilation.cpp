// tests/tooling/backend/test_compilation.cpp
// Tests for AOT compilation features

#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <set>
#include <string>
#include <utility>

#include "borrow_checker/borrow_checker.h"
#include "codegen/codegen.h"
#include "codegen/codegen_state.h"
#include "codegen/functions/function_registry.h"
#include "driver/driver.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Type.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/call_node.h"
#include "semantic_analysis/program/nodes/closure_node.h"
#include "semantic_analysis/program/nodes/field_node.h"
#include "semantic_analysis/program/nodes/storage_node.h"
#include "support/error.h"

using sun::driver::Driver;
using sun::support::SunError;

/**
 * Helper function to test compilation (without JIT)
 */
void compileString(const std::string& source) {
  Driver::createForAOT()->compileString(source);
}

// === Valid compilation tests ===

TEST(Tooling_Backend_Compilation, main_returns_i32) {
  EXPECT_NO_THROW(compileString(R"(
    function main() i32 {
        return 0;
    };
  )"));
}

TEST(Tooling_Backend_Compilation, main_returns_i32_with_computation) {
  EXPECT_NO_THROW(compileString(R"(
    function main() i32 {
        var x: i32 = 10;
        var y: i32 = 20;
        return x + y;
    };
  )"));
}

TEST(Tooling_Backend_Compilation, main_returns_i32_with_functions) {
  EXPECT_NO_THROW(compileString(R"(
function add(a: i32, b: i32) i32 {
        return a + b;
    };

    function main() i32 {
        return add(1, 2);
    };
  )"));
}

// === Invalid compilation tests (main must return i32) ===

TEST(Tooling_Backend_Compilation, main_returns_f64_fails) {
  EXPECT_THROW(compileString(R"(
        function main() f64 {
            return 3.14;
        };
      )"),
               SunError);
}

TEST(Tooling_Backend_Compilation, main_returns_f32_fails) {
  EXPECT_THROW(compileString(R"(
        function main() f32 {
            return 3.14;
        };
      )"),
               SunError);
}

TEST(Tooling_Backend_Compilation, main_returns_i64_fails) {
  EXPECT_THROW(compileString(R"(
        function main() i64 {
            return 42;
        };
      )"),
               SunError);
}

TEST(Tooling_Backend_Compilation, main_returns_bool_fails) {
  EXPECT_THROW(compileString(R"(
        function main() bool {
            1 < 2;
        };
      )"),
               SunError);
}

TEST(Tooling_Backend_Compilation, main_returns_string_fails) {
  EXPECT_THROW(compileString(R"(
        function main() static_ptr<u8> {
            "hello";
        };
      )"),
               SunError);
}

// Test that error message is informative
TEST(Tooling_Backend_Compilation, error_message_contains_type_info) {
  try {
    compileString(R"(
      function main() f64 {
          return 3.14;
      };
    )");
    FAIL() << "Expected SunError";
  } catch (const SunError& e) {
    std::string msg = e.what();
    EXPECT_TRUE(msg.find("i32") != std::string::npos)
        << "Error should mention i32";
    EXPECT_TRUE(msg.find("f64") != std::string::npos)
        << "Error should mention f64";
  }
}

TEST(Tooling_Backend_Compilation, function_ids_survive_symbol_renaming) {
  sun::codegen::CodegenContext context("function_ids", nullptr);
  auto driver = Driver::createForAOT();
  auto analyzed =
      driver->analyzeString("function f() void {} function g() void {}");
  ASSERT_FALSE(analyzed.error);
  ASSERT_TRUE(analyzed.semantic);
  sun::borrow_checker::BorrowChecker().check(*analyzed.semantic);
  auto checked = std::move(analyzed.semantic);
  sun::codegen::CodegenState state(context);
  state.activeProgram = checked.get();
  sun::codegen::functions::FunctionRegistry functions(state);
  sun::semantic_analysis::program::DeclarationId first, second;
  for (auto id : checked->declarations().ids()) {
    const auto& declaration = checked->declarations().getDefinedRecord(id);
    if (declaration.name == "f") {
      first = id;
    }
    if (declaration.name == "g") {
      second = id;
    }
  }
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  auto* signature = llvm::FunctionType::get(
      llvm::Type::getVoidTy(context.getContext()), false);
  auto* original =
      llvm::Function::Create(signature, llvm::Function::ExternalLinkage, "f",
                             context.mainModule.get());
  functions.registerFunction(first, original);
  original->setName("renamed");
  auto* replacement =
      llvm::Function::Create(signature, llvm::Function::ExternalLinkage, "f",
                             context.mainModule.get());
  functions.registerFunction(second, replacement);
  EXPECT_EQ(functions.lookupFunctionById(first), original);
  EXPECT_EQ(functions.lookupFunctionById(second), replacement);
  EXPECT_ANY_THROW(functions.registerFunction(first, replacement));
  original->eraseFromParent();
  EXPECT_ANY_THROW(functions.lookupFunctionById(first));
  functions.registerFunction(first, replacement);
  EXPECT_EQ(functions.lookupFunctionById(first), replacement);
  EXPECT_ANY_THROW(functions.lookupFunctionById(
      sun::semantic_analysis::program::DeclarationId{}));
}

/** Checks selected semantic identities through execution. */
TEST(Tooling_Backend_Compilation,
     generic_method_calls_publish_selected_targets) {
  auto driver = Driver::createForJIT();
  size_t checked = 0;
  const std::string source = R"(
    class Box {
      public method identity<T>(value: T) T { return value; }
    }
    function main() i32 {
      var box = Box();
      return box.identity<i32>(19) + box.identity(23);
    }
  )";
  auto analysis = driver->analyzeString(source);
  ASSERT_FALSE(analysis.error) << analysis.error->what();
  ASSERT_NE(analysis.semantic, nullptr);
  const auto& program = *analysis.semantic;
  using namespace sun::semantic_analysis::program;
  for (auto id : program.tree().ids()) {
    const auto& node = program.tree().node(id);
    DeclarationId target;
    if (const auto* call = dynamic_cast<const CallNode*>(&node)) {
      target = call->callee;
    }
    if (target &&
        program.declarations().getDefinedRecord(target).name == "identity") {
      ++checked;
    }
  }
  auto value = driver->executeString(source);
  EXPECT_EQ(value, 42);
  EXPECT_EQ(checked, 2u);
}

/** Checks selected semantic identities through execution. */
TEST(Tooling_Backend_Compilation,
     variadic_method_calls_publish_selected_targets) {
  auto driver = Driver::createForJIT();
  size_t checked = 0;
  const std::string source = R"(
    function main() i32 {
      var factory = Factory();
      return factory.create<Point>(42, 3, 4);
    }
    class Point {
      init(x: i32, y: i32) {}
    }
    class Factory {
      public method create<T>(tag: i32, args...: _params_of<T>) i32 {
        return tag;
      }
    }
  )";
  auto analysis = driver->analyzeString(source);
  ASSERT_FALSE(analysis.error) << analysis.error->what();
  ASSERT_NE(analysis.semantic, nullptr);
  const auto& program = *analysis.semantic;
  using namespace sun::semantic_analysis::program;
  for (auto id : program.tree().ids()) {
    const auto& node = program.tree().node(id);
    DeclarationId target;
    if (const auto* call = dynamic_cast<const CallNode*>(&node)) {
      target = call->callee;
    }
    if (target &&
        program.declarations().getDefinedRecord(target).name == "create") {
      ++checked;
    }
  }
  auto value = driver->executeString(source);
  EXPECT_EQ(value, 42);
  EXPECT_EQ(checked, 1u);
}

/** Checks selected semantic identities through execution. */
TEST(Tooling_Backend_Compilation,
     direct_bound_and_interface_methods_publish_targets) {
  auto driver = Driver::createForJIT();
  size_t checked = 0;
  const std::string source = R"(
    interface Value { public method value(x: i32) i32; }
    class Box implements Value {
      public method value(x: bool) i32 { return 100; }
      public method value(x: i32) i32 { return x; }
    }
    function dynamicValue(x: ref Value) i32 { return x.value(14); }
    function main() i32 {
      var box = Box();
      var direct = box.value(13) + dynamicValue(box);
      var bound: <'_>(i32) => i32 = box.value;
      return direct + bound(15);
    }
  )";
  auto analysis = driver->analyzeString(source);
  ASSERT_FALSE(analysis.error) << analysis.error->what();
  ASSERT_NE(analysis.semantic, nullptr);
  const auto& program = *analysis.semantic;
  using namespace sun::semantic_analysis::program;
  for (auto id : program.tree().ids()) {
    const auto& node = program.tree().node(id);
    DeclarationId target;
    if (const auto* call = dynamic_cast<const CallNode*>(&node)) {
      target = call->callee;
    }
    if (const auto* closure = dynamic_cast<const ClosureNode*>(&node);
        closure && closure->boundMethod) {
      target = closure->function;
    }
    if (target &&
        program.declarations().getDefinedRecord(target).name == "value") {
      ++checked;
    }
  }
  auto result = driver->executeString(source);
  EXPECT_EQ(result, 42);
  EXPECT_EQ(checked, 3u);
}

/** Checks selected semantic identities through execution. */
TEST(Tooling_Backend_Compilation, default_wrappers_have_distinct_targets) {
  auto driver = Driver::createForJIT();
  std::set<size_t> targets;
  const std::string source = R"(
    interface Value { public method value() i32 { return 21; } }
    class First implements Value {}
    class Second implements Value {}
    function main() i32 {
      var first = First();
      var second = Second();
      return first.value() + second.value();
    }
  )";
  auto analysis = driver->analyzeString(source);
  ASSERT_FALSE(analysis.error) << analysis.error->what();
  ASSERT_NE(analysis.semantic, nullptr);
  const auto& program = *analysis.semantic;
  using namespace sun::semantic_analysis::program;
  for (auto id : program.tree().ids()) {
    const auto& node = program.tree().node(id);
    DeclarationId target;
    if (const auto* call = dynamic_cast<const CallNode*>(&node)) {
      target = call->callee;
    }
    if (target &&
        program.declarations().getDefinedRecord(target).name == "value") {
      targets.insert(target.index());
    }
  }
  auto result = driver->executeString(source);
  EXPECT_EQ(result, 42);
  EXPECT_EQ(targets.size(), 2u);
}

/** Checks selected semantic identities through execution. */
TEST(Tooling_Backend_Compilation, storage_operations_publish_selected_targets) {
  auto driver = Driver::createForJIT();
  size_t checked = 0;
  const std::string source = R"(
    var counter: i32 = 10;
    function read(value: i32) i32 {
      var outer = [ref value]() => i32 { return value; };
      if (true) { var value: i32 = 7; counter = counter + value; }
      return outer() + counter;
    }
    function main() i32 { return read(25); }
  )";
  auto analysis = driver->analyzeString(source);
  ASSERT_FALSE(analysis.error) << analysis.error->what();
  ASSERT_NE(analysis.semantic, nullptr);
  const auto& program = *analysis.semantic;
  using namespace sun::semantic_analysis::program;
  for (auto id : program.tree().ids()) {
    const auto& node = program.tree().node(id);
    DeclarationId target;
    if (const auto* storage = dynamic_cast<const StorageNode*>(&node)) {
      target = storage->declaration;
    }
    if (target &&
        (program.declarations().getDefinedRecord(target).name == "value" ||
         program.declarations().getDefinedRecord(target).name == "counter")) {
      ++checked;
    }
  }
  EXPECT_EQ(driver->executeString(source), 42);
  EXPECT_GE(checked, 3u);
}

/** Checks selected semantic identities through execution. */
TEST(Tooling_Backend_Compilation, field_operations_publish_selected_targets) {
  auto driver = Driver::createForJIT();
  size_t checked = 0;
  const std::string source = R"(
    class Pair { public var left: i32; public var right: i32; }
    function main() i32 {
      var pair: Pair = { left: 20, right: 1 };
      pair.right = 22;
      return pair.left + pair.right;
    }
  )";
  auto analysis = driver->analyzeString(source);
  ASSERT_FALSE(analysis.error) << analysis.error->what();
  ASSERT_NE(analysis.semantic, nullptr);
  const auto& program = *analysis.semantic;
  using namespace sun::semantic_analysis::program;
  for (auto id : program.tree().ids()) {
    const auto& node = program.tree().node(id);
    DeclarationId target;
    if (const auto* field = dynamic_cast<const FieldNode*>(&node)) {
      target = field->field;
    }
    if (target &&
        (program.declarations().getDefinedRecord(target).name == "left" ||
         program.declarations().getDefinedRecord(target).name == "right")) {
      ++checked;
    }
  }
  EXPECT_EQ(driver->executeString(source), 42);
  EXPECT_GT(checked, 0u);
}

/** Checks selected semantic identities through execution. */
TEST(Tooling_Backend_Compilation, callable_field_uses_selected_storage) {
  auto driver = Driver::createForJIT();
  size_t checked = 0;
  const std::string source = R"(
    function twice(value: i32) i32 { return value * 2; }
    class Handler {
      var callback: function (i32) i32;
      init(callback: function (i32) i32) { this.callback = callback; }
      method run(value: i32) i32 { return this.callback(value); }
    }
    function main() i32 { var handler = Handler(twice); return handler.run(21); }
  )";
  auto analysis = driver->analyzeString(source);
  ASSERT_FALSE(analysis.error) << analysis.error->what();
  ASSERT_NE(analysis.semantic, nullptr);
  const auto& program = *analysis.semantic;
  using namespace sun::semantic_analysis::program;
  for (auto id : program.tree().ids()) {
    const auto& node = program.tree().node(id);
    DeclarationId target;
    if (const auto* field = dynamic_cast<const FieldNode*>(&node)) {
      target = field->field;
    }
    if (target &&
        program.declarations().getDefinedRecord(target).name == "callback") {
      ++checked;
    }
  }
  EXPECT_EQ(driver->executeString(source), 42);
  EXPECT_GT(checked, 0u);
}
