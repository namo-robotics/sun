#include <gtest/gtest.h>
#include <llvm/ADT/ScopeExit.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "ast.pb.h"
#include "ast/source_file_ast.h"
#include "ast/type_annotation.h"
#include "ast/using_ast.h"
#include "ast/variable_creation_ast.h"
#include "ast/variable_reference_ast.h"
#include "driver/driver.h"
#include "driver/execution_utils.h"
#include "driver/sun_value.h"
#include "google/protobuf/descriptor.h"
#include "google/protobuf/message.h"
#include "llvm/IR/LLVMContext.h"
#include "moon_bundling/library_cache.h"
#include "moon_bundling/moon.h"
#include "moon_bundling/moon_builder.h"
#include "moon_bundling/moon_import.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program_interface.h"
#include "serialization/ast_deserializer.h"
#include "serialization/ast_serializer.h"
#include "serialization/metadata_references.h"
#include "support/error.h"
#include "types/type.h"

using sun::moon_bundling::MoonBuilder;
using sun::moon_bundling::MoonImport;
using sun::moon_bundling::MoonReader;
using sun::semantic_analysis::PersistentDeclarationId;
using sun::semantic_analysis::PersistentTypeId;

using sun::ast::VariableCreationAST;
using sun::driver::compileFiles;
using sun::driver::Driver;
using sun::driver::executeString;
using sun::driver::initTestEnvironment;
using sun::support::SunError;

/** Keeps test fixtures and helpers local to this source file. */
namespace {

/** Write independent source files for one import-scoping test. */
std::vector<std::string> writeImportSources(
    const std::vector<std::string>& sources) {
  const auto* test = ::testing::UnitTest::GetInstance()->current_test_info();
  auto dir = std::filesystem::current_path() / "tmp" / "file_import_tests" /
             test->name();
  std::filesystem::create_directories(dir);
  std::vector<std::string> paths;
  for (size_t i = 0; i < sources.size(); ++i) {
    auto path = dir / (std::to_string(i) + ".sun");
    std::ofstream(path) << sources[i];
    paths.push_back(path.string());
  }
  return paths;
}

/** Verify rejection is independent of source-file ordering. */
void rejectBothOrders(std::vector<std::string> paths) {
  EXPECT_SUN_ERROR_WITH_MESSAGE(compileFiles(paths), "Unknown");
  std::reverse(paths.begin(), paths.end());
  EXPECT_SUN_ERROR_WITH_MESSAGE(compileFiles(paths), "Unknown");
}

}  // namespace

/** Analysis retains file and fragment syntax while sharing module identity. */
TEST(Modules_FileImports, retains_source_files_and_module_fragments) {
  const auto paths = writeImportSources({R"(
    /** First fragment of the shared module. */
    module app {}
    /** Reopens the module in the same file. */
    module app {}
  )", R"(
    /** Reopens the module in a second file. */
    module app {}
  )"});
  auto driver = Driver::createForJIT();
  auto program = driver->analyzeFiles(paths);
  ASSERT_FALSE(program.error.has_value());
  ASSERT_NE(program.semantic, nullptr);
  ASSERT_EQ(program.ast->getBody().size(), 2u);
  const auto* first = dynamic_cast<const sun::ast::SourceFileAST*>(
      program.ast->getBody()[0].get());
  const auto* second = dynamic_cast<const sun::ast::SourceFileAST*>(
      program.ast->getBody()[1].get());
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  EXPECT_NE(first->getSourceFileId(), second->getSourceFileId());
  ASSERT_EQ(first->getBody().size(), 2u);
  ASSERT_EQ(second->getBody().size(), 1u);
  const auto& declarations = program.programInterface->declarationRegistry;
  const auto module = declarations.getDeclarationId(*first->getBody()[0]);
  ASSERT_TRUE(module);
  EXPECT_EQ(declarations.getDeclarationId(*first->getBody()[1]), module);
  EXPECT_EQ(declarations.getDeclarationId(*second->getBody()[0]), module);
}

/** File-list startup retains module grouping without changing syntax ownership. */
TEST(Modules_FileImports, retained_files_preserve_initialization_order) {
  const auto paths = writeImportSources({R"(
    /** Runs after every module initializer despite appearing first in source. */
    var root: i32 = trace.record(3);
    /** Records initialization side effects. */
    module trace {
      public var sequence: i32 = 0;
      /** Appends a digit to the initialization trace. */
      public function record(digit: i32) i32 {
        sequence = sequence * 10 + digit;
        return sequence;
      }
    }
    /** Its fragments initialize before the next logical module. */
    module earlier { var first: i32 = trace.record(2); }
    /** Initializes after both earlier fragments. */
    module later { var value: i32 = trace.record(1); }
    /** Returns the completed trace. */
    function main() i32 { return trace.sequence; }
  )", R"(
    /** Remains grouped with the first file's earlier fragment. */
    module earlier { var second: i32 = trace.record(4); }
  )"});
  EXPECT_EQ(Driver::createForJIT()->executeFiles(paths), 2413);
}

TEST(Modules_FileImports, top_level_import_does_not_reach_another_file) {
  for (const auto& import : {"using lib;", "using lib.answer;"}) {
    auto paths =
        writeImportSources({std::string(import) + R"(
          public module lib {
            public function answer() i32 { return 42; }
          }
          function local() i32 { return answer(); }
        )",
                            "function main() i32 { return answer(); }"});
    rejectBothOrders(paths);
  }
}

TEST(Modules_FileImports, merged_module_import_does_not_reach_another_file) {
  auto paths = writeImportSources({R"(
    public module lib {
      public class Value { var n: i32; }
    }
    public module app {
      using lib;
      function local(v: ref Value) i32 { return 1; }
    }
  )",
                                   R"(
    public module app {
      module inner {
        class Holder { var value: Value; }
      }
    }
    function main() i32 { return 0; }
  )"});
  rejectBothOrders(paths);
}

TEST(Modules_FileImports,
     imports_reach_same_file_fields_signatures_and_bodies) {
  auto paths = writeImportSources({R"(
    public module lib {
      public class Value { var n: i32; }
      public function answer() i32 { return 42; }
    }
  )",
                                   R"(
    public module app {
      module inner {
        class Holder { var value: Value; }
        function take(v: ref Value) i32 { return answer(); }
      }
    }
    using lib;
    function main() i32 { return answer(); }
  )"});
  EXPECT_NO_THROW(compileFiles(paths));
  std::reverse(paths.begin(), paths.end());
  EXPECT_NO_THROW(compileFiles(paths));
}

TEST(Modules_FileImports, distinct_imports_do_not_create_cross_file_ambiguity) {
  auto paths = writeImportSources({R"(
    public module left {
      public class Value { var n: i32; }
    }
    using left;
    public module app {
      function first(v: ref Value) i32 { return 1; }
    }
  )",
                                   R"(
    public module right {
      public class Value { var n: i64; }
    }
    using right;
    public module app {
      function second(v: ref Value) i32 { return 2; }
    }
    function main() i32 { return 0; }
  )"});
  EXPECT_NO_THROW(compileFiles(paths));
  std::reverse(paths.begin(), paths.end());
  EXPECT_NO_THROW(compileFiles(paths));
}

TEST(Modules_FileImports, qualified_names_and_shared_declarations_still_work) {
  auto paths = writeImportSources({R"(
    public module lib { public function answer() i32 { return 42; } }
    public module app { function first() i32 { return lib.answer(); } }
  )",
                                   R"(
    public module app { public function second() i32 { return first(); } }
    function main() i32 { return app.second(); }
  )"});
  EXPECT_NO_THROW(compileFiles(paths));
}

TEST(Modules_FileImports, generic_definitions_keep_their_file_imports) {
  auto paths = writeImportSources({R"(
    public module lib {
      public class Value { var n: i32; }
      public function answer() i32 { return 42; }
    }
    using lib;
    public module app {
      public class Box<T> {
        var value: Value;
        public method get() i32 { return answer(); }
        public method generic<U>() i32 { return answer(); }
      }
      public enum Choice<T> { Empty, Item(Value) }
      public interface View<T> { method get(v: ref Value) i32; }
      public function result<T>() i32 { return answer(); }
      public function consume<T>(v: ref Box<T>) i32 { return v.get(); }
    }
  )",
                                   R"(
    public module other { public function answer() i32 { return 7; } }
    using other;
    function inspect(v: ref app.Box<i32>, c: app.Choice<i32>,
                     view: ref app.View<i32>) i32 {
      return v.generic<i64>() + app.consume<i32>(v);
    }
    function main() i32 { return app.result<i32>(); }
  )"});
  EXPECT_NO_THROW(compileFiles(paths));
  std::reverse(paths.begin(), paths.end());
  EXPECT_NO_THROW(compileFiles(paths));
}

TEST(Modules_FileImports, caller_import_cannot_repair_a_generic_definition) {
  auto paths = writeImportSources({R"(
    public module lib { public function answer() i32 { return 42; } }
    public module app {
      public function result<T>() i32 { return answer(); }
    }
  )",
                                   R"(
    using lib;
    function main() i32 { return app.result<i32>(); }
  )"});
  rejectBothOrders(paths);
}

TEST(Modules_FileImports, imports_preserve_lexical_scope) {
  EXPECT_THROW(executeString(R"(
    public module lib { public function answer() i32 { return 42; } }
    module app { using lib; function local() i32 { return answer(); } }
    function main() i32 { return answer(); }
  )"),
               SunError);
  EXPECT_THROW(executeString(R"(
    public module lib { public function answer() i32 { return 42; } }
    function local() i32 { using lib; return answer(); }
    function main() i32 { return answer(); }
  )"),
               SunError);
}

TEST(Modules_FileImports,
     bundle_keeps_file_imports_and_generic_definition_context) {
  auto paths = writeImportSources({R"(
    manifest { source_files: ["1.sun", "2.sun"] }
  )",
                                   R"(
    public module left {
      public function answer() i32 { return 40; }
      public class Value { var n: i32; }
    }
    using left.answer;
    using left.Value;
    public module api {
      public class Holder { var value: Value; }
      public function first<T>() i32 { return answer(); }
    }
  )",
                                   R"(
    public module right { public function answer() i32 { return 2; } }
    using right;
    public module api {
      public function second<T>() i32 { return answer(); }
    }
  )"});
  initTestEnvironment();
  auto moon = std::filesystem::path(paths[0]).parent_path() / "library.moon";
  ASSERT_NO_THROW(MoonBuilder::build(paths[0], moon));
  auto driver = Driver::createForJIT("file_import_bundle");
  driver->setMoonImports({MoonImport(moon.string())});
  EXPECT_EQ(driver->executeString(R"(
    public module caller { public function answer() i32 { return 99; } }
    using caller;
    function main() i32 { return api.first<i32>() + api.second<i32>(); }
  )"),
            42);
}

