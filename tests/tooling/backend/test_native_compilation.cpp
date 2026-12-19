/** Checks ownership and native behavior of experimental compilation units. */
#include <gtest/gtest.h>
#include <llvm/ADT/ScopeExit.h>
#include <llvm/AsmParser/Parser.h>
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SourceMgr.h>
#include <stdlib.h>
#include <sys/wait.h>  // IWYU pragma: keep
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <ios>
#include <iterator>
#include <memory>
#include <string>

#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/raw_ostream.h"
#ifdef __linux__
#include <sched.h>
#endif

#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>

#include "driver/compiler.h"
#include "driver/driver.h"
#include "driver/parallel_compilation/native_compilation.h"
#include "llvm/Object/ELFObjectFile.h"

/** Short name for the partition planner and worker scheduling API. */
namespace NativeCompilation = sun::driver::parallel_compilation;

/** Parses a small module used to inspect exact definition ownership. */
static std::unique_ptr<llvm::Module> ownershipFixture(
    llvm::LLVMContext& context) {
  llvm::SMDiagnostic diagnostic;
  return llvm::parseAssemblyString(R"(
    @value = internal global i32 1
    @llvm.global_ctors = appending global [1 x {i32, ptr, ptr}]
        [{i32, ptr, ptr} {i32 65535, ptr @initialize, ptr null}]
    define internal void @initialize() {
      store i32 7, ptr @value
      ret void
    }
    define internal i32 @read() {
      %result = load i32, ptr @value
      ret i32 %result
    }
    define i32 @main() {
      %result = call i32 @read()
      ret i32 %result
    }
  )",
                                   diagnostic, context);
}

/** Globals, constructors, and mutually referenced functions have one owner. */
TEST(Tooling_Backend_NativeCompilation, owns_each_definition_once) {
  llvm::LLVMContext context;
  auto module = ownershipFixture(context);
  ASSERT_NE(module, nullptr);
  auto partitions = NativeCompilation::partitionCompilationUnits(*module, 3);
  ASSERT_GT(partitions.size(), 1u);
  std::map<std::string, unsigned> definitions;
  for (const auto& bytes : partitions) {
    llvm::LLVMContext isolated;
    auto parsed =
        llvm::parseBitcodeFile(llvm::MemoryBufferRef(bytes, "unit"), isolated);
    ASSERT_TRUE(static_cast<bool>(parsed));
    EXPECT_FALSE(llvm::verifyModule(**parsed, &llvm::errs()));
    for (auto& value : (*parsed)->global_values()) {
      if (!value.isDeclaration()) {
        ++definitions[value.getName().str()];
      }
      if (value.isDeclaration()) {
        EXPECT_FALSE(value.hasLocalLinkage());
      }
      if (value.getName() == "initialize" && !value.isDeclaration()) {
        EXPECT_TRUE(value.hasInternalLinkage());
      }
    }
  }
  EXPECT_EQ(definitions.size(), 5u);
  for (const auto& [name, count] : definitions) {
    EXPECT_EQ(count, 1u) << name;
  }
}

/** Identical input yields byte-identical partitions before worker scheduling.
 */
TEST(Tooling_Backend_NativeCompilation, assignment_is_reproducible) {
  llvm::LLVMContext firstContext, secondContext;
  auto first = ownershipFixture(firstContext);
  auto second = ownershipFixture(secondContext);
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(NativeCompilation::partitionCompilationUnits(*first, 3),
            NativeCompilation::partitionCompilationUnits(*second, 3));
}

/** Imported accessor bodies are optimization-only; one unit emits the symbol.
 */
TEST(Tooling_Backend_NativeCompilation,
     imports_leaf_bodies_without_duplicate_definitions) {
  llvm::LLVMContext context;
  llvm::SMDiagnostic diagnostic;
  auto module = llvm::parseAssemblyString(R"(
    define internal i32 @load(ptr %record) {
      %value = load i32, ptr %record
      ret i32 %value
    }
    define i32 @main() {
      %record = alloca i32
      store i32 42, ptr %record
      %value = call i32 @load(ptr %record)
      ret i32 %value
    }
  )",
                                          diagnostic, context);
  ASSERT_NE(module, nullptr);
  const auto* accessor = module->getFunction("load");
  auto partitions =
      NativeCompilation::partitionCompilationUnits(*module, 2, true);
  unsigned emitted = 0, imported = 0;
  for (const auto& bytes : partitions) {
    llvm::LLVMContext isolated;
    auto parsed =
        llvm::parseBitcodeFile(llvm::MemoryBufferRef(bytes, "unit"), isolated);
    ASSERT_TRUE(static_cast<bool>(parsed));
    const auto* function = (*parsed)->getFunction(accessor->getName());
    ASSERT_NE(function, nullptr);
    emitted += !function->isDeclarationForLinker();
    imported += function->hasAvailableExternallyLinkage();
  }
  EXPECT_EQ(emitted, 1u);
  EXPECT_EQ(imported, 1u);
}