TEST(Modules_FileImports, interpolation_keeps_enclosing_file_imports) {
  EXPECT_EQ(sun::driver::executeStringWithStdlib(R"(
using std;

public module lib {

  public function answer() i32 {
    return 42;
  }
}
using lib;

/** Runs the fixture with explicit error propagation. */
function main() i32 throws {
  var text =  `${answer()}`;
  return _convert<i32>(text.length());
}
)"),
            2);
}

TEST(Modules_FileImports, different_bundles_remap_overlapping_file_ids) {
  auto paths = writeImportSources({R"(
    public module left_impl { public function answer() i32 { return 40; } }
    using left_impl;
    public module left_api {
      public function result<T>() i32 { return answer(); }
    }
  )",
                                   R"(
    public module right_impl { public function answer() i32 { return 2; } }
    using right_impl;
    public module right_api {
      public function result<T>() i32 { return answer(); }
    }
  )"});
  initTestEnvironment();
  auto dir = std::filesystem::path(paths[0]).parent_path();
  auto left = dir / "left.moon";
  auto right = dir / "right.moon";
  ASSERT_NO_THROW(MoonBuilder::build(paths[0], left));
  ASSERT_NO_THROW(MoonBuilder::build(paths[1], right));
  auto driver = Driver::createForJIT("separate_bundle_file_ids");
  driver->setMoonImports(
      {MoonImport(left.string()), MoonImport(right.string())});
  EXPECT_EQ(driver->executeString(R"(
    function main() i32 {
      return left_api.result<i32>() + right_api.result<i32>();
    }
  )"),
            42);
}

TEST(Modules_FileImports, same_file_ambiguity_is_still_reported) {
  EXPECT_THROW(executeString(R"(
    public module left { public class Value { var n: i32; } }
    public module right { public class Value { var n: i64; } }
    using left;
    using right;
    function take(v: ref Value) i32 { return 0; }
    function main() i32 { return 0; }
  )"),
               SunError);
}

TEST(Modules_FileImports, targeted_import_does_not_import_other_symbols) {
  EXPECT_THROW(executeString(R"(
    public module lib {
      public function first() i32 { return 1; }
      public function second() i32 { return 2; }
    }
    using lib.first;
    function main() i32 { return second(); }
  )"),
               SunError);
}

/** Keeps test fixtures and helpers local to this source file. */
namespace {
/** Inspect canonical module annotations throughout exported metadata. */
void visitModuleReferences(
    const google::protobuf::Message& message,
    const std::function<void(const PersistentDeclarationId&)>& visit) {
  if (message.GetDescriptor() == sun::proto::ast::ASTNode::descriptor()) {
    const auto& node = static_cast<const sun::proto::ast::ASTNode&>(message);
    if (node.has_module_declaration_persistent_id()) {
      visit(PersistentDeclarationId::fromString(
          node.module_declaration_persistent_id()));
    }
  }
  auto* reflection = message.GetReflection();
  std::vector<const google::protobuf::FieldDescriptor*> fields;
  reflection->ListFields(message, &fields);
  for (const auto* field : fields) {
    if (field->cpp_type() !=
        google::protobuf::FieldDescriptor::CPPTYPE_MESSAGE) {
      continue;
    }
    if (field->is_repeated()) {
      for (int i = 0; i < reflection->FieldSize(message, field); ++i) {
        visitModuleReferences(reflection->GetRepeatedMessage(message, field, i),
                              visit);
      }
    } else {
      visitModuleReferences(reflection->GetMessage(message, field), visit);
    }
  }
}

/** Find the original key exported for a source declaration. */
PersistentDeclarationId exportedKey(MoonReader& reader,
                                    const std::string& name) {
  for (const auto& module : reader.listModules()) {
    for (const auto& record : reader.getMetadata(module)->declarations()) {
      if (record.name() == name) {
        return PersistentDeclarationId::fromString(record.persistent_id());
      }
    }
  }
  throw std::runtime_error("Missing exported declaration: " + name);
}

/** Independent bundle versions used to test nominal metadata identities. */
class MoonExactTypes : public ::testing::Test {
 protected:
  std::filesystem::path dir;
  std::string b1, b2, a;

  /** Builds a bundle with explicit dependencies and an optional artifact ID. */
  std::string bundle(const std::string& name, const std::string& source,
                     std::vector<MoonImport> imports = {},
                     std::string artifactId = {}) {
    auto path = dir / (name + ".sun");
    std::ofstream(path) << source;
    auto output = dir / (name + ".moon");
    sun::moon_bundling::MoonBuildOptions options;
    options.extraMoons = std::move(imports);
    options.artifactId = std::move(artifactId);
    MoonBuilder::build(path.string(), output, options);
    return output.string();
  }