/** ThinLTO imports helpers with global references while retaining one storage
 * definition and one emitted function definition. */
TEST(Tooling_Backend_NativeCompilation, imports_helpers_referencing_globals) {
  llvm::LLVMContext context;
  llvm::SMDiagnostic diagnostic;
  auto module = llvm::parseAssemblyString(R"(
    @value = private global i32 42
    define internal i32 @a_read() {
      %result = load i32, ptr @value
      ret i32 %result
    }
    define i32 @main() {
      %result = call i32 @a_read()
      ret i32 %result
    }
  )",
                                          diagnostic, context);
  ASSERT_NE(module, nullptr);
  auto partitions =
      NativeCompilation::partitionCompilationUnits(*module, 2, true);
  std::map<std::string, unsigned> definitions;
  unsigned importedReaders = 0;
  for (const auto& bytes : partitions) {
    llvm::LLVMContext isolated;
    auto parsed =
        llvm::parseBitcodeFile(llvm::MemoryBufferRef(bytes, "unit"), isolated);
    ASSERT_TRUE(static_cast<bool>(parsed));
    EXPECT_FALSE(llvm::verifyModule(**parsed, &llvm::errs()));
    for (auto& value : (*parsed)->global_values()) {
      if (!value.isDeclarationForLinker()) {
        ++definitions[value.getName().str()];
      }
      if (value.getName().ends_with("_read") &&
          value.hasAvailableExternallyLinkage()) {
        ++importedReaders;
      }
    }
  }
  EXPECT_GT(importedReaders, 0u);
  EXPECT_EQ(definitions.size(), 3u);
  for (const auto& [name, count] : definitions) {
    EXPECT_EQ(count, 1u) << name;
  }
}

/** Builds functions with exact instruction counts for partition boundary tests.
 * For example, {10000, 1} crosses the automatic unit target.
 * @param context LLVM context owning the module.
 * @param sizes Instruction counts, including each function's return.
 * @return Parsed module with stable function names. */
static std::unique_ptr<llvm::Module> sizedFixture(
    llvm::LLVMContext& context, std::initializer_list<unsigned> sizes) {
  std::string ir;
  unsigned index = 0;
  for (unsigned size : sizes) {
    ir += "define i32 @f" + std::to_string(index++) + "(i32 %x) {\n";
    for (unsigned instruction = 1; instruction < size; ++instruction) {
      ir += "%v" + std::to_string(instruction) + " = add i32 %x, 1\n";
    }
    ir += "ret i32 %x\n}\n";
  }
  llvm::SMDiagnostic diagnostic;
  return llvm::parseAssemblyString(ir, diagnostic, context);
}

/** Selects automatic partitioning for a test and restores the caller's
 * override.
 * @return Scope guard that restores the original environment value. */
static auto automaticUnitPolicy() {
  const char* configured = std::getenv("SUN_CODEGEN_PARTITION_SIZE");
  const auto saved =
      configured ? std::optional<std::string>(configured) : std::nullopt;
  unsetenv("SUN_CODEGEN_PARTITION_SIZE");
  return llvm::make_scope_exit(
      /** Restores the inherited experimental setting after the test. */
      [saved] {
        if (saved) {
          setenv("SUN_CODEGEN_PARTITION_SIZE", saved->c_str(), 1);
        } else {
          unsetenv("SUN_CODEGEN_PARTITION_SIZE");
        }
      });
}

/** Automatic counts follow code size, including empty and boundary cases. */
TEST(Tooling_Backend_NativeCompilation,
     automatic_units_follow_instruction_count) {
  auto restorePolicy = automaticUnitPolicy();

  /** Pairs exact function sizes with the expected number of emitted units. */
  struct Case {
    std::initializer_list<unsigned> sizes;
    unsigned units;
  };

  for (const auto& test :
       {Case{{}, 1}, Case{{9999}, 1}, Case{{10000}, 1}, Case{{10001}, 1},
        Case{{5000, 5000}, 1}, Case{{5000, 5001}, 2}, Case{{10001, 1}, 2},
        Case{{10001, 10002}, 2}}) {
    llvm::LLVMContext context;
    auto module = sizedFixture(context, test.sizes);
    ASSERT_NE(module, nullptr);
    EXPECT_EQ(NativeCompilation::partitionCompilationUnits(*module).size(),
              test.units);
  }
}