  /** Prepares the files and compiler state needed by each test. */
  void SetUp() override {
    initTestEnvironment();
    dir = std::filesystem::current_path() / "tmp" / "exact_types" /
          ::testing::UnitTest::GetInstance()->current_test_info()->name();
    std::filesystem::create_directories(dir);
    b1 = bundle("b1", R"(
      public module b {
        public class Value { public var n: i32; }
        public function version() i32 { return 1; }
      }
    )");
    b2 = bundle("b2", R"(
      public module b {
        public class Value { public var n: i32; }
        public function version() i32 { return 2; }
      }
    )");
    a = bundle("a", R"(
      public module a {
        public function read(value: const ref b.Value) i32 { return value.n; }
        /** Returns a value from the embedded dependency. */
        public function make() b.Value { return b.Value(); }
        /** Calls the dependency revision used to build this bundle. */
        public function version() i32 { return b.version(); }
      }
    )",
               {MoonImport(b1)});
  }

  /** Compile or execute an application with its explicit import list. */
  sun::driver::SunValue run(std::vector<MoonImport> imports,
                            const std::string& source) {
    auto driver = Driver::createForJIT("exact_types");
    driver->setMoonImports(imports);
    return driver->executeString(source);
  }
};
}  // namespace

/** Embedded declarations work without making dependency names visible. */
TEST_F(MoonExactTypes, embedded_dependency_needs_no_explicit_import) {
  EXPECT_EQ(run({MoonImport(a)}, R"(
    function main() i32 {
      var value = a.make();
      value.n = 42;
      return a.read(value);
    }
  )"),
            42);
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      run({MoonImport(a)}, "function main() i32 { return b.version(); }"),
      "Unknown");
}

TEST_F(MoonExactTypes, exact_version_works_in_either_import_order) {
  const std::string source = R"(
    function main() i32 {
      var value: b.Value = { n: 42 };
      return a.read(value);
    }
  )";
  EXPECT_EQ(run({MoonImport(a), MoonImport(b1)}, source), 42);
  EXPECT_EQ(run({MoonImport(b1), MoonImport(a)}, source), 42);
}

/** An explicit revision does not replace the dependency retained by a bundle.
 */
TEST_F(MoonExactTypes, explicit_revision_preserves_embedded_dependency) {
  EXPECT_EQ(run({MoonImport(a), MoonImport(b2)}, R"(
    function main() i32 {
      var value = a.make();
      value.n = 42;
      return a.read(value) + a.version() * 10 + b.version();
    }
  )"),
            54);
  EXPECT_THROW(run({MoonImport(a), MoonImport(b2)}, R"(
    function main() i32 {
      var value: b.Value = { n: 42 };
      return a.read(value);
    }
  )"),
               SunError);
}

TEST_F(MoonExactTypes, aliased_equal_layout_versions_remain_distinct) {
  auto imports =
      std::vector<MoonImport>{MoonImport(a), MoonImport(b1, "b", "old_b"),
                              MoonImport(b2, "b", "new_b")};
  EXPECT_EQ(run(imports, R"(
    function main() i32 {
      var value: old_b.Value = { n: 42 };
      return a.read(value) + old_b.version() + new_b.version();
    }
  )"),
            45);
  EXPECT_THROW(run(imports, R"(
    function main() i32 {
      var value: new_b.Value = { n: 42 };
      return a.read(value);
    }
  )"),
               SunError);
}

TEST_F(MoonExactTypes,
       implementation_only_dependency_needs_no_declaration_import) {
  auto implementation = bundle("implementation", R"(
    using b;
    public module implementation {
      public function result() i32 { return version(); }
    }
  )",
                               {MoonImport(b1)});
  EXPECT_EQ(run({MoonImport(implementation)}, R"(
    function main() i32 { return implementation.result(); }
  )"),
            1);
}

TEST_F(MoonExactTypes,
       build_time_aliases_survive_in_generic_definition_context) {
  auto generic = bundle("generic", R"(
    using original;
    public module generic {
      public function result<T>(value: const ref Value) i32 {
        return value.n + original.version();
      }
    }
  )",
                        {MoonImport(b1, "b", "original")});
  EXPECT_EQ(run({MoonImport(generic), MoonImport(b1, "b", "application")},
                R"(
    function main() i32 {
      var value: application.Value = { n: 41 };
      return generic.result<i32>(value);
    }
  )"),
            42);
}

TEST_F(MoonExactTypes,
       recursive_metadata_keeps_hash_paths_and_symbolic_parameters) {
  auto shapes = bundle("shapes", R"(
    using b;
    public module shapes {
      declare HiddenAlias = Value;
      public class Unused<T> {
        var direct: HiddenAlias;
        var pointer: raw_ptr<Value>;
        var static_pointer: static_ptr<Value>;
        var values: array<Value, 2, 3>;
        var callback: function (const ref Value) Value;
        var closure: (const ref Value) => Value;
        var parameter: T;
      }
      public enum Payload<T> { Some(Value, T), None }
      public interface Contract { public var value: Value; }
      public var inferred = b.Value();
    }
  )",
                       {MoonImport(b1)});
  auto dependency = MoonReader::open(b1);
  auto reader = MoonReader::open(shapes);
  ASSERT_TRUE(dependency);
  ASSERT_TRUE(reader);
  auto requiredHash =
      dependency->getMetadata(dependency->listModules()[0])->content_hash();
  size_t references = 0;
  bool symbolic = false, inferred = false, array = false;
  for (const auto& key : reader->listModules()) {
    const auto* md = reader->getMetadata(key);
    sun::serialization::visitDeclarationKeys(
        *md, [&](const auto& ref, auto, const auto& name) {
          if (name.find("Value") == std::string::npos) {
            return;
          }
          EXPECT_EQ(ref, exportedKey(*dependency, "Value"));
          ++references;
        });
    for (const auto& cls : md->classes()) {
      for (const auto& field : cls.fields()) {
        if (field.name() == "parameter") {
          symbolic = field.type().base_name() == "T" &&
                     !field.type().has_declaration_persistent_id();
        }
        if (field.name() == "values") {
          array = field.type().array_dimensions_size() == 2 &&
                  field.type().array_dimensions(0).size() == 2 &&
                  field.type().array_dimensions(1).size() == 3;
        }
      }
    }
    for (const auto& global : md->globals()) {
      inferred = global.has_type_annotation() &&
                 global.type_annotation().has_declaration_persistent_id() &&
                 !global.has_value();
    }
  }
  EXPECT_GE(references, 9);
  EXPECT_TRUE(symbolic);
  EXPECT_TRUE(inferred);
  EXPECT_TRUE(array);
  EXPECT_EQ(run({MoonImport(shapes)}, "function main() i32 { return 0; }"), 0);
  EXPECT_EQ(run({MoonImport(shapes), MoonImport(b1, "b", "renamed")},
                "function main() i32 { return 0; }"),
            0);
}

TEST_F(MoonExactTypes, nested_module_alias_preserves_compiled_symbols) {
  auto nested = bundle("nested", R"(
    public module outer {
      public module inner {
        public class Value { public var n: i32; }
        public function read(value: const ref Value) i32 { return value.n; }
      }
    }
  )");
  EXPECT_EQ(run({MoonImport(nested, "outer", "other")}, R"(
    function main() i32 {
      var value: other.inner.Value = { n: 42 };
      return other.inner.read(value);
    }
  )"),
            42);
}

TEST_F(MoonExactTypes,
       generic_templates_interfaces_and_constraints_keep_their_version) {
  const auto definitions = [](int version) {
    return std::string(R"(
      public module dep {
        public interface Marker { public method value() i32; }
        public class Item implements Marker {
          public method value() i32 { return )") +
           std::to_string(version) + R"(; }
        }
        public class Box<T> { public var item: T; }
        public interface View<T> { public var item: T; }
        public enum Maybe<T> { Some(T), None }
      }
    )";
  };
  auto first = bundle("dep1", definitions(1));
  auto second = bundle("dep2", definitions(2));
  auto api = bundle("api", R"(
    using dep;
    public module api {
      public class Adapter implements Marker {
        public method value() i32 { return 42; }
      }
      public function constrained<T: Marker>(value: const ref T) i32 { return 42; }
      public function take_box(value: const ref dep.Box<i32>) i32 { return value.item; }
      public function take_enum(value: dep.Maybe<i32>) i32 { return 42; }
      public class Unused<T> { var contract: dep.View<T>; }
    }
  )",
                    {MoonImport(first)});
  auto imports = std::vector<MoonImport>{MoonImport(api),
                                         MoonImport(first, "dep", "old_dep"),
                                         MoonImport(second, "dep", "new_dep")};
  EXPECT_EQ(run(imports, R"(
    function main() i32 {
      var box: old_dep.Box<i32> = { item: 42 };
      var value = old_dep.Item();
      var optional: old_dep.Maybe<i32> = old_dep.Maybe.None;
      return api.take_box(box) + api.constrained<old_dep.Item>(value) + api.take_enum(optional);
    }
  )"),
            126);
  EXPECT_THROW(run(imports, R"(
    function main() i32 {
      var box: new_dep.Box<i32> = { item: 42 };
      return api.take_box(box);
    }
  )"),
               SunError);
  EXPECT_SUN_ERROR_WITH_MESSAGE(run(imports, R"(
    function main() i32 {
      var value = new_dep.Item();
      return api.constrained<new_dep.Item>(value);
    }
  )"),
                                "does not satisfy constraint");
  EXPECT_THROW(run(imports, R"(
    function main() i32 {
      var optional: new_dep.Maybe<i32> = new_dep.Maybe.None;
      return api.take_enum(optional);
    }
  )"),
               SunError);
}

TEST_F(MoonExactTypes,
       different_layout_version_cannot_satisfy_exported_signature) {
  auto wider = bundle("wider", R"(
    public module b { public class Value { public var n: i64; public var extra: i64; } }
  )");
  EXPECT_THROW(run({MoonImport(a), MoonImport(b1, "b", "old_b"),
                    MoonImport(wider, "b", "wide_b")},
                   R"(
    function main() i32 {
      var value: wide_b.Value = { n: 42, extra: 7 };
      return a.read(value);
    }
  )"),
               SunError);
}

TEST_F(MoonExactTypes, incorrect_declaration_kind_is_rejected_before_codegen) {
  auto contracts = bundle("contracts", R"(
    public module contracts {
      public interface Marker { public method value() i32; }
      public class Adapter<T> implements Marker {
        public method value() i32 { return 42; }
      }
      public function constrained<T: Marker>(value: const ref T) i32 { return 42; }
    }
  )");
  auto dependency = MoonReader::open(b1);
  ASSERT_TRUE(dependency);
  auto hash =
      dependency->getMetadata(dependency->listModules()[0])->content_hash();
  auto wrongName = exportedKey(*dependency, "Value");
  for (bool constraint : {false, true}) {
    SCOPED_TRACE(constraint ? "constraint" : "implemented interface");
    auto reader = MoonReader::open(contracts);
    ASSERT_TRUE(reader);
    llvm::LLVMContext context;
    auto module = reader->loadModule(reader->listModules()[0], context);
    ASSERT_TRUE(module);
    sun::moon_bundling::MoonWriter writer(
        reader->getMetadata(reader->listModules()[0])->content_hash());
    bool changed = false;
    for (const auto& key : reader->listModules()) {
      auto md = *reader->getMetadata(key);
      if (constraint) {
        for (auto& function : *md.mutable_functions()) {
          for (auto& param : *function.mutable_proto()->mutable_type_params()) {
            param.set_declaration_persistent_id(wrongName.encoding());
            changed = true;
          }
        }
      } else {
        for (auto& cls : *md.mutable_classes()) {
          for (auto& impl : *cls.mutable_implemented_interfaces()) {
            impl.set_declaration_persistent_id(wrongName.encoding());
            changed = true;
          }
        }
      }
      writer.addModule(*module, md);
    }
    ASSERT_TRUE(changed);
    auto malformed = dir / "wrong_kind.moon";
    ASSERT_TRUE(writer.write(malformed));
    EXPECT_SUN_ERROR_WITH_MESSAGE(
        run({MoonImport(malformed.string()), MoonImport(b1)},
            "function main() i32 { return 0; }"),
        "wrong type kind");
  }
}

TEST_F(MoonExactTypes, aliases_leave_compiled_function_names_unchanged) {
  auto reader = MoonReader::open(b1);
  ASSERT_TRUE(reader);
  llvm::LLVMContext context;
  auto original = reader->loadModule(reader->listModules()[0], context);
  ASSERT_TRUE(original);
  std::string originalName;
  for (const auto& function : original->functions()) {
    if (function.getName() ==
        exportedKey(*reader, "version").symbol("function")) {
      originalName = function.getName().str();
    }
  }
  ASSERT_FALSE(originalName.empty());
  auto driver = Driver::createForJIT("canonical_symbols");
  driver->setMoonImports({MoonImport(b1, "b", "visible_alias")});
  driver->compileString(
      "function main() i32 { return visible_alias.version(); }");
  EXPECT_NE(driver->getModule().getFunction(originalName), nullptr);
  for (const auto& function : driver->getModule().functions()) {
    EXPECT_FALSE(function.getName().contains("_visible_alias_"));
  }
}

TEST_F(MoonExactTypes, failed_build_does_not_publish_metadata) {
  auto path = dir / "broken.sun";
  std::ofstream(path) << "public module broken { public function bad() i32 { "
                         "return unknown; } }";
  auto output = dir / "broken.moon";
  EXPECT_THROW(MoonBuilder::build(path.string(), output), SunError);
  EXPECT_FALSE(std::filesystem::exists(output));
}

TEST_F(MoonExactTypes, old_format_is_rejected) {
  auto output = dir / "old.moon";
  std::filesystem::copy_file(a, output,
                             std::filesystem::copy_options::overwrite_existing);
  std::fstream file(output, std::ios::in | std::ios::out | std::ios::binary);
  sun::moon_bundling::MoonHeader header;
  file.read(reinterpret_cast<char*>(&header), sizeof(header));
  --header.version;
  file.seekp(0);
  file.write(reinterpret_cast<const char*>(&header), sizeof(header));
  file.close();
  EXPECT_SUN_ERROR_WITH_MESSAGE(MoonReader::open(output),
                                "Unsupported moon bundle format version");
}