/** An explicit instruction budget changes boundaries without splitting
 * functions. */
TEST(Tooling_Backend_NativeCompilation,
     instruction_budget_controls_partitioning) {
  for (const unsigned budget : {5000u, 10000u, 20000u}) {
    llvm::LLVMContext context;
    auto module = sizedFixture(context, {6000, 6000, 3000});
    const auto units =
        NativeCompilation::partitionCompilationUnits(*module, budget);
    EXPECT_EQ(units.size(), budget == 5000 ? 3u : budget == 10000 ? 2u : 1u);
  }
}

/** Oversized functions own dedicated units without splitting their bodies. */
TEST(Tooling_Backend_NativeCompilation,
     oversized_functions_have_dedicated_units) {
  auto restorePolicy = automaticUnitPolicy();
  llvm::LLVMContext context;
  auto module = sizedFixture(context, {10001, 3, 10002, 4});
  auto units = NativeCompilation::partitionCompilationUnits(*module);
  ASSERT_EQ(units.size(), 3u);
  std::map<std::string, unsigned> definitions;
  for (size_t unit = 0; unit < units.size(); ++unit) {
    llvm::LLVMContext isolated;
    auto parsed = llvm::parseBitcodeFile(
        llvm::MemoryBufferRef(units[unit], "unit"), isolated);
    ASSERT_TRUE(static_cast<bool>(parsed));
    EXPECT_FALSE(llvm::verifyModule(**parsed, &llvm::errs()));
    unsigned functions = 0;
    for (const auto& function : **parsed) {
      if (!function.isDeclaration()) {
        ++functions;
        ++definitions[function.getName().str()];
        if (unit != 0) {
          EXPECT_EQ(function.getName(), unit == 1 ? "f0" : "f2");
          EXPECT_EQ(function.getInstructionCount(),
                    unit == 1 ? 10001u : 10002u);
        }
      }
    }
    EXPECT_EQ(functions, unit == 0 ? 2u : 1u);
  }
  EXPECT_EQ(definitions.size(), 4u);
  for (const auto& [name, count] : definitions) {
    EXPECT_EQ(count, 1u) << name;
  }
}

/** CPU affinity changes scheduling capacity, never automatic partition bytes.
 */
TEST(Tooling_Backend_NativeCompilation,
     automatic_partitions_ignore_cpu_affinity) {
  auto restorePolicy = automaticUnitPolicy();
#ifndef __linux__
  GTEST_SKIP() << "This check uses Linux CPU affinity";
#else
  cpu_set_t original, limited;
  ASSERT_EQ(sched_getaffinity(0, sizeof(original), &original), 0);
  llvm::LLVMContext firstContext, secondContext;
  auto first = sizedFixture(firstContext, {6000, 6000, 10001});
  const auto policy = NativeCompilation::nativePartitionPolicy();
  const auto expected = NativeCompilation::partitionCompilationUnits(*first);
  CPU_ZERO(&limited);
  for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
    if (CPU_ISSET(cpu, &original)) {
      CPU_SET(cpu, &limited);
      break;
    }
  }
  auto restore = llvm::make_scope_exit(
      /** Restores the process affinity after partition validation. */
      [&] { sched_setaffinity(0, sizeof(original), &original); });
  ASSERT_EQ(sched_setaffinity(0, sizeof(limited), &limited), 0);
  auto second = sizedFixture(secondContext, {6000, 6000, 10001});
  EXPECT_EQ(policy, NativeCompilation::nativePartitionPolicy());
  EXPECT_EQ(expected, NativeCompilation::partitionCompilationUnits(*second));
#endif
}

/** Mutually recursive calls survive native partition linking at both profiles.
 */