/** Compilation returns library export records that outlive the driver. */
TEST(MoonMetadata, compilation_returns_owned_library_metadata) {
  initTestEnvironment();
  const auto sources = writeImportSources({R"(
    /** Exposes a constant answer to importers. */
    public module exports {
      /** Returns the exported answer. */
      public function answer() i32 { return 42; }
    }
  )"});
  auto driver = Driver::createForAOT("returned_metadata");
  driver->setOwnBundleHash(std::string(64, 'f'));
  auto output = driver->compileFiles(sources);
  driver.reset();

  EXPECT_EQ(output.staticInitOrder, 0u);
  const auto exported = std::find_if(
      output.libraryMetadata.begin(), output.libraryMetadata.end(),
      /** Select the module declared by this compilation. */
      [](const auto& metadata) { return metadata.module_name() == "exports"; });
  ASSERT_NE(exported, output.libraryMetadata.end());
  EXPECT_EQ(exported->functions_size(), 1);
}

TEST(MoonMetadata,
     canonical_type_round_trip_preserves_spelling_and_qualifiers) {
  /** Identify a nominal type without recursively expanding its fields. */
  sun::ast::TypeAnnotation nominal("build_alias.Value");
  nominal.declarationPersistentId =
      PersistentDeclarationId::original(std::string(64, 'a'), 3);
  nominal.typeArguments.push_back(
      std::make_unique<sun::ast::TypeAnnotation>("T"));
  nominal.lifetimeArguments = {"a"};
  /** Identify a mutable or immutable reference to another type. */
  sun::ast::TypeAnnotation reference("ref");
  reference.constRef = true;
  reference.lifetimeName = "a";
  reference.elementType = std::make_unique<sun::ast::TypeAnnotation>(nominal);
  sun::ast::TypeAnnotation callable("lambda");
  callable.canError = true;
  callable.refEnv = true;
  callable.lifetimeName = "a";
  callable.paramTypes.push_back(
      std::make_unique<sun::ast::TypeAnnotation>(reference));
  callable.returnType = std::make_unique<sun::ast::TypeAnnotation>(nominal);
  sun::serialization::ASTSerializer serializer;
  sun::serialization::ASTDeserializer deserializer;
  VariableCreationAST variable("callback", nullptr, callable);
  auto serialized = serializer.serialize(variable);
  auto restored = deserializer.deserialize(serialized);
  sun::ast::TypeAnnotation copied(
      *static_cast<const VariableCreationAST&>(*restored).getTypeAnnotation());
  sun::ast::TypeAnnotation assigned;
  assigned = copied;
  VariableCreationAST roundTrip("callback", nullptr, assigned);
  EXPECT_EQ(
      serializer.serialize(roundTrip)
          .variable_creation()
          .type_annotation()
          .SerializeAsString(),
      serialized.variable_creation().type_annotation().SerializeAsString());
  ASSERT_TRUE(assigned.returnType->declarationPersistentId);
  EXPECT_EQ(assigned.returnType->declarationPersistentId,
            nominal.declarationPersistentId);
  EXPECT_EQ(assigned.returnType->baseName, "build_alias.Value");
}

TEST(MoonMetadata, interface_requirement_does_not_apply_to_type_arguments) {
  auto view = PersistentDeclarationId::original(std::string(64, 'a'), 2);
  auto value = PersistentDeclarationId::original(std::string(64, 'a'), 3);
  sun::proto::ast::ImplementedInterface impl;
  impl.set_declaration_persistent_id(view.encoding());
  impl.add_type_arguments()->set_declaration_persistent_id(value.encoding());
  std::vector<
      std::pair<PersistentDeclarationId, std::optional<sun::types::Type::Kind>>>
      uses;
  sun::serialization::visitDeclarationKeys(
      impl, [&](const auto& name, auto kind, const auto&) {
        uses.emplace_back(name, kind);
      });
  ASSERT_EQ(uses.size(), 2);
  for (const auto& [name, kind] : uses) {
    if (name == view) {
      EXPECT_EQ(kind, sun::types::Type::Kind::Interface);
    } else {
      EXPECT_EQ(name, value);
      EXPECT_FALSE(kind);
    }
  }
}

TEST_F(MoonExactTypes, generic_module_references_keep_the_defining_bundle) {
  auto first = bundle("first", R"(
    public module first {
      public function version<T>() i32 { return shared.version(); }
    }
  )",
                      {MoonImport(b1, "b", "shared")});
  auto second = bundle("second", R"(
    public module second {
      public function version<T>() i32 { return shared.version(); }
    }
  )",
                       {MoonImport(b2, "b", "shared")});
  std::vector<MoonImport> imports{MoonImport(first), MoonImport(second),
                                  MoonImport(b1, "b", "old_b"),
                                  MoonImport(b2, "b", "new_b")};
  for (int order = 0; order < 2; ++order) {
    EXPECT_EQ(run(imports, R"(
      function main() i32 {
        return first.version<i32>() * 10 + second.version<i32>();
      }
    )"),
              12);
    EXPECT_THROW(run(imports, R"(
      function main() i32 { return shared.version(); }
    )"),
                 SunError);
    std::reverse(imports.begin(), imports.end());
  }
}

TEST_F(MoonExactTypes, module_references_are_canonical_in_all_source_files) {
  auto dep = bundle("nested", R"(
    public module outer {
      public module inner {
        public module deep {
          public function answer() i32 { return 21; }
        }
      }
    }
  )");
  std::ofstream(dir / "first.sun") << R"(
    public module api {
      public function first<T>() i32 { return build_root.inner.deep.answer(); }
    }
  )";
  std::ofstream(dir / "second.sun") << R"(
    public module api {
      public function second<T>() i32 { return build_root.inner.deep.answer(); }
    }
  )";
  auto api = bundle("multi", R"(
    manifest { source_files: ["first.sun", "second.sun"] }
  )",
                    {MoonImport(dep, "outer", "build_root")});
  auto reader = MoonReader::open(api);
  ASSERT_TRUE(reader);
  ASSERT_GE(reader->listModules().size(), 2);
  size_t references = 0;
  for (const auto& key : reader->listModules()) {
    visitModuleReferences(*reader->getMetadata(key), [&](const auto& name) {
      EXPECT_EQ(name, exportedKey(*MoonReader::open(dep), "deep"));
      ++references;
    });
  }
  EXPECT_EQ(references, 2);
  EXPECT_EQ(sun::moon::ModuleMetadata::descriptor()->FindFieldByName(
                "module_bindings"),
            nullptr);
  EXPECT_EQ(run({MoonImport(api), MoonImport(dep, "outer", "client_root")},
                R"(
    function main() i32 { return api.first<i32>() + api.second<i32>(); }
  )"),
            42);
}

TEST_F(MoonExactTypes, explicit_nested_alias_preserves_ordinary_children) {
  auto dep = bundle("nested", R"(
    public module outer {
      public module inner {
        public module deep {
          public function answer() i32 { return 42; }
        }
      }
    }
  )");
  for (const std::string alias : {"mapped", "outer.mapped"}) {
    SCOPED_TRACE(alias);
    auto api =
        bundle("nested_api",
               "public module api { public function result<T>() i32 { return " +
                   alias + ".deep.answer(); } }",
               {MoonImport(dep, "outer.inner", alias)});
    auto reader = MoonReader::open(api);
    ASSERT_TRUE(reader);
    size_t references = 0;
    for (const auto& key : reader->listModules()) {
      visitModuleReferences(*reader->getMetadata(key), [&](const auto& name) {
        EXPECT_EQ(name, exportedKey(*MoonReader::open(dep), "deep"));
        ++references;
      });
    }
    EXPECT_EQ(references, 1);
    EXPECT_EQ(run({MoonImport(api), MoonImport(dep, "outer", "client_root")},
                  R"(
      function main() i32 { return api.result<i32>(); }
    )"),
              42);
  }
}

TEST(MoonMetadata, module_reference_round_trip_preserves_source_spelling) {
  auto module = PersistentDeclarationId::original(std::string(64, 'a'), 4);
  /** Identify a mutable or immutable reference to another type. */
  sun::ast::VariableReferenceAST reference("build_alias.inner");
  reference.setModuleDeclaration(module);
  auto clone = reference.clone();
  ASSERT_TRUE(clone->getModuleDeclaration());
  EXPECT_EQ(*clone->getModuleDeclaration(), module);
  EXPECT_EQ(clone->toString(), "build_alias.inner");
  sun::ast::UsingAST use({"build_alias"}, "renamed_inner");
  use.setModuleDeclaration(module);
  use.setModuleImport(true);
  auto imported = use.clone();
  ASSERT_TRUE(imported->getModuleDeclaration());
  EXPECT_EQ(*imported->getModuleDeclaration(), module);
  EXPECT_EQ(imported->toString(), "using build_alias.renamed_inner");
  EXPECT_TRUE(
      static_cast<const sun::ast::UsingAST&>(*imported).isModuleImport());
}

TEST_F(MoonExactTypes, module_alias_shadowing_survives_generic_export) {
  auto api = bundle("shadowing", R"(
    public module api {
      public enum Result { Value(i32) }
      public function lambda<T>() i32 {
        var f = (dep: i32) => i32 { return dep; };
        return f(42);
      }
      public function pattern<T>() i32 {
        return match Result.Value(42) { Result.Value(dep) => dep };
      }
      public function loop<T>() i32 {
        var result: i32 = 0;
        for (var dep: i32 = 0; dep < 3; dep += 1) { result += dep; }
        return result + dep.version();
      }
      public function parameter<T>(dep: i32) i32 { return dep; }
      public function local<T>() i32 {
        var dep = dep.version();
        return dep;
      }
      public function block<T>() i32 {
        var result = dep.version();
        if (true) { var dep: i32 = 40; result += dep; }
        return result + 1;
      }
      public function nested<T>() i32 {
        var dep = () => i32 { return 42; };
        return dep();
      }
    }
  )",
                    {MoonImport(b1, "b", "dep")});
  auto imports =
      std::vector<MoonImport>{MoonImport(api), MoonImport(b1, "b", "old_b"),
                              MoonImport(b2, "b", "dep")};
  EXPECT_EQ(run(imports, R"(
    function main() i32 {
      return api.parameter<i32>(42) + api.local<i32>() + api.block<i32>() + api.nested<i32>() + api.lambda<i32>() + api.pattern<i32>() + api.loop<i32>();
    }
  )"),
            215);
}

TEST_F(MoonExactTypes,
       canonical_module_reference_defers_generic_overload_selection) {
  auto dep = bundle("overloads", R"(
    public module dep {
      public function pick(value: i32) i32 { return 1; }
      public function pick(value: bool) i32 { return 2; }
    }
  )");
  auto api = bundle("overload_api", R"(
    public module api {
      public function pick<T>(value: T) i32 { return build_dep.pick(value); }
    }
  )",
                    {MoonImport(dep, "dep", "build_dep")});
  EXPECT_EQ(run({MoonImport(api), MoonImport(dep, "dep", "client_dep")}, R"(
    function main() i32 { return api.pick<i32>(42) * 10 + api.pick<bool>(true); }
  )"),
            12);
  EXPECT_THROW(run({MoonImport(api), MoonImport(dep, "dep", "client_dep")}, R"(
    function main() i32 { return api.pick<f64>(1.5); }
  )"),
               SunError);
}

TEST_F(MoonExactTypes, nested_using_target_is_canonical_in_generic_body) {
  auto dep = bundle("nested_using", R"(
    public module outer {
      public module inner { public function answer() i32 { return 42; } }
    }
  )");
  auto api = bundle("using_api", R"(
    public module api {
      public function result<T>() i32 {
        using outer.renamed;
        return answer();
      }
    }
  )",
                    {MoonImport(dep, "outer.inner", "outer.renamed")});
  EXPECT_EQ(run({MoonImport(api), MoonImport(dep, "outer", "client_root")},
                R"(
    function main() i32 { return api.result<i32>(); }
  )"),
            42);
}

TEST(Modules_FileImports, field_initializers_survive_source_and_moon_imports) {
  auto paths = writeImportSources({R"(
    public module defaults {
      var calls: i32 = 0;
      function next() i32 { calls = calls + 1; return calls; }
      public class Value { public var n: i32 = next(); }
      public class Box<T> { public var value: Value = Value(); }
      public function count() i32 { return calls; }
    }
  )",
                                   R"(
    function main() i32 {
      var a = defaults.Value();
      var b = defaults.Box<i32>();
      var literal: defaults.Value = { n: 100 };
      return a.n + b.value.n + defaults.count() + literal.n - 100;
    }
  )"});
  EXPECT_EQ(
      Driver::createForJIT("field_initializer_sources")->executeFiles(paths),
      5);
  initTestEnvironment();
  auto moon = std::filesystem::path(paths[0]).parent_path() / "defaults.moon";
  ASSERT_NO_THROW(MoonBuilder::build(paths[0], moon));
  auto driver = Driver::createForJIT("field_initializer_bundle");
  driver->setMoonImports({MoonImport(moon.string())});
  EXPECT_EQ(driver->executeString(R"(
    function main() i32 {
      var a = defaults.Value();
      var b = defaults.Box<i32>();
      var literal: defaults.Value = { n: 100 };
      return a.n + b.value.n + defaults.count() + literal.n - 100;
    }
  )"),
            5);
}

TEST_F(MoonExactTypes, generic_constraint_arguments_keep_dependency_identity) {
  auto api = bundle("generic_constraint", R"(
    using b;
    /** Provides a contract whose argument belongs to a dependency. */
    public module api {
      /** Marks a type with its associated value type. */
      public interface IValue<T> { public var value: T; }
      /** Requires the exact dependency's value type. */
      public function read<H: IValue<Value>>(item: const ref H) i32 { return 42; }
    }
  )",
                    {MoonImport(b1)});
  const std::vector<MoonImport> imports = {MoonImport(api),
                                           MoonImport(b1, "b", "old_b"),
                                           MoonImport(b2, "b", "new_b")};
  EXPECT_EQ(run(imports, R"(
    class Item implements api.IValue<old_b.Value> { public var value: old_b.Value; }
    function main() i32 {
      var item: Item = { value: old_b.Value() };
      return api.read(item);
    }
  )"),
            42);
  EXPECT_SUN_ERROR_WITH_MESSAGE(run(imports, R"(
    class Item implements api.IValue<new_b.Value> { public var value: new_b.Value; }
    function main() i32 {
      var item: Item = { value: new_b.Value() };
      return api.read(item);
    }
  )"),
                                "does not satisfy constraint 'IValue<Value>'");
}

TEST_F(MoonExactTypes,
       bundle_digest_is_full_blake3_and_ignores_dependency_order) {
  auto c = bundle("c", R"(
    public module c { public function value() i32 { return 41; } }
  )");
  const std::string source = R"(
    public module consumer {
      public function answer() i32 { return b.version() + c.value(); }
    }
  )";
  auto first = bundle("consumer_first", source, {MoonImport(b1), MoonImport(c)},
                      "consumer");
  auto second = bundle("consumer_second", source,
                       {MoonImport(c), MoonImport(b1)}, "consumer");
  auto digest = [](const std::string& path) {
    auto reader = MoonReader::open(path);
    return reader->getMetadata(reader->listModules()[0])->content_hash();
  };
  auto key = digest(first);
  EXPECT_EQ(key.size(), 64u);
  EXPECT_TRUE(std::all_of(key.begin(), key.end(), [](char value) {
    return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
  }));
  EXPECT_EQ(key, digest(second));
  EXPECT_NE(digest(b1), digest(b2));
  EXPECT_EQ(run({MoonImport(first)},
                "function main() i32 { return consumer.answer(); }"),
            42);
  EXPECT_EQ(run({MoonImport(second)},
                "function main() i32 { return consumer.answer(); }"),
            42);
}

/** Existing bundle files become available only through explicit registration.
 */