TEST(Tooling_Backend_NativeCompilation,
     executes_with_serial_and_parallel_workers) {
  const auto root = std::filesystem::current_path() / "tmp" /
                    ("parallel-codegen-" + std::to_string(getpid()));
  std::filesystem::create_directories(root);
  auto cleanup = llvm::make_scope_exit(
      /** Removes only this test's generated artifacts. */
      [&] { std::filesystem::remove_all(root); });
  std::ofstream source(root / "main.sun");
  source << "/** Exercises an oversized reachable function. */\n"
            "function large(value: i32) i32 { var result = value;\n";
  for (unsigned i = 0; i < 6000; ++i) {
    source << "result = result + 1;\n";
  }
  source << "return result; }\n";
  source << R"(
/** Returns the recursive sum, keeping a cross-function call reachable. */
function sum(value: i32) i32 {
  if value == 0 { return 0; }
  return value + step(value - 1);
}
/** Calls back into sum to exercise mutual recursion. */
function step(value: i32) i32 { return sum(value); }
/** Checks the recursive result. */
function main() i32 { return sum(10) - 55 + large(0) - 6000; }
)";
  source.close();
  const auto quote = sun::driver::shellQuote;
  for (const auto* optimization : {"-O0", ""}) {
#ifndef __APPLE__
    std::string serialArtifact;
#endif
    for (unsigned workers : {1u, 2u}) {
      std::string command = "env -u SUN_CODEGEN_PARTITION_SIZE SUN_PATH=" +
                            quote(std::filesystem::current_path().string()) +
                            " SUN_CODEGEN_WORKERS=" + std::to_string(workers) +
                            " build/sun -c --no-test --force-rebuild " +
                            optimization + " " +
                            quote((root / "main.sun").string()) + " -o " +
                            quote((root / "program").string()) + " >" +
                            quote((root / "log").string()) + " 2>&1";
      const auto compileStatus = std::system(command.c_str());
      std::ifstream log(root / "log");
      const std::string diagnostics{std::istreambuf_iterator<char>(log), {}};
      ASSERT_EQ(compileStatus, 0) << command << "\n" << diagnostics;
      EXPECT_EQ(diagnostics.find("compilation: 1 units"), std::string::npos)
          << diagnostics;
#ifndef __APPLE__
      // Mach-O includes the unique temporary runtime archive path in its
      // symbol table, so successful links need not be byte-identical.
      std::ifstream binary(root / "program", std::ios::binary);
      const std::string artifact{std::istreambuf_iterator<char>(binary), {}};
      if (workers == 1) {
        serialArtifact = artifact;
      } else {
        EXPECT_TRUE(artifact == serialArtifact)
            << "Worker scheduling changed the executable bytes";
      }
#endif
      const auto status =
          std::system(quote((root / "program").string()).c_str());
      ASSERT_TRUE(WIFEXITED(status));
      EXPECT_EQ(WEXITSTATUS(status), 0);
    }
  }
}

/** Repacking exception metadata preserves its ELF relocation section target. */
TEST(Tooling_Backend_NativeCompilation, preserves_source_relocation_target) {
  auto driver = sun::driver::Driver::createForAOT();
  driver->compileString(
      "/** Return a scalar value. */ function main() i32 { return 42; }",
      "source-relocations.sun");
  const auto path = std::filesystem::current_path() / "tmp" /
                    ("source-relocations-" + std::to_string(getpid()) + ".o");
  auto cleanup = llvm::make_scope_exit(
      /** Remove only this test's object file. */
      [&] { std::filesystem::remove(path); });
  std::string error;
  ASSERT_TRUE(
      sun::driver::emitObjectFile(driver->getModule(), path.string(), error))
      << error;
  auto buffer = llvm::MemoryBuffer::getFile(path.string());
  ASSERT_TRUE(static_cast<bool>(buffer));
  auto object =
      llvm::object::ObjectFile::createObjectFile((*buffer)->getMemBufferRef());
  ASSERT_TRUE(static_cast<bool>(object));
  auto* elf = llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(object->get());
  if (!elf) {
    GTEST_SKIP() << "ELF-specific relocation contract";
  }
  std::optional<uint64_t> sourceIndex, relocationTarget;
  for (const auto& section : elf->sections()) {
    auto name = section.getName();
    ASSERT_TRUE(static_cast<bool>(name));
    if (*name == ".sun_exception_sources") {
      sourceIndex = section.getIndex();
    }
    if (*name == ".rela.sun_exception_sources") {
      relocationTarget = elf->getSection(section.getRawDataRefImpl())->sh_info;
    }
  }
  ASSERT_TRUE(sourceIndex.has_value());
  ASSERT_TRUE(relocationTarget.has_value());
  EXPECT_EQ(*relocationTarget, *sourceIndex);
}