TEST_F(MoonExactTypes, cache_requires_explicit_registration) {
  auto first = MoonReader::open(b1);
  auto second = MoonReader::open(b2);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  const auto firstKey = first->listModules().front();
  const auto secondKey = second->listModules().front();
  ASSERT_NE(firstKey, secondKey);

  auto& cache = sun::moon_bundling::LibraryCache::instance();
  cache.clear();
  auto reset = llvm::make_scope_exit([&cache] { cache.clear(); });
  cache.addBundle(std::move(first));
  ASSERT_NE(cache.getMetadata(firstKey), nullptr);

  EXPECT_EQ(cache.getMetadata(secondKey), nullptr);
  EXPECT_FALSE(cache.hasModule(secondKey));
  EXPECT_TRUE(cache.getBitcodeId(secondKey).empty());
  cache.addBundle(std::move(second));
  EXPECT_NE(cache.getMetadata(secondKey), nullptr);
}

/** Invalid explicit bundles report their format error without evicting others.
 */
TEST_F(MoonExactTypes, cache_reports_explicit_bundle_version) {
  auto stale = dir / "stale.moon";
  std::filesystem::copy_file(b1, stale,
                             std::filesystem::copy_options::overwrite_existing);
  std::fstream file(stale, std::ios::in | std::ios::out | std::ios::binary);
  sun::moon_bundling::MoonHeader header;
  file.read(reinterpret_cast<char*>(&header), sizeof(header));
  --header.version;
  file.seekp(0);
  file.write(reinterpret_cast<const char*>(&header), sizeof(header));
  file.close();
  auto reader = MoonReader::open(b1);
  ASSERT_TRUE(reader);
  auto key = reader->listModules()[0];
  auto& cache = sun::moon_bundling::LibraryCache::instance();
  cache.clear();

  auto reset = llvm::make_scope_exit([&cache] { cache.clear(); });

  cache.addBundle(std::move(reader));
  EXPECT_TRUE(cache.hasModule(key));
  EXPECT_SUN_ERROR_WITH_MESSAGE(cache.addBundle(stale),
                                "Unsupported moon bundle format version");
  EXPECT_TRUE(cache.hasModule(key));
}

/** Invalidating one bundle preserves others and requires explicit reloading. */
TEST_F(MoonExactTypes, cache_invalidation_is_limited_to_one_bundle) {
  auto first = MoonReader::open(b1);
  auto second = MoonReader::open(b2);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  const auto firstKey = first->listModules().front();
  const auto secondKey = second->listModules().front();
  ASSERT_NE(firstKey, secondKey);
  auto& cache = sun::moon_bundling::LibraryCache::instance();
  cache.clear();
  auto reset = llvm::make_scope_exit([&cache] { cache.clear(); });
  cache.addBundle(std::move(first));
  cache.addBundle(std::move(second));
  auto* retained = cache.findBundleForModule(secondKey);
  ASSERT_NE(retained, nullptr);

  cache.invalidateBundle(b1);
  EXPECT_FALSE(cache.hasModule(firstKey));
  EXPECT_EQ(cache.findBundleForModule(secondKey), retained);
  cache.addBundle(b1);
  EXPECT_TRUE(cache.hasModule(firstKey));
  EXPECT_EQ(cache.findBundleForModule(secondKey), retained);
}

TEST_F(MoonExactTypes, bundle_digest_includes_aliases_and_codegen_options) {
  const std::string source = R"(
    public module config { public function answer() i32 { return 42; } }
  )";
  auto first = bundle("config", source, {MoonImport(b1)});
  auto alias = bundle("config_alias", source, {MoonImport(b1, "b", "renamed")});
  auto digest = [](const std::string& path) {
    auto reader = MoonReader::open(path);
    return reader->getMetadata(reader->listModules()[0])->content_hash();
  };
  EXPECT_NE(digest(first), digest(alias));
  sun::moon_bundling::MoonBuildOptions options;
  options.extraMoons = {MoonImport(b1)};
  options.optimize = false;
  auto unoptimized = dir / "unoptimized.moon";
  MoonBuilder::build((dir / "config.sun").string(), unoptimized, options);
  EXPECT_NE(digest(first), digest(unoptimized.string()));
  options.debugInfo = true;
  auto debug = dir / "debug.moon";
  MoonBuilder::build((dir / "config.sun").string(), debug, options);
  EXPECT_NE(digest(unoptimized.string()), digest(debug.string()));
}

TEST_F(MoonExactTypes, malformed_bundle_digest_is_rejected) {
  EXPECT_SUN_ERROR_WITH_MESSAGE(sun::moon_bundling::MoonWriter("short"),
                                "full lowercase BLAKE3 digest");
  auto reader = MoonReader::open(b1);
  ASSERT_TRUE(reader);
  const auto key = reader->listModules()[0];
  const auto hash = reader->getMetadata(key)->content_hash();
  std::ifstream input(b1, std::ios::binary);
  std::string bytes((std::istreambuf_iterator<char>(input)), {});
  size_t offset = 0;
  bool changed = false;
  while ((offset = bytes.find(hash, offset)) != std::string::npos) {
    bytes.replace(offset, hash.size(), std::string(hash.size(), 'z'));
    offset += hash.size();
    changed = true;
  }
  ASSERT_TRUE(changed);
  auto path = dir / "malformed_digest.moon";
  std::ofstream output(path, std::ios::binary);
  output.write(bytes.data(), bytes.size());
  output.close();
  EXPECT_SUN_ERROR_WITH_MESSAGE(MoonReader::open(path),
                                "full lowercase BLAKE3 digest");
}

TEST_F(MoonExactTypes,
       persistent_symbols_survive_independent_specialization_order) {
  auto shared = bundle("shared", R"(
    public module shared {
      public class Box<T> {
        var value: T;
        init(value: T) { this.value = value; }
        public method get() T { return this.value; }
      }
      public function constant<T>() i32 { return 1; }
    }
  )");
  auto first = bundle("first", R"(
    public module first {
      class Secret { var value: i32; }
      public function answer() i32 {
        var box = shared.Box<i32>(19);
        return box.get() + shared.constant<Secret>();
      }
    }
  )",
                      {MoonImport(shared)});
  auto second = bundle("second", R"(
    public module second {
      class Secret { var value: i64; }
      public function answer() i32 {
        var flag = shared.Box<bool>(true);
        var box = shared.Box<i32>(21);
        return box.get() + shared.constant<Secret>();
      }
    }
  )",
                       {MoonImport(shared)});
  auto dependency = MoonReader::open(shared);
  auto firstReader = MoonReader::open(first);
  auto secondReader = MoonReader::open(second);
  ASSERT_TRUE(dependency && firstReader && secondReader);
  const auto instance = PersistentDeclarationId::specialization(
      exportedKey(*dependency, "Box"), {PersistentTypeId::primitive("i32")});
  const auto getter = PersistentDeclarationId::inInstance(
                          exportedKey(*dependency, "get"), instance)
                          .symbol("function");
  llvm::LLVMContext firstContext, secondContext;
  auto firstModule =
      firstReader->loadModule(firstReader->listModules()[0], firstContext);
  auto secondModule =
      secondReader->loadModule(secondReader->listModules()[0], secondContext);
  ASSERT_TRUE(firstModule && secondModule);
  ASSERT_NE(firstModule->getFunction(getter), nullptr);
  ASSERT_NE(secondModule->getFunction(getter), nullptr);
  const auto constant = exportedKey(*dependency, "constant");
  const auto privateFirst =
      PersistentDeclarationId::specialization(
          constant,
          {PersistentTypeId::nominal(exportedKey(*firstReader, "Secret"))})
          .symbol("function");
  const auto privateSecond =
      PersistentDeclarationId::specialization(
          constant,
          {PersistentTypeId::nominal(exportedKey(*secondReader, "Secret"))})
          .symbol("function");
  EXPECT_NE(privateFirst, privateSecond);
  EXPECT_NE(firstModule->getFunction(privateFirst), nullptr);
  EXPECT_NE(secondModule->getFunction(privateSecond), nullptr);
  std::vector<MoonImport> imports{MoonImport(first), MoonImport(second),
                                  MoonImport(shared)};
  for (int order = 0; order < 2; ++order) {
    EXPECT_EQ(
        run(imports,
            "function main() i32 { return first.answer() + second.answer(); }"),
        42);
    std::reverse(imports.begin(), imports.end());
  }
}

TEST_F(MoonExactTypes, forward_declarations_export_the_selected_definition) {
  auto library = bundle("forwards", R"(
    public module api {
      public declare function answer(value: i32) i32;
      public function call() i32 { return answer(42); }
      public function answer(value: i32) i32 { return value; }
      public declare function answer(value: i32) i32;
    }
  )");
  EXPECT_EQ(
      run({MoonImport(library)}, "function main() i32 { return api.call(); }"),
      42);
  EXPECT_EQ(run({MoonImport(library)},
                "function main() i32 { return api.answer(42); }"),
            42);
}

/** A dependency's template can be specialized only by its consuming bundle. */
TEST_F(MoonExactTypes,
       consumer_specialization_waits_for_dependency_declarations) {
  auto templates = bundle("templates", R"(
    public module templates {
      public class Box<T> {
        public var value: T;
        public method answer() i32 { return helper(); }
      }
      public function helper() i32 { return 42; }
    }
  )");
  auto consumer = bundle("consumer", R"(
    public module consumer {
      public function answer(value: ref templates.Box<i32>) i32 {
        return value.answer();
      }
    }
  )",
                         {MoonImport(templates)});

  auto reader = MoonReader::open(templates);
  ASSERT_TRUE(reader);
  bool foundTemplate = false;
  for (const auto& module : reader->listModules()) {
    for (const auto& cls : reader->getMetadata(module)->classes()) {
      if (cls.name() != "Box") {
        continue;
      }
      foundTemplate = true;
      EXPECT_EQ(cls.compiled_specializations_size(), 0);
    }
  }
  ASSERT_TRUE(foundTemplate);

  const std::string source = R"(
    function main() i32 {
      var box: templates.Box<i32> = { value: 1 };
      return consumer.answer(box);
    }
  )";
  EXPECT_EQ(run({MoonImport(consumer), MoonImport(templates)}, source), 42);
  EXPECT_EQ(run({MoonImport(templates), MoonImport(consumer)}, source), 42);
}

/** Imported executable declarations feed the same checked call pipeline as
 * source functions. */
TEST(Modules_FileImports, imported_callable_uses_semantic_pipeline) {
  auto paths = writeImportSources({R"(
    /** Provide a compiled callable with no consumer-side body. */
    public module provider {
      /** Return a value supplied by the imported machine code. */
      public function answer() i32 { return 42; }
    }
  )"});
  initTestEnvironment();
  auto moon =
      std::filesystem::path(paths.front()).parent_path() / "provider.moon";
  ASSERT_NO_THROW(MoonBuilder::build(paths.front(), moon));
  auto driver = Driver::createForJIT("semantic_import");
  driver->setMoonImports({MoonImport(moon.string())});
  EXPECT_EQ(driver->executeString(R"(
    /** Call imported code through its published callable value. */
    function main() i32 { var selected = provider.answer; return selected(); }
  )"),
            42);
}

/** Imported global storage initializes before consumer startup expressions. */
TEST(Modules_FileImports, imported_global_preserves_startup_order) {
  auto paths = writeImportSources({R"(
    /** Provide initialized storage owned by the compiled library. */
    public module provider {
      /** Compute the library's startup value. */
      function seed() i32 { return 40; }
      public var value: i32 = seed();
    }
  )"});
  initTestEnvironment();
  auto moon =
      std::filesystem::path(paths.front()).parent_path() / "provider.moon";
  ASSERT_NO_THROW(MoonBuilder::build(paths.front(), moon));
  auto driver = Driver::createForJIT("semantic_import_global");
  driver->setMoonImports({MoonImport(moon.string())});
  EXPECT_EQ(driver->executeString(R"(
    var result = provider.value + 2;
    /** Read storage initialized after the imported library's startup. */
    function main() i32 { return result; }
  )"),
            42);
}

/** Imported by-value records retain the established Sun aggregate ABI. */
TEST(Modules_FileImports, imported_aggregate_uses_semantic_pipeline) {
  auto paths = writeImportSources({R"(
    /** Provide a compiled aggregate factory and consumer. */
    public module provider {
      /** Store two values passed together across the compiled boundary. */
      public class Pair { public var first: i32; public var second: i32; }
      /** Produce a record using the library's value representation. */
      public function make() Pair { var pair: Pair = { first: 20, second: 22 }; return pair; }
      /** Consume the transferred record. */
      public function sum(pair: Pair) i32 { return pair.first + pair.second; }
    }
  )"});
  initTestEnvironment();
  auto moon =
      std::filesystem::path(paths.front()).parent_path() / "provider.moon";
  ASSERT_NO_THROW(MoonBuilder::build(paths.front(), moon));
  auto driver = Driver::createForJIT("semantic_import_aggregate");
  driver->setMoonImports({MoonImport(moon.string())});
  EXPECT_EQ(driver->executeString(R"(
    /** Transfer an imported aggregate result into another imported call. */
    function main() i32 {
      using provider;
      var pair: provider.Pair = make();
      return sum(pair);
    }
  )"),
            42);
}

/** Compound exception payloads preserve runtime identity across compiled
 * boundaries. */
TEST(Modules_FileImports, imported_compound_exception_uses_semantic_pipeline) {
  auto paths = writeImportSources({R"(
    /** Supplies a compiled exception with inline array storage. */
    public module provider {
      /** Carries two diagnostic values. */
      public exception Problem { public var values: array<i32, 2>; }
      /** Raises the library-owned payload. */
      public function fail() void throws {
        var problem: Problem = {values: [20, 22]};
        throw problem;
      }
    }
  )"});
  initTestEnvironment();
  auto moon =
      std::filesystem::path(paths.front()).parent_path() / "provider.moon";
  ASSERT_NO_THROW(MoonBuilder::build(paths.front(), moon));
  auto driver = Driver::createForJIT("semantic_import_exception");
  driver->setMoonImports({MoonImport(moon.string())});
  EXPECT_EQ(driver->executeString(R"(
    /** Recognizes the full imported exception identity. */
    function main() i32 {
      try { provider.fail(); }
      catch (problem: provider.Problem) { return problem.values[0] + problem.values[1]; }
      return 0;
    }
  )"),
            42);
}

/** An unused imported signature does not emit its dependency's generic bodies.
 */
TEST_F(MoonExactTypes, unused_imported_specialization_stays_unconstructed) {
  auto templates = bundle("lazy_templates", R"(
    public module lazy_templates {
      public class Box<T> {
        public var value: T;
        public method answer() i32 { return 42; }
      }
    }
  )");
  auto consumer = bundle("lazy_consumer", R"(
    public module lazy_consumer {
      public function answer(value: ref lazy_templates.Box<i32>) i32 {
        return value.answer();
      }
    }
  )",
                         {MoonImport(templates)});
  auto driver = Driver::createForJIT("unused_imported_specialization");
  driver->setMoonImports({MoonImport(consumer), MoonImport(templates)});
  auto output = driver->analyzeString("function main() i32 { return 0; }");
  ASSERT_FALSE(output.error) << output.error->what();
  ASSERT_NE(output.semantic, nullptr);
  for (auto id : output.semantic->declarations().ids()) {
    const auto& record = output.semantic->declarations().getDefinedRecord(id);
    EXPECT_NE(record.name, "Box");
    EXPECT_NE(record.name, "answer");
  }
}