/** Auto limits concurrency when memory cannot support every available CPU. */
TEST(Tooling_Backend_NativeCompilation, automatic_workers_reserve_memory) {
  constexpr uint64_t gib = uint64_t{1024} * 1024 * 1024;
  EXPECT_EQ(NativeCompilation::planNativeCompilationWorkers(16, 0, 2 * gib),
            2u);
  EXPECT_EQ(NativeCompilation::planNativeCompilationWorkers(16, 0, 32 * gib),
            16u);
  EXPECT_EQ(NativeCompilation::planNativeCompilationWorkers(16, 0, 0), 1u);
  EXPECT_EQ(
      NativeCompilation::planNativeCompilationWorkers(16, gib / 16, 16 * gib),
      2u);
}

/** A fixed worker limit overrides the memory heuristic but respects CPU limits.
 */
TEST(Tooling_Backend_NativeCompilation,
     fixed_workers_override_memory_heuristic) {
  EXPECT_EQ(NativeCompilation::planNativeCompilationWorkers(16, 0, 0, 8), 8u);
  EXPECT_EQ(NativeCompilation::planNativeCompilationWorkers(4, 0, 0, 8), 4u);
}

/** An oversized input estimate cannot wrap around and increase concurrency. */
TEST(Tooling_Backend_NativeCompilation, automatic_memory_estimate_saturates) {
  constexpr uint64_t overflowingSize =
      std::numeric_limits<uint64_t>::max() / 64 + 1;
  if (overflowingSize > std::numeric_limits<size_t>::max()) {
    GTEST_SKIP() << "This size_t cannot overflow the memory estimate";
  }
  EXPECT_EQ(NativeCompilation::planNativeCompilationWorkers(
                16, static_cast<size_t>(overflowingSize),
                std::numeric_limits<uint64_t>::max()),
            1u);
}

/** Scheduling preserves cached artifacts; changing partition size rebuilds. */
TEST(Tooling_Backend_NativeCompilation,
     scheduling_preserves_cache_but_partition_size_changes_rebuild) {
#ifndef __linux__
  GTEST_SKIP() << "This check uses Linux CPU affinity";
#else
  cpu_set_t original, limited;
  ASSERT_EQ(sched_getaffinity(0, sizeof(original), &original), 0);
  CPU_ZERO(&limited);
  for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
    if (CPU_ISSET(cpu, &original)) {
      CPU_SET(cpu, &limited);
      break;
    }
  }
  auto restore = llvm::make_scope_exit(
      /** Restores the process affinity after cache validation. */
      [&] { sched_setaffinity(0, sizeof(original), &original); });
  ASSERT_EQ(sched_setaffinity(0, sizeof(limited), &limited), 0);
  const auto root = std::filesystem::current_path() / "tmp" /
                    ("codegen-cache-" + std::to_string(getpid()));
  std::filesystem::create_directories(root);
  auto cleanup = llvm::make_scope_exit(
      /** Removes the test source, build record, and executable. */
      [&] { std::filesystem::remove_all(root); });
  std::ofstream(root / "main.sun") << "/** Returns a successful status. "
                                      "*/\nfunction main() i32 { return 0; }\n";
  const auto quote = sun::driver::shellQuote;
  for (unsigned build = 0; build < 5; ++build) {
    if (build == 1) {
      ASSERT_EQ(sched_setaffinity(0, sizeof(original), &original), 0);
    }
    const auto* sizeSetting = build == 0 ? "SUN_CODEGEN_PARTITION_SIZE=invalid "
                              : build < 3 ? ""
                                          : "SUN_CODEGEN_PARTITION_SIZE=20000 ";
    const std::string command =
        "env -u SUN_CODEGEN_PARTITION_SIZE -u SUN_BUILD_CONTEXT -u "
        "SUN_LOG_LEVEL " +
        std::string(sizeSetting) +
        "SUN_PATH=" + quote(std::filesystem::current_path().string()) +
        " build/sun -c --no-test --jobs " +
        std::string(build == 2 ? "auto " : "1 ") +
        (build == 0 ? "--partition-size=10000 " : "") +
        quote((root / "main.sun").string()) + " -o " +
        quote((root / "program").string()) + " >" +
        quote((root / "log").string()) + " 2>&1";
    const auto status = std::system(command.c_str());
    std::ifstream log(root / "log");
    const std::string diagnostics{std::istreambuf_iterator<char>(log), {}};
    ASSERT_EQ(status, 0) << diagnostics;
    EXPECT_NE(diagnostics.find(build != 0 && build != 3 ? "Up to date: program"
                                                        : "Building program"),
              std::string::npos)
        << diagnostics;
  }
#endif
}
