// tests/ffi/test_ffi.cpp — C FFI (`extern function`) declarations
//
// These call real libc symbols. Under JIT they resolve through the
// DynamicLibrarySearchGenerator for the current process; AOT builds get them
// from the C runtime that `cc` links in.

#include <gtest/gtest.h>
#include <gtest/internal/gtest-port.h>
#include <unistd.h>

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "ast/expr_ast.h"
#include "ast/function_ast.h"
#include "codegen/abi/c_abi.h"
#include "codegen/abi/extern_c.h"
#include "codegen/codegen.h"
#include "driver/compiler.h"
#include "driver/driver.h"
#include "driver/execution_utils.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Type.h"
#include "llvm/Support/DynamicLibrary.h"
#include "llvm/TargetParser/Triple.h"
#include "moon_bundling/moon.h"
#include "moon_bundling/moon_builder.h"
#include "moon_bundling/moon_import.h"
#include "parsing/parser.h"
#include "serialization/ast_deserializer.h"
#include "serialization/ast_serializer.h"
#include "support/error.h"

using sun::driver::LinkOptions;

using sun::ast::FunctionAST;
using sun::driver::Driver;
using sun::driver::executeString;
using sun::driver::initTestEnvironment;
using sun::support::SunError;

/** Checks that imported class alignment and layout requirements are retained.
 */
TEST(Ffi_Alignment, moon_layout_requirements_are_rechecked) {
  namespace fs = std::filesystem;
  initTestEnvironment();
  auto dir = fs::path(__FILE__).parent_path().parent_path().parent_path() /
             "tmp" / ("alignment-moon-" + std::to_string(getpid()));
  fs::create_directories(dir);
  auto source = dir / "aligned.sun";
  auto bundle = dir / "aligned.moon";
  {
    std::ofstream output(source);
    output << R"(
      /** Exports an explicitly aligned native-shaped value. */
      public module aligned {
        /** A scalar with additional alignment. */
        public class Value { alignment: 64 public var number: i32; }
        _assert_c_layout<Value>(64, 64, 0);
      }
    )";
  }
  sun::moon_bundling::MoonBuildOptions options;
  options.forceRebuild = true;
  sun::moon_bundling::MoonBuilder::build(source.string(), bundle, options);
  auto reader = sun::moon_bundling::MoonReader::open(bundle);
  ASSERT_NE(reader, nullptr);
  auto modules = reader->listModules();
  ASSERT_EQ(modules.size(), 1u);
  auto metadata = *reader->getMetadata(modules[0]);
  ASSERT_EQ(metadata.classes_size(), 1);
  EXPECT_EQ(metadata.classes(0).alignment(), 64u);
  ASSERT_EQ(metadata.c_binding_assertions_size(), 1);
  {
    auto driver = Driver::createForJIT("alignment_import");
    driver->setMoonImports({sun::moon_bundling::MoonImport(bundle.string())});
    EXPECT_EQ(driver->executeString(R"(
      using aligned;
      /** Queries the imported type's alignment. */
      function main() i64 { return _alignof<Value>(); }
    )"),
              64);
  }
  // Corrupt only the recorded requirement, leaving the native layout intact.
  metadata.mutable_c_binding_assertions(0)
      ->mutable_generic_call_expr()
      ->mutable_args(0)
      ->mutable_number_expr()
      ->set_int_magnitude(128);
  llvm::LLVMContext context;
  auto native = reader->loadModule(modules[0], context);
  ASSERT_NE(native, nullptr);
  sun::moon_bundling::MoonWriter writer(metadata.content_hash());
  writer.addModule(*native, metadata);
  auto corrupt = dir / "incorrect.moon";
  ASSERT_TRUE(writer.write(corrupt));
  auto driver = Driver::createForJIT("incorrect_alignment_import");
  driver->setMoonImports({sun::moon_bundling::MoonImport(corrupt.string())});
  EXPECT_THROW(driver->compileString("function main() i32 { return 0; }"),
               SunError);
  fs::remove_all(dir);
}

// ============================================================================
// Calling C functions
// ============================================================================

TEST(Ffi, call_libc_abs) {
  auto value = executeString(R"(
    extern function abs(x: i32) i32;

    function main() i32 {
        unsafe { return abs(-42); };
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Ffi, extern_declared_after_use) {
  // The block pre-pass must declare externs up front, so an extern may be
  // used before the declaration appears in the file.
  auto value = executeString(R"(
    function main() i32 {
        unsafe { return abs(-7); };
    }

    extern function abs(x: i32) i32;
  )");
  EXPECT_EQ(value, 7);
}

TEST(Ffi, extern_called_twice_keeps_one_declaration) {
  // Re-declaring would give LLVM a uniqued name (abs.1) that no longer
  // matches the C symbol.
  auto value = executeString(R"(
    extern function abs(x: i32) i32;

    function main() i32 {
        unsafe { return abs(-3) + abs(-4); };
    }
  )");
  EXPECT_EQ(value, 7);
}

TEST(Ffi, extern_with_pointer_args_and_void_return) {
  auto value = executeString(R"(
    extern function malloc(size: i64) raw_ptr<u8>;
    extern function free(p: raw_ptr<u8>) void;

    function main() i32 {
        unsafe {
            var p = malloc(64);
            free(p);
        };
        return 5;
    }
  )");
  EXPECT_EQ(value, 5);
}

TEST(Ffi, extern_inside_module_via_using) {
  auto value = executeString(R"(
    public module libc {
        public extern function abs(x: i32) i32;
    }
    using libc;

    function main() i32 {
        unsafe { return abs(-11); };
    }
  )");
  EXPECT_EQ(value, 11);
}

TEST(Ffi, extern_coexists_with_sun_overload) {
  // The extern keeps the bare C symbol while the Sun function is emitted under
  // its own declaration's symbol; overload resolution picks between them.
  auto value = executeString(R"(
    extern function abs(x: i32) i32;
    function abs(x: f64) f64 { return 100.0; }

    function main() i32 {
        var d = abs(-2.5);
        if (d > 99.0) { unsafe { return abs(-9); }; }
        return 0;
    }
  )");
  EXPECT_EQ(value, 9);
}

// ============================================================================
// `declare` must not be treated as a C extern
// ============================================================================

TEST(Ffi, declare_forward_decl_keeps_sun_symbol) {
  // `declare function` and `extern function` are both bodyless, but only the
  // latter is a C symbol. A `declare` must still resolve to the Sun
  // definition's symbol.
  auto value = executeString(R"(
    declare function isOdd(n: i32) bool;

    function isEven(n: i32) bool {
        if (n == 0) { return true; }
        return isOdd(n - 1);
    }

    function isOdd(n: i32) bool {
        if (n == 0) { return false; }
        return isEven(n - 1);
    }

    function main() i32 {
        if (isEven(4)) { return 1; }
        return 0;
    }
  )");
  EXPECT_EQ(value, 1);
}

// ============================================================================
// Signature validation
// ============================================================================

TEST(Ffi, extern_requires_explicit_return_type) {
  EXPECT_THROW(executeString(R"(
    extern function h(n: i32);
    function main() i32 { return 0; }
  )"),
               std::exception);
}

TEST(Ffi, extern_rejects_types_with_no_c_spelling) {
  // Arrays are fat pointers, interfaces are vtable pairs, lambdas are
  // closures — none has a C equivalent, so they must error rather than
  // silently miscompile.
  EXPECT_THROW(executeString(R"(
    interface I { method m() i32; }
    extern function f(p: I) i32;
    function main() i32 { return 0; }
  )"),
               std::exception);
}

TEST(Ffi, extern_rejects_static_ptr_parameter) {
  // static_ptr is a fat { ptr, i64 } struct with no C equivalent; a C
  // function takes the data pointer (raw_ptr<u8>, or s.raw()) instead.
  EXPECT_THROW(executeString(R"(
    extern function s(p: static_ptr<u8>) i32;
    function main() i32 { return 0; }
  )"),
               std::exception);
}

// ============================================================================
// Passing strings to C (static_ptr<T> -> raw_ptr<T>)
// ============================================================================
// A static_ptr is a fat { ptr, i64 }; the type system accepts it where a
// raw_ptr is expected, so codegen must narrow it to the data pointer or the
// call fails LLVM verification.

TEST(Ffi, string_literal_to_raw_ptr_param) {
  auto value = executeString(R"(
    extern function strlen(s: raw_ptr<u8>) i64;

    function main() i32 {
        unsafe { return strlen("hello, ffi"); };
    }
  )");
  EXPECT_EQ(value, 10);
}

TEST(Ffi, static_ptr_variable_to_raw_ptr_param) {
  auto value = executeString(R"(
    extern function strlen(s: raw_ptr<u8>) i64;

    function main() i32 {
        var s: static_ptr<u8> = "via variable";
        unsafe { return strlen(s); };
    }
  )");
  EXPECT_EQ(value, 12);
}

// ============================================================================
// C varargs
// ============================================================================

TEST(Ffi, varargs_call_with_no_variadic_args) {
  auto value = executeString(R"(
    extern function printf(fmt: raw_ptr<u8>, ...) i32;

    function main() i32 {
        unsafe { return printf("abcde\n"); };
    }
  )");
  EXPECT_EQ(value, 6);
}

TEST(Ffi, varargs_call_with_mixed_args) {
  // printf returns the number of characters written, which pins down that
  // every promoted argument arrived intact.
  auto value = executeString(R"(
    extern function printf(fmt: raw_ptr<u8>, ...) i32;

    function main() i32 {
        unsafe { return printf("%d-%s-%d\n", 42, "xy", 7); };
    }
  )");
  EXPECT_EQ(value, 8);  // "42-xy-7\n"
}

TEST(Ffi, varargs_promotes_float_to_double) {
  // f32 must widen to double or printf reads garbage for %f.
  auto value = executeString(R"(
    extern function printf(fmt: raw_ptr<u8>, ...) i32;

    function main() i32 {
        var f: f32 = 1.5;
        unsafe { return printf("%.2f\n", f); };
    }
  )");
  EXPECT_EQ(value, 5);  // "1.50\n"
}

TEST(Ffi, varargs_rejects_too_few_fixed_args) {
  EXPECT_THROW(executeString(R"(
    extern function printf(fmt: raw_ptr<u8>, ...) i32;
    function main() i32 { return printf(); }
  )"),
               std::exception);
}

TEST(Ffi, varargs_not_allowed_on_sun_function) {
  // Sun has no va_arg, so `...` on a definition is meaningless.
  EXPECT_THROW(executeString(R"(
    function f(a: i32, ...) i32 { return a; }
    function main() i32 { return 0; }
  )"),
               std::exception);
}

TEST(Ffi, varargs_requires_a_named_parameter) {
  EXPECT_THROW(executeString(R"(
    extern function f(...) i32;
    function main() i32 { return 0; }
  )"),
               std::exception);
}

// ============================================================================
// extern "C" ABI string and `as "symbol"` renaming
// ============================================================================

TEST(Ffi, extern_c_abi_string) {
  auto value = executeString(R"(
    extern "C" function abs(x: i32) i32;

    function main() i32 {
        unsafe { return abs(-42); };
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Ffi, extern_rejects_unknown_abi) {
  EXPECT_THROW(executeString(R"(
    extern "Rust" function abs(x: i32) i32;
    function main() i32 { return 0; }
  )"),
               std::exception);
}

TEST(Ffi, extern_symbol_rename) {
  // The Sun-side name is my_abs; the symbol linked against is abs.
  auto value = executeString(R"(
    extern function my_abs(x: i32) i32 as "abs";

    function main() i32 {
        unsafe { return my_abs(-9); };
    }
  )");
  EXPECT_EQ(value, 9);
}

TEST(Ffi, extern_symbol_rename_with_abi_and_pointer) {
  auto value = executeString(R"(
    extern "C" function c_strlen(s: raw_ptr<u8>) i64 as "strlen";

    function main() i32 {
        unsafe { return c_strlen("abcdef"); };
    }
  )");
  EXPECT_EQ(value, 6);
}

TEST(Ffi, bitcast_hands_any_pointer_to_a_void_star_parameter) {
  // A C function taking `void*` is declared once, as raw_ptr<u8>; callers
  // retype whatever pointer they have with _bitcast.
  auto value = executeString(R"(
    extern "C" function c_strlen(s: raw_ptr<u8>) i64 as "strlen";

    packed_class Bytes {
        var a: u8;
        var b: u8;
        var terminator: u8;
        init() { this.a = 104; this.b = 105; this.terminator = 0; }
    }

    function main() i32 {
        var b = Bytes();
        var p = _bitcast<raw_ptr<u8>>(_address_of<Bytes>(b));
        unsafe { return _convert<i32>(c_strlen(p)); };
    }
  )");
  EXPECT_EQ(value, 2);
}

TEST(Ffi, renamed_extern_does_not_bind_its_c_name) {
  // Only the Sun-side name is in scope; the C symbol is not introduced.
  EXPECT_THROW(executeString(R"(
    extern function my_abs(x: i32) i32 as "abs";
    function main() i32 { return abs(-9); }
  )"),
               std::exception);
}

TEST(Ffi, as_is_still_usable_as_an_identifier) {
  // `as` is matched contextually in extern declarations, not reserved.
  auto value = executeString(R"(
    function main() i32 {
        var as = 5;
        return as * 2;
    }
  )");
  EXPECT_EQ(value, 10);
}

// ============================================================================
// Linking native libraries (-l / -L)
// ============================================================================
// These use sun_ffi_testlib, whose symbols are absent from the test binary.
// Testing against libc would pass even if library loading did nothing.

/** Keeps test fixtures and helpers local to this source file. */
namespace {

/**
 * Directory holding the built sun_ffi_testlib shared object, baked in by
 * CMake. Empty when the define is absent (e.g. an ad-hoc build).
 */
std::string ffiTestLibDir() {
#ifdef SUN_FFI_TESTLIB_DIR
  return SUN_FFI_TESTLIB_DIR;
#else
  return {};
#endif
}

}  // namespace

TEST(Ffi_Link, shell_quote_neutralises_metacharacters) {
  // -l/-L values reach the linker through std::system, so they must not be
  // able to inject shell syntax.
  EXPECT_EQ(sun::driver::shellQuote("plain"), "'plain'");
  EXPECT_EQ(sun::driver::shellQuote("a b"), "'a b'");
  EXPECT_EQ(sun::driver::shellQuote("x; rm -rf /"), "'x; rm -rf /'");
  EXPECT_EQ(sun::driver::shellQuote("$(id)"), "'$(id)'");
  // A quote must close, escape, and reopen so it cannot terminate the string.
  EXPECT_EQ(sun::driver::shellQuote("it's"), "'it'\\''s'");
}

TEST(Ffi_Link, missing_library_is_reported_not_thrown) {
  LinkOptions opts;
  opts.libraries = {"definitely_not_a_real_library_xyz"};
  auto libs = sun::driver::loadNativeLibraries(opts);
  ASSERT_EQ(libs.failed.size(), 1u);
  EXPECT_EQ(libs.failed[0], "definitely_not_a_real_library_xyz");
  EXPECT_TRUE(libs.archives.empty());
}

TEST(Ffi_Link, symbols_are_unavailable_before_the_library_is_loaded) {
  // Guards the test below: if these symbols were already reachable, loading
  // the library would prove nothing. Declared before the loading test since
  // dlopen is process-wide and irreversible (under ctest each test is its
  // own process anyway).
  EXPECT_EQ(
      llvm::sys::DynamicLibrary::SearchForAddressOfSymbol("sun_ffi_triple"),
      nullptr);
}

TEST(Ffi_Link, loads_library_from_search_path_and_calls_into_it) {
  if (ffiTestLibDir().empty()) {
    GTEST_SKIP() << "testlib dir unknown";
  }

  LinkOptions opts;
  opts.libraries = {"sun_ffi_testlib"};
  opts.searchPaths = {ffiTestLibDir()};
  auto libs = sun::driver::loadNativeLibraries(opts);
  ASSERT_TRUE(libs.failed.empty()) << "could not load sun_ffi_testlib";

  auto value = executeString(R"(
    extern "C" function sun_ffi_triple(x: i32) i32;
    extern "C" function sun_ffi_sum(a: i64, b: i64) i64;

    function main() i32 {
        unsafe { return sun_ffi_triple(4) + sun_ffi_sum(10, 20); };
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Ffi_Link, loads_library_given_as_an_explicit_path) {
  if (ffiTestLibDir().empty()) {
    GTEST_SKIP() << "testlib dir unknown";
  }

  LinkOptions opts;
  // The host's shared-library extension: CMake builds the fixture as .dylib
  // on macOS and .so elsewhere.
#ifdef __APPLE__
  opts.libraries = {ffiTestLibDir() + "/libsun_ffi_testlib.dylib"};
#else
  opts.libraries = {ffiTestLibDir() + "/libsun_ffi_testlib.so"};
#endif
  auto libs = sun::driver::loadNativeLibraries(opts);
  EXPECT_TRUE(libs.failed.empty());
}

TEST(Ffi_Link, finds_static_archive_when_no_shared_library_exists) {
  // -l resolution falls back to lib<name>.a in the -L directories; the
  // archive comes back by path instead of being dlopen'd (issue #133).
  if (ffiTestLibDir().empty()) {
    GTEST_SKIP() << "testlib dir unknown";
  }

  LinkOptions opts;
  opts.libraries = {"sun_ffi_static_testlib"};
  opts.searchPaths = {ffiTestLibDir()};
  auto libs = sun::driver::loadNativeLibraries(opts);
  EXPECT_TRUE(libs.failed.empty());
  ASSERT_EQ(libs.archives.size(), 1u);
  EXPECT_EQ(libs.archives[0], ffiTestLibDir() + "/libsun_ffi_static_testlib.a");
}

TEST(Ffi_Link, accepts_static_archive_given_as_an_explicit_path) {
  if (ffiTestLibDir().empty()) {
    GTEST_SKIP() << "testlib dir unknown";
  }

  std::string path = ffiTestLibDir() + "/libsun_ffi_static_testlib.a";
  LinkOptions opts;
  opts.libraries = {path};
  auto libs = sun::driver::loadNativeLibraries(opts);
  EXPECT_TRUE(libs.failed.empty());
  ASSERT_EQ(libs.archives.size(), 1u);
  EXPECT_EQ(libs.archives[0], path);
}

TEST(Ffi_Link, jit_resolves_symbols_from_a_static_archive) {
  // The end-to-end path for `sun -L. -lslot shim.sun` with libslot.a: the
  // archive is registered with the JIT's own linker, and calls into it work.
  if (ffiTestLibDir().empty()) {
    GTEST_SKIP() << "testlib dir unknown";
  }
  initTestEnvironment();

  auto driver = Driver::createForJIT();
  driver->addJITStaticLibrary(ffiTestLibDir() + "/libsun_ffi_static_testlib.a");
  auto value = driver->executeString(R"(
    extern "C" function sun_ffi_slot_set(v: i32) void;
    extern "C" function sun_ffi_slot_get() i32;

    function main() i32 {
        unsafe {
            sun_ffi_slot_set(37);
            return sun_ffi_slot_get() + 5;
        };
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Ffi_Link, unreadable_static_archive_is_a_clear_error) {
  initTestEnvironment();
  auto driver = Driver::createForJIT();
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      driver->addJITStaticLibrary("/nonexistent/libnothing.a"),
      "cannot load static archive");
}

// ============================================================================
// `unsafe` gating
// ============================================================================
// Calling C leaves everything the type system and borrow checker guarantee,
// so it is gated exactly like the equivalent intrinsics (_malloc, _free, ...).

TEST(Ffi_Safety, extern_call_outside_unsafe_is_rejected) {
  EXPECT_THROW(executeString(R"(
    extern "C" function abs(x: i32) i32;
    function main() i32 { return abs(-5); }
  )"),
               std::exception);
}

TEST(Ffi_Safety, module_qualified_extern_call_outside_unsafe_is_rejected) {
  EXPECT_THROW(executeString(R"(
    public module libc { extern "C" function abs(x: i32) i32; }
    function main() i32 { return libc.abs(-5); }
  )"),
               std::exception);
}

TEST(Ffi_Safety, extern_call_inside_unsafe_is_allowed) {
  auto value = executeString(R"(
    extern "C" function abs(x: i32) i32;
    function main() i32 {
        unsafe { return abs(-5); };
    }
  )");
  EXPECT_EQ(value, 5);
}

TEST(Ffi_Safety, safe_sun_wrapper_around_an_unsafe_call) {
  // The intended pattern: the unsafe boundary is contained in one wrapper,
  // and callers of the wrapper need no unsafe of their own.
  auto value = executeString(R"(
    extern "C" function abs(x: i32) i32;

    function safe_abs(x: i32) i32 {
        var r = 0;
        unsafe { r = abs(x); };
        return r;
    }

    function main() i32 { return safe_abs(-5) + safe_abs(3); }
  )");
  EXPECT_EQ(value, 8);
}

TEST(Ffi_Safety, declaring_an_extern_needs_no_unsafe) {
  // Only the call is unsafe; the declaration is inert.
  auto value = executeString(R"(
    extern "C" function abs(x: i32) i32;
    function main() i32 { return 1; }
  )");
  EXPECT_EQ(value, 1);
}

// ============================================================================
// Struct pointers: `ref T` is C's `T*`
// ============================================================================
// Sun class layout already matches C (declaration order, natural padding) and
// `ref T` already lowers to a bare pointer, so this needs no ABI coercion.

TEST(Ffi_Struct, ref_param_accepted_in_extern_signature) {
  auto value = executeString(R"(
    class TS { var sec: i64; var nsec: i64; }
    extern "C" function some_c_fn(t: ref TS) void;
    function main() i32 { return 4; }
  )");
  EXPECT_EQ(value, 4);
}

TEST(Ffi_Struct, c_writes_through_a_ref_to_a_sun_object) {
  if (ffiTestLibDir().empty()) {
    GTEST_SKIP() << "testlib dir unknown";
  }
  LinkOptions opts;
  opts.libraries = {"sun_ffi_testlib"};
  opts.searchPaths = {ffiTestLibDir()};
  ASSERT_TRUE(sun::driver::loadNativeLibraries(opts).failed.empty());

  auto value = executeString(R"(
    class TS { var sec: i64; var nsec: i64; }
    extern "C" function sun_ffi_fill(t: ref TS) void;

    function main() i32 {
        var t: TS = { sec: 0, nsec: 0 };
        unsafe { sun_ffi_fill(t); };
        return t.sec + t.nsec;
    }
  )");
  EXPECT_EQ(value, 16);  // C writes sec=7, nsec=9
}

TEST(Ffi_Struct, ref_return_is_still_rejected) {
  // Sun's `ref` return has auto-deref semantics with no C equivalent;
  // raw_ptr<T> is the way to return a pointer.
  EXPECT_THROW(executeString(R"(
    class P { var x: i32; }
    extern "C" function f(x: i32) ref P;
    function main() i32 { return 0; }
  )"),
               std::exception);
}

// ============================================================================
// Externs through .moon libraries
// ============================================================================
// A bodyless declaration used to deserialize as an ordinary Sun function with
// an empty body, which meant it was emitted under a Sun symbol and lost the C
// symbol. See ModuleTest for the plain module-scope cases.

TEST(Ffi_Moon, extern_survives_serialization_roundtrip) {
  using namespace sun::serialization;

  auto parser = sun::parsing::Parser::createStringParser(R"(
    extern "C" function c_strlen(s: raw_ptr<u8>) i64 as "strlen";
    extern "C" function c_printf(fmt: raw_ptr<u8>, ...) i32 as "printf";
    declare function later(n: i32) bool;
  )");
  auto ast = parser.parseProgram();
  ASSERT_NE(ast, nullptr);
  ASSERT_EQ(ast->getBody().size(), 3u);

  sun::serialization::ASTSerializer serializer;
  sun::serialization::ASTDeserializer deserializer;
  auto roundTrip = [&](const sun::ast::ExprAST& e) {
    return deserializer.deserialize(serializer.serialize(e));
  };

  auto* strlenFn =
      static_cast<FunctionAST*>(roundTrip(*ast->getBody()[0]).release());
  ASSERT_NE(strlenFn, nullptr);
  EXPECT_TRUE(strlenFn->isExtern());
  EXPECT_TRUE(strlenFn->isCExtern());
  EXPECT_TRUE(strlenFn->getProto().hasLinkName());
  EXPECT_EQ(strlenFn->getProto().getLinkName(), "strlen");

  auto* printfFn =
      static_cast<FunctionAST*>(roundTrip(*ast->getBody()[1]).release());
  EXPECT_TRUE(printfFn->isCExtern());
  EXPECT_TRUE(printfFn->getProto().isCVariadic());

  // `declare` is bodyless too but is NOT a C extern; conflating them would
  // bind a forward declaration to a C symbol instead of its Sun definition.
  auto* declareFn =
      static_cast<FunctionAST*>(roundTrip(*ast->getBody()[2]).release());
  EXPECT_TRUE(declareFn->isExtern());
  EXPECT_FALSE(declareFn->isCExtern());
  EXPECT_FALSE(declareFn->getProto().hasLinkName());

  delete strlenFn;
  delete printfFn;
  delete declareFn;
}

// ============================================================================
// Structs by value across the C boundary
// ============================================================================
// Each case exercises a different System V classification outcome. The C side
// is compiled by cc, so a mismatch between our classification and the real
// ABI shows up as a wrong value rather than a compile error.

/** Keeps test fixtures and helpers local to this source file. */
namespace {

/**
 * Loads the fixture library once; the tests below all need its symbols.
 */
bool loadFfiTestLib() {
  if (ffiTestLibDir().empty()) {
    return false;
  }
  LinkOptions opts;
  opts.libraries = {"sun_ffi_testlib"};
  opts.searchPaths = {ffiTestLibDir()};
  return sun::driver::loadNativeLibraries(opts).failed.empty();
}

}  // namespace

// ============================================================================
// Function pointers across the C boundary
// ============================================================================

TEST(Ffi_Callbacks, calls_a_sun_function_immediately) {
  if (!loadFfiTestLib()) {
    GTEST_SKIP() << "fixture library unavailable";
  }
  auto value = executeString(R"(
    extern "C" function sun_ffi_call_callback(
        callback: function (i32) i32, value: i32) i32;

    function double(value: i32) i32 { return value * 2; }

    function main() i32 {
        unsafe { return sun_ffi_call_callback(double, 21); };
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Ffi_Callbacks, c_can_call_a_stored_function_after_registration_returns) {
  if (!loadFfiTestLib()) {
    GTEST_SKIP() << "fixture library unavailable";
  }
  auto value = executeString(R"(
    extern "C" function sun_ffi_store_callback(
        callback: function (i32) i32) void;
    extern "C" function sun_ffi_call_stored_callback(value: i32) i32;

    function add_two(value: i32) i32 { return value + 2; }

    function register_callback() void {
        unsafe { sun_ffi_store_callback(add_two); };
    }

    function main() i32 {
        register_callback();
        unsafe { return sun_ffi_call_stored_callback(40); };
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Ffi_Callbacks, rejects_mismatched_lambda_bound_and_null_values) {
  EXPECT_THROW(executeString(R"(
    extern "C" function register_callback(
        callback: function (i32) i32) void;
    function wrong(value: i64) i32 { return 0; }
    function main() i32 {
        unsafe { register_callback(wrong); };
        return 0;
    }
  )"),
               SunError);

  EXPECT_THROW(executeString(R"(
    extern "C" function register_callback(
        callback: function (i32) i32) void;
    function main() i32 {
        unsafe { register_callback((x: i32) => i32 { return x; }); };
        return 0;
    }
  )"),
               SunError);

  EXPECT_THROW(executeString(R"(
    class Handler {
        init() {}
        method call(value: i32) i32 { return value; }
    }
    extern "C" function register_callback(
        callback: function (i32) i32) void;
    function main() i32 {
        var handler = Handler();
        unsafe { register_callback(handler.call); };
        return 0;
    }
  )"),
               SunError);

  EXPECT_THROW(executeString(R"(
    extern "C" function register_callback(
        callback: function (i32) i32) void;
    function main() i32 {
        unsafe { register_callback(null); };
        return 0;
    }
  )"),
               SunError);
}

TEST(Ffi_Callbacks, rejects_throwing_and_unsupported_callback_signatures) {
  EXPECT_THROW(executeString(R"(
    extern "C" function register_callback(
        callback: function (i32) i32 throws) void;
    function main() i32 { return 0; }
  )"),
               SunError);

  EXPECT_THROW(executeString(R"(
    class Box { var value: i32; init(value: i32) { this.value = value; } }
    extern "C" function register_callback(
        callback: function (Box) i32) void;
    function main() i32 { return 0; }
  )"),
               SunError);

  EXPECT_THROW(executeString(R"(
    enum Result { Value(i32), Empty }
    extern "C" function register_callback(
        callback: function (i32) Result) void;
    function main() i32 { return 0; }
  )"),
               SunError);

  EXPECT_THROW(executeString(R"(
    extern "C" function register_callback(
        callback: function (i32) function (i32) i32) void;
    function main() i32 { return 0; }
  )"),
               SunError);
}

TEST(Ffi_Callbacks, rejects_function_pointer_returns_from_c) {
  EXPECT_THROW(executeString(R"(
    extern "C" function get_callback() function (i32) i32;
    function main() i32 { return 0; }
  )"),
               SunError);
}

TEST(Ffi_StructValue, passes_a_register_class_struct) {
  // struct { int, int } travels in one integer register.
  if (!loadFfiTestLib()) {
    GTEST_SKIP() << "fixture library unavailable";
  }
  auto value = executeString(R"(
    class Pair {
        var a: i32;
        var b: i32;
        init(a: i32, b: i32) { this.a = a; this.b = b; }
    }
    extern "C" function sun_ffi_take_pair(p: Pair) i32;

    function main() i32 {
        var p = Pair(3, 7);
        unsafe { return sun_ffi_take_pair(p); };
    }
  )");
  EXPECT_EQ(value, 307);  // a*100 + b
}

TEST(Ffi_StructValue, passes_a_mixed_integer_and_sse_struct) {
  // struct { int, double } splits across an integer and an SSE register.
  if (!loadFfiTestLib()) {
    GTEST_SKIP() << "fixture library unavailable";
  }
  auto value = executeString(R"(
    class Mixed {
        var a: i32;
        var b: f64;
        init(a: i32, b: f64) { this.a = a; this.b = b; }
    }
    extern "C" function sun_ffi_take_mixed(m: Mixed) i32;

    function main() i32 {
        var m = Mixed(5, 37.0);
        unsafe { return sun_ffi_take_mixed(m); };
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Ffi_StructValue, passes_a_memory_class_struct_byval) {
  // 20 bytes exceeds two eightbytes, so it goes through memory.
  if (!loadFfiTestLib()) {
    GTEST_SKIP() << "fixture library unavailable";
  }
  auto value = executeString(R"(
    class Big {
        var a: i32; var b: i32; var c: i32; var d: i32; var e: i32;
        init(a: i32, b: i32, c: i32, d: i32, e: i32) {
            this.a = a; this.b = b; this.c = c; this.d = d; this.e = e;
        }
    }
    extern "C" function sun_ffi_take_big(b: Big) i32;

    function main() i32 {
        var b = Big(1, 2, 3, 4, 5);
        unsafe { return sun_ffi_take_big(b); };
    }
  )");
  EXPECT_EQ(value, 15);
}

TEST(Ffi_StructValue, returns_a_register_class_struct) {
  if (!loadFfiTestLib()) {
    GTEST_SKIP() << "fixture library unavailable";
  }
  auto value = executeString(R"(
    class Pair {
        var a: i32;
        var b: i32;
        init(a: i32, b: i32) { this.a = a; this.b = b; }
    }
    extern "C" function sun_ffi_make_pair(a: i32, b: i32) Pair;

    function main() i32 {
        // Initialization, not assignment: assigning a returned struct to an
        // existing variable is broken in Sun generally (it stores the
        // pointer), unrelated to the C boundary.
        unsafe {
            var p = sun_ffi_make_pair(6, 7);
            return p.a * p.b;
        };
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Ffi_StructValue, returns_a_memory_class_struct_via_sret) {
  if (!loadFfiTestLib()) {
    GTEST_SKIP() << "fixture library unavailable";
  }
  auto value = executeString(R"(
    class Big {
        var a: i32; var b: i32; var c: i32; var d: i32; var e: i32;
        init(a: i32, b: i32, c: i32, d: i32, e: i32) {
            this.a = a; this.b = b; this.c = c; this.d = d; this.e = e;
        }
    }
    extern "C" function sun_ffi_make_big(base: i32) Big;

    function main() i32 {
        unsafe {
            var b = sun_ffi_make_big(10);
            return b.a + b.b + b.c + b.d + b.e;
        };
    }
  )");
  EXPECT_EQ(value, 60);  // 10+11+12+13+14
}

TEST(Ffi_StructValue, struct_followed_by_a_scalar_keeps_argument_order) {
  // A coerced struct expands into extra LLVM arguments, so the scalar after
  // it must still land in the right slot.
  if (!loadFfiTestLib()) {
    GTEST_SKIP() << "fixture library unavailable";
  }
  auto value = executeString(R"(
    class Pair {
        var a: i32;
        var b: i32;
        init(a: i32, b: i32) { this.a = a; this.b = b; }
    }
    extern "C" function sun_ffi_pair_then_int(p: Pair, extra: i32) i32;

    function main() i32 {
        var p = Pair(1, 2);
        unsafe { return sun_ffi_pair_then_int(p, 39); };
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Ffi_StructValue, module_qualified_extern_call_marshals_structs) {
  // The module-qualified call path (mymod.f) used to skip ABI marshalling
  // entirely and hand the callee a raw {i32, i32} argument.
  if (!loadFfiTestLib()) {
    GTEST_SKIP() << "fixture library unavailable";
  }
  auto value = executeString(R"(
    class Pair {
        public var a: i32;
        public var b: i32;
        init(a: i32, b: i32) { this.a = a; this.b = b; }
    }
    public module clib {
      public extern "C" function sun_ffi_take_pair(p: Pair) i32;
    }

    function main() i32 {
        var p = Pair(3, 7);
        unsafe { return clib.sun_ffi_take_pair(p); };
    }
  )");
  EXPECT_EQ(value, 307);  // a*100 + b
}

TEST(Ffi_StructValue, predeclared_function_still_registers_marshalling) {
  // declare() used to return early for a Function that already existed (e.g.
  // created by .moon bitcode linking) without registering its lowering, so
  // needsMarshalling() silently answered no.
  sun::codegen::CodegenContext cgctx("predecl_test", nullptr);
  llvm::LLVMContext& lctx = cgctx.getContext();
  llvm::Module* module = cgctx.mainModule.get();
  sun::codegen::abi::ExternCEmitter emitter(cgctx, module);

  llvm::Type* i32Ty = llvm::Type::getInt32Ty(lctx);
  auto* pairTy = llvm::StructType::get(lctx, {i32Ty, i32Ty});
  llvm::Type* params[] = {pairTy};

  // Pre-create the function with the lowered type, as bitcode linking would.
  auto lowering = sun::codegen::abi::lowerCSignature(
      llvm::Triple(module->getTargetTriple()), i32Ty, params,
      module->getDataLayout());
  auto* loweredTy = sun::codegen::abi::buildLoweredFunctionType(
      lowering, lctx, /*isVarArg=*/false);
  llvm::Function::Create(loweredTy, llvm::Function::ExternalLinkage, "pre_pair",
                         module);

  llvm::Function* declared = emitter.declare(
      "pre_pair", "predeclared aggregate argument", i32Ty, params, {}, false);
  ASSERT_NE(declared, nullptr);
  EXPECT_TRUE(emitter.needsMarshalling(declared));
}

// ============================================================================
// Extern C globals
// ============================================================================

TEST(Ffi, extern_global_requires_unsafe) {
  EXPECT_THROW(executeString(R"(
    extern "C" var native_value: i32 as "optind";
    function main() i32 { return native_value; }
  )"),
               std::exception);
}

/** Published foreign storage preserves its link name and C ABI metadata. */
TEST(Ffi, extern_global_emits_exact_symbol_after_use) {
  auto driver = Driver::createForAOT("extern_global_ir");
  driver->compileString(R"(
    function main() i32 {
      unsafe {
        native_value = 12;
        return native_value;
      };
    }
    public extern "C" var native_value: i32 as "sun_exact_native";
  )");

  llvm::GlobalVariable* global =
      driver->getModule().getGlobalVariable("sun_exact_native");
  ASSERT_NE(global, nullptr);
  EXPECT_TRUE(global->isDeclaration());
  EXPECT_NE(global->getMetadata("sun.cabi"), nullptr);
  EXPECT_EQ(driver->getModule().getGlobalVariable("native_value"), nullptr);
}

TEST(Ffi_Link, extern_globals_read_write_pointer_and_struct) {
  if (ffiTestLibDir().empty()) {
    GTEST_SKIP() << "testlib dir unknown";
  }
  LinkOptions opts;
  opts.libraries = {"sun_ffi_testlib"};
  opts.searchPaths = {ffiTestLibDir()};
  auto libs = sun::driver::loadNativeLibraries(opts);
  ASSERT_TRUE(libs.failed.empty());

  auto value = executeString(R"(
    class Pair {
      var a: i32;
      var b: i32;
    }

    extern "C" var value: i32 as "sun_ffi_global_value";
    extern "C" var pointer: raw_ptr<i32> as "sun_ffi_global_pointer";
    extern "C" var pair: Pair as "sun_ffi_global_pair";

    function main() i32 {
      unsafe {
        value = value + 3;
        pair.a = pair.a + 1;
        return value + _load<i32>(pointer, 0) + pair.a * 10 + pair.b;
      };
    }
  )");
  EXPECT_EQ(value, 20 + 20 + 50 + 5);
}

TEST(Ffi_Link, compatible_native_global_redeclarations_are_idempotent) {
  if (ffiTestLibDir().empty()) {
    GTEST_SKIP() << "testlib dir unknown";
  }
  LinkOptions opts;
  opts.libraries = {"sun_ffi_testlib"};
  opts.searchPaths = {ffiTestLibDir()};
  auto libs = sun::driver::loadNativeLibraries(opts);
  ASSERT_TRUE(libs.failed.empty());

  auto value = executeString(R"(
    extern "C" var first: i32 as "sun_ffi_global_value";
    extern "C" var second: i32 as "sun_ffi_global_value";
    function main() i32 {
      unsafe {
        first = 23;
        return second;
      };
    }
  )");
  EXPECT_EQ(value, 23);
}

TEST(Ffi, conflicting_native_global_redeclarations_fail) {
  EXPECT_THROW(Driver::createForAOT("extern_global_conflict")->compileString(R"(
    extern "C" var first: i32 as "same_native";
    extern "C" var second: i64 as "same_native";
    function main() i32 { return 0; }
  )"),
               std::exception);
}

TEST(Ffi, extern_global_derived_and_compound_access_require_unsafe) {
  EXPECT_THROW(
      Driver::createForAOT("extern_global_field_safety")->compileString(R"(
    class Pair {
      var first: i32;
      var second: i32;
    }
    extern "C" var pair: Pair as "native_pair";
    function main() i32 { return pair.first; }
  )"),
      std::exception);

  EXPECT_THROW(
      Driver::createForAOT("extern_global_compound_safety")->compileString(R"(
    extern "C" var value: i32 as "native_value";
    function main() i32 {
      value += 1;
      return 0;
    }
  )"),
      std::exception);
}

TEST(Ffi, private_extern_global_is_not_visible_outside_its_module) {
  EXPECT_THROW(
      Driver::createForAOT("extern_global_visibility")->compileString(R"(
    public module wrapper {
      extern "C" var hidden: i32 as "native_hidden";
    }
    function main() i32 {
      unsafe { return wrapper.hidden; };
    }
  )"),
      std::exception);
}

TEST(Ffi, native_function_and_global_kind_collision_fails) {
  EXPECT_THROW(
      Driver::createForAOT("extern_global_kind_collision")->compileString(R"(
    extern "C" var storage: i32 as "same_native_kind";
    extern "C" function operation() i32 as "same_native_kind";
    function main() i32 { return 0; }
  )"),
      std::exception);
}

/** Verify native and Sun globals remain distinct when both are used. */
TEST(Ffi, native_global_and_sun_definition_have_distinct_symbols) {
  auto driver = Driver::createForAOT("extern_global_definition_collision");
  ASSERT_NO_THROW(driver->compileString(R"(
    var defined: i32 = 1;
    extern "C" var imported: i32 as "defined";
    /** Keep both storage locations live through optimization. */
    function main() i32 { return defined + unsafe { imported; }; }
  )"));
  auto* native = driver->getModule().getGlobalVariable("defined");
  ASSERT_NE(native, nullptr);
  EXPECT_TRUE(native->isDeclaration());
  size_t sunDefinitions = 0;
  for (const auto& global : driver->getModule().globals()) {
    if (!global.isDeclaration() && global.getName().starts_with("_SUN2_")) {
      ++sunDefinitions;
    }
  }
  EXPECT_EQ(sunDefinitions, 1u);
}

// ============================================================================
// Externs inside a .moon bundle
// ============================================================================

/** Check bundled native names before optimization and execute the imported
 * wrapper. */
TEST(Ffi, extern_symbol_survives_moon_bundling) {
  // A bundle's own symbols carry its hash prefix for isolation. A C extern's
  // name *is* its ABI, so prefixing it would rename the libc symbol out of
  // existence and the import would fail to link.
  namespace fs = std::filesystem;
  initTestEnvironment();

  fs::path dir = fs::temp_directory_path() / "sun_ffi_moon_test";
  fs::create_directories(dir);
  fs::path libSrc = dir / "cwrap.sun";
  {
    std::ofstream out(libSrc);
    out << R"(
      public module cwrap {
          // Private: users of the bundle get the wrapper, not the C symbol.
          extern "C" function c_labs(x: i64) i64 as "labs";
          extern "C" var c_option_index: i32 as "optind";
          public extern "C" var native_option_index: i32 as "optind";

          public function magnitude(x: i64) i64 {
              return unsafe { c_labs(x); };
          }

          public function option_index() i32 {
              return unsafe { c_option_index; };
          }
      }
    )";
  }

  fs::path moonPath = dir / "cwrap.moon";
  // Inspect ABI declarations before LLVM replaces libc calls with intrinsics.
  sun::moon_bundling::MoonBuildOptions options;
  options.optimize = false;
  sun::moon_bundling::MoonBuilder::build(libSrc.string(), moonPath, options);

  // The C symbol must still be spelled `labs` in the bundled bitcode.
  {
    auto reader = sun::moon_bundling::MoonReader::open(moonPath);
    ASSERT_NE(reader, nullptr);
    auto modules = reader->listModules();
    ASSERT_FALSE(modules.empty());
    llvm::LLVMContext context;
    auto bundled = reader->loadModule(modules[0], context);
    ASSERT_NE(bundled, nullptr);
    llvm::Function* labs = bundled->getFunction("labs");
    ASSERT_NE(labs, nullptr);
    EXPECT_TRUE(labs->hasFnAttribute("sun.cabi"));
    llvm::GlobalVariable* optind = bundled->getGlobalVariable("optind");
    ASSERT_NE(optind, nullptr);
    EXPECT_NE(optind->getMetadata("sun.cabi"), nullptr);
  }

  auto driver = Driver::createForJIT("ffi_moon_main");
  driver->setMoonImports({sun::moon_bundling::MoonImport(moonPath.string())});
  auto value = driver->executeString(R"(
    using cwrap;

    function main() i64 {
        unsafe {
            return magnitude(-91) + native_option_index - option_index();
        };
    }
  )");
  EXPECT_EQ(value, 91);
}

TEST(Ffi, extern_coexists_with_intrinsic_of_same_symbol) {
  // The compiler's own intrinsics declare libc symbols (see
  // include/codegen/intrinsics/libc.h). An extern naming one of them must agree
  // on the signature — `open` is C-variadic there, so it must be here too.
  auto value = executeString(R"(
    extern "C" function c_close(fd: i32) i32 as "close";

    function main() i32 {
        var fd: i32 = unsafe { __file_open("/dev/null", 0); };
        if (fd < 0) { return -1; }
        unsafe { c_close(fd); };
        return 7;
    }
  )");
  EXPECT_EQ(value, 7);
}

// ============================================================================
// Extern visibility
// ============================================================================

TEST(Ffi, private_extern_is_not_reachable_from_outside_its_module) {
  // An extern's Sun-side name is scoped to its module like any other item;
  // only the emitted symbol is fixed by C. Without that, a library could not
  // wrap a C function without also exporting it.
  EXPECT_THROW(executeString(R"(
    public module wrap {
        extern "C" function c_abs(x: i32) i32 as "abs";
        public function magnitude(x: i32) i32 {
            return unsafe { c_abs(x); };
        }
    }
    using wrap;

    function main() i32 {
        return unsafe { c_abs(-1); };
    }
  )"),
               std::exception);
}

TEST(Ffi, public_extern_is_reachable_and_keeps_its_c_symbol) {
  auto value = executeString(R"(
    public module wrap {
        public extern "C" function c_abs(x: i32) i32 as "abs";
        public function magnitude(x: i32) i32 {
            return unsafe { c_abs(x); };
        }
    }
    using wrap;

    function main() i32 {
        return magnitude(-20) + unsafe { c_abs(-22); };
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Ffi, same_c_symbol_wrapped_privately_in_two_modules) {
  // Two modules may each declare the same C function under their own name.
  // The Sun names are module-scoped; the symbol is shared.
  auto value = executeString(R"(
    public module a {
        extern "C" function abs_a(x: i32) i32 as "abs";
        public function f(x: i32) i32 { return unsafe { abs_a(x); }; }
    }
    public module b {
        extern "C" function abs_b(x: i32) i32 as "abs";
        public function g(x: i32) i32 { return unsafe { abs_b(x); }; }
    }

    function main() i32 {
        return a.f(-20) + b.g(-22);
    }
  )");
  EXPECT_EQ(value, 42);
}

/** Incompatible C declarations fail with both origins and the differing part.
 */
TEST(Ffi, conflicting_native_signatures_report_both_declarations) {
  for (const auto& [declaration, difference] :
       std::vector<std::pair<std::string, std::string>>{
           {"extern \"C\" function second(x: i64) i32 as \"native_conflict\";",
            "parameter 1"},
           {"extern \"C\" function second(x: i32) i64 as \"native_conflict\";",
            "return type"},
           {"extern \"C\" function second(x: i32, y: i32) i32 as "
            "\"native_conflict\";",
            "parameter count"},
           {"extern \"C\" function second(x: i32, ...) i32 as "
            "\"native_conflict\";",
            "variadic status"}}) {
    auto driver = Driver::createForAOT("native_conflict");
    auto analyzed = driver->analyzeString(
        "/** First native binding. */ extern \"C\" function first(x: i32) i32 "
        "as \"native_conflict\"; /** Conflicting native binding. */ " +
        declaration);
    ASSERT_TRUE(analyzed.error.has_value());
    const std::string diagnostic = analyzed.error->what();
    for (const auto& expected :
         {std::string("native_conflict"), std::string("first"),
          std::string("second"), difference}) {
      EXPECT_NE(diagnostic.find(expected), std::string::npos) << diagnostic;
    }
  }
}

/** Compatible aliases share a native declaration and remain callable. */
TEST(Ffi, compatible_native_aliases) {
  EXPECT_EQ(executeString(R"(
    /** First binding to libc absolute value. */
    extern "C" function first(x: i32) i32 as "abs";
    /** Another compatible binding. */
    extern "C" function second(x: i32) i32 as "abs";
    /** Exercise both aliases. */
    function main() i32 { return unsafe { first(-3) + second(-4); }; }
  )"),
            7);
}

/** Raw pointer aliases share the C ABI for both parameters and return values.
 */
TEST(Ffi, native_aliases_with_different_pointer_pointees) {
  EXPECT_EQ(executeString(R"(
    /** Bind allocation with a byte pointer result. */
    extern "C" function bytes(size: i64) raw_ptr<u8> as "malloc";
    /** Bind allocation with a word pointer result. */
    extern "C" function words(size: i64) raw_ptr<u64> as "malloc";
    /** Release a byte allocation. */
    extern "C" function free_bytes(buffer: raw_ptr<u8>) void as "free";
    /** Release a word allocation. */
    extern "C" function free_words(buffer: raw_ptr<u64>) void as "free";
    /** Exercise both typed views of the native symbols. */
    function main() i32 {
      unsafe {
        var b = bytes(8);
        var w = words(8);
        free_bytes(b);
        free_words(w);
      };
      return 7;
    }
  )"),
            7);
}

/** Rejects otherwise matching buffer bindings with incompatible count types. */
TEST(Ffi, native_buffer_aliases_preserve_signature_checks) {
  for (const std::string& countType : {"i64", "i32", "raw_ptr<u8>"}) {
    auto driver = Driver::createForAOT("native_buffer_aliases");
    auto analyzed = driver->analyzeString(R"(
      /** Read bytes through the native buffer parameter. */
      extern "C" function bytes(fd: i32, buf: raw_ptr<u8>, count: i64) i64 as "read";
      /** Bind the same buffer operation with another count type. */
      extern "C" function words(fd: i32, buf: raw_ptr<u8>, count: )" +
                                          countType + ") i64 as \"read\";");
    EXPECT_EQ(analyzed.error.has_value(), countType != "i64");
    if (analyzed.error) {
      EXPECT_NE(std::string(analyzed.error->what()).find("parameter 3"),
                std::string::npos);
    }
  }
}

/** Independent native struct mirrors share a C pointer parameter. */
TEST(Ffi, native_aliases_with_independent_reference_types) {
  EXPECT_EQ(executeString(R"(
    /** First binding owns its native struct mirror. */
    module first {
      /** Storage initialized through libc. */
      class Value { public var number: i32; }
      /** Clear the mirrored value. */
      extern "C" function clear(value: ref Value, byte: i32, size: u64)
          raw_ptr<u8> as "memset";
      /** Exercise the reference binding. */
      public function run() i32 {
        var value: Value = { number: 42 };
        unsafe { clear(value, 0, _sizeof<Value>()); };
        return value.number;
      }
    }
    /** A second binding has a distinct nominal mirror. */
    module second {
      /** Storage initialized through libc. */
      class Value { public var number: i32; }
      /** Clear the independently mirrored value. */
      extern "C" function clear(value: ref Value, byte: i32, size: u64)
          raw_ptr<u8> as "memset";
      /** Exercise the second reference binding. */
      public function run() i32 {
        var value: Value = { number: 42 };
        unsafe { clear(value, 0, _sizeof<Value>()); };
        return value.number;
      }
    }
    /** Both bindings must link to and call the same native symbol. */
    function main() i32 { return first.run() + second.run(); }
  )"),
            0);
}

/** Distinguish ordinary pointer contracts from scalar and array-view conflicts.
 */
TEST(Ffi, native_reference_aliases_preserve_signature_checks) {
  for (const std::string& parameter :
       {"raw_ptr<u8>", "const ref i64", "i64", "ref array<i32>"}) {
    auto driver = Driver::createForAOT("native_reference_aliases");
    testing::internal::CaptureStderr();
    auto analyzed =
        driver->analyzeString(R"(
      /** Bind a native address. */
      extern "C" function first(value: ref i32) void as "native_address";
      /** Declare an alternative view of the parameter. */
      extern "C" function second(value: )" +
                              parameter + ") void as \"native_address\";");
    const auto warning = testing::internal::GetCapturedStderr();
    const bool incompatible =
        parameter == "i64" || parameter == "ref array<i32>";
    EXPECT_EQ(analyzed.error.has_value(), incompatible);
    if (!incompatible) {
      EXPECT_NE(warning.find("parameter 1"), std::string::npos);
      EXPECT_NE(warning.find("Pointer representations match"),
                std::string::npos);
    }
  }
}

/** Imported struct references may alias a consumer's independent C mirror. */
TEST(Ffi, native_reference_alias_from_moon) {
  namespace fs = std::filesystem;
  initTestEnvironment();
  const auto dir = fs::current_path() / "tmp" / "ffi_reference_alias";
  fs::create_directories(dir);
  const auto source = dir / "binding.sun";
  const auto moon = dir / "binding.moon";
  {
    std::ofstream out(source);
    out << R"(
      /** Own a private mirror of a native buffer. */
      public module binding {
        /** Native storage passed by address. */
        class Buffer { var number: i32; }
        /** Bind the native operation using this bundle's type. */
        extern "C" function clear(value: ref Buffer, byte: i32, size: u64)
            raw_ptr<u8> as "memset";
      }
    )";
  }
  sun::moon_bundling::MoonBuildOptions options;
  options.optimize = false;
  sun::moon_bundling::MoonBuilder::build(source.string(), moon, options);
  auto driver = Driver::createForAOT("moon_reference_alias");
  driver->setMoonImports({sun::moon_bundling::MoonImport(moon.string())});
  testing::internal::CaptureStderr();
  auto analyzed = driver->analyzeString(R"(
    /** Consumer-owned native storage. */
    class Buffer { var number: i32; }
    /** Bind the same native operation with a distinct Sun type identity. */
    extern "C" function clear(value: ref Buffer, byte: i32, size: u64)
        raw_ptr<u8> as "memset";
  )");
  const auto warning = testing::internal::GetCapturedStderr();
  EXPECT_FALSE(analyzed.error.has_value());
  EXPECT_EQ(warning.find("Conflicting signatures"), std::string::npos);
  fs::remove_all(dir);
}

/** Imported private externs retain their source identity in diagnostics. */
TEST(Ffi, conflicting_native_signature_from_moon) {
  namespace fs = std::filesystem;
  initTestEnvironment();
  const fs::path dir = fs::current_path() / "tmp" / "ffi_signature_conflict";
  fs::create_directories(dir);
  const auto source = dir / "native_binding.sun";
  const auto moon = dir / "native_binding.moon";
  {
    std::ofstream out(source);
    out << R"(
      /** Wrap a private native binding. */
      public module native_binding {
        /** Original integer-based signal binding. */
        extern "C" function original(sig: i32, handler: i64) i64 as "signal";
        /** Keep the native declaration in the compiled module. */
        public function install(sig: i32, handler: i64) i64 {
          return unsafe { original(sig, handler); };
        }
      }
    )";
  }
  sun::moon_bundling::MoonBuildOptions options;
  options.optimize = false;
  sun::moon_bundling::MoonBuilder::build(source.string(), moon, options);
  auto driver = Driver::createForAOT("moon_signature_conflict");
  driver->setMoonImports({sun::moon_bundling::MoonImport(moon.string())});
  const std::string client = R"(
      /** Typed signal binding conflicts with the imported integer binding. */
      extern "C" function typed(sig: i32, handler: function (i32) void)
          raw_ptr<u8> as "signal";
      /** Signal callback. */
      function callback(sig: i32) void {}
      /** Exercise the conflicting signature. */
      function main() i32 {
        unsafe { typed(2, callback); };
        return 0;
      }
    )";
  auto analyzed = driver->analyzeString(client);
  ASSERT_TRUE(analyzed.error.has_value());
  const std::string diagnostic = analyzed.error->what();
  EXPECT_NE(diagnostic.find("Conflicting signatures"), std::string::npos);
  EXPECT_NE(diagnostic.find("signal"), std::string::npos);
  EXPECT_NE(diagnostic.find("original"), std::string::npos);
  EXPECT_NE(diagnostic.find("typed"), std::string::npos);
  EXPECT_NE(diagnostic.find("native_binding.sun"), std::string::npos);
  EXPECT_NE(diagnostic.find("parameter 2"), std::string::npos);
  auto compiler = Driver::createForAOT("moon_signature_codegen");
  compiler->setMoonImports({sun::moon_bundling::MoonImport(moon.string())});
  testing::internal::CaptureStderr();
  EXPECT_THROW(compiler->compileString(client), sun::support::SunError);
  const auto compiledWarning = testing::internal::GetCapturedStderr();
  EXPECT_EQ(compiledWarning.find("[sun][warning]"), std::string::npos);
  fs::remove_all(dir);
}

/** Compare callback types across modules even though LLVM lowers both to ptr.
 */
TEST(Ffi, native_callback_conflicts_during_analysis) {
  auto driver = Driver::createForAOT("callback_conflict_analysis");
  auto analyzed = driver->analyzeString(R"(
    /** First native binding scope. */
    module first_scope {
      /** Register a callback receiving an integer. */
      extern "C" function first(handler: function (i32) void) void as "register_callback";
    }
    /** Second native binding scope. */
    module second_scope {
      /** Conflicting callback parameter width. */
      extern "C" function second(handler: function (i64) void) void as "register_callback";
    }
  )");
  ASSERT_TRUE(analyzed.error.has_value());
  const std::string diagnostic = analyzed.error->what();
  EXPECT_NE(diagnostic.find("Conflicting signatures"), std::string::npos);
  EXPECT_NE(diagnostic.find("function (i32) void"), std::string::npos);
  EXPECT_NE(diagnostic.find("function (i64) void"), std::string::npos);

  // A fresh editor analysis must not retain declarations from the previous run.
  auto next = driver->analyzeString(R"(
    /** Independent binding in a new analysis session. */
    extern "C" function next(handler: function (i64) void) void as "register_callback";
  )");
  EXPECT_FALSE(next.error.has_value());
}

/** Recursive record mirrors and callbacks compare structurally at the boundary.
 */
TEST(Ffi, native_record_alias_structure) {
  for (const std::string& field : {"i32", "i64"}) {
    auto driver = Driver::createForAOT("native_record_structure");
    testing::internal::CaptureStderr();
    auto analyzed = driver->analyzeString(R"(
      /** First independently declared linked record. */
      class First { var next: raw_ptr<First>; var value: i32; }
      /** Second independently declared linked record. */
      class Second { var next: raw_ptr<Second>; var value: )" +
                                          field + R"(; }
      /** Register a callback over the first native record. */
      extern "C" function first(callback: function (ref First) void) void as "visit_record";
      /** Register a callback over the second native record. */
      extern "C" function second(callback: function (ref Second) void) void as "visit_record";
    )");
    const auto warning = testing::internal::GetCapturedStderr();
    EXPECT_FALSE(analyzed.error.has_value());
    EXPECT_EQ(warning.find("Conflicting signatures") != std::string::npos,
              field != "i32");
  }
}

/** Narrow signedness conflicts are rejected even when LLVM widths match. */
TEST(Ffi, native_extension_conflicts_are_rejected) {
  auto driver = Driver::createForAOT("native_extensions", "arm64-apple-darwin",
                                     false, false);
  EXPECT_THROW(driver->compileString(R"(
    /** Signed narrow binding. */
    extern "C" function signed_value(value: i8) i8 as "native_extension";
    /** Unsigned binding requiring different ABI extensions. */
    extern "C" function unsigned_value(value: u8) u8 as "native_extension";
  )"),
               sun::support::SunError);
}

/** Aggregate/scalar conflicts cannot reach target-specific ABI lowering. */
TEST(Ffi, native_aggregate_conflicts_are_rejected) {
  for (const std::string& target : {"x86_64-linux-gnu", "arm64-apple-darwin"}) {
    auto driver =
        Driver::createForAOT("native_aggregate", target, false, false);
    EXPECT_THROW(driver->compileString(R"(
      /** A native record requiring indirect argument and result storage. */
      class Record { public var a: i64; public var b: i64; public var c: i64; }
      /** Aggregate binding. */
      extern "C" function aggregate(value: Record) Record as "native_record";
      /** Incompatible scalar binding. */
      extern "C" function scalar(value: i64) i64 as "native_record";
    )"),
                 sun::support::SunError);
  }
}

/** A pointer-only mismatch identifies the parameter and both binding origins.
 */
TEST(Ffi, native_pointee_warning_identifies_parameter) {
  auto driver = Driver::createForAOT("native_pointees");
  testing::internal::CaptureStderr();
  auto analyzed = driver->analyzeString(R"(
    /** Original socket-address length type. */
    extern "C" function first(fd: i32, address: raw_ptr<u8>, length: raw_ptr<u32>, flags: i32) i32 as "accept4";
    /** Incorrect pointed-to storage type with the same pointer representation. */
    extern "C" function second(fd: i32, address: raw_ptr<u8>, length: raw_ptr<u8>, flags: i32) i32 as "accept4";
  )",
                                        "native_pointees.sun");
  const auto diagnostic = testing::internal::GetCapturedStderr();
  ASSERT_FALSE(analyzed.error.has_value());
  for (const auto* expected :
       {"[sun][warning]", "accept4", "parameter 3",
        "raw_ptr<u32> versus raw_ptr<u8>", "first", "second",
        "native_pointees.sun", "Pointer representations match"}) {
    EXPECT_NE(diagnostic.find(expected), std::string::npos) << diagnostic;
  }
}

/** Pointer result warnings identify the return type rather than a parameter. */
TEST(Ffi, native_pointee_warning_identifies_result) {
  auto driver = Driver::createForAOT("native_result_pointees");
  testing::internal::CaptureStderr();
  auto analyzed = driver->analyzeString(R"(
    /** Byte view of an opaque result. */
    extern "C" function first() raw_ptr<u8> as "native_result";
    /** Word view of the same result. */
    extern "C" function second() raw_ptr<u32> as "native_result";
  )");
  const auto diagnostic = testing::internal::GetCapturedStderr();
  ASSERT_FALSE(analyzed.error.has_value());
  EXPECT_NE(diagnostic.find("return type: raw_ptr<u8> versus raw_ptr<u32>"),
            std::string::npos)
      << diagnostic;
}

/** Interface-reference results cannot alias plain pointer results. */
TEST(Ffi, native_interface_reference_result_conflict) {
  for (bool reverse : {false, true}) {
    auto driver = Driver::createForAOT("native_interface_result");
    const std::string first = reverse ? "ref Value" : "raw_ptr<u8>";
    const std::string second = reverse ? "raw_ptr<u8>" : "ref Value";
    auto analyzed = driver->analyzeString(
        "/** Interface view returned by the first binding. */ "
        "interface Value { /** Reads the value. */ method get() i32; } "
        "/** First binding. */ extern \"C\" function first() " +
        first + " as \"native_interface_result\"; " +
        "/** Second binding. */ extern \"C\" function second() " + second +
        " as \"native_interface_result\";");
    ASSERT_TRUE(analyzed.error.has_value());
    const std::string diagnostic = analyzed.error->what();
    EXPECT_NE(diagnostic.find("Conflicting signatures"), std::string::npos)
        << diagnostic;
    EXPECT_NE(diagnostic.find("return type"), std::string::npos) << diagnostic;
  }
}

/** A nested pointer's assignability cannot hide a different storage contract.
 */
TEST(Ffi, native_nested_pointee_contract_warns) {
  auto driver = Driver::createForAOT("native_nested_pointees");
  testing::internal::CaptureStderr();
  auto analyzed = driver->analyzeString(R"(
    /** Address of raw-pointer storage. */
    extern "C" function first(value: raw_ptr<raw_ptr<u8>>) void as "native_nested";
    /** Address of fat-pointer storage. */
    extern "C" function second(value: raw_ptr<static_ptr<u8>>) void as "native_nested";
  )");
  const auto diagnostic = testing::internal::GetCapturedStderr();
  ASSERT_FALSE(analyzed.error.has_value());
  EXPECT_NE(diagnostic.find("parameter 1"), std::string::npos) << diagnostic;
  EXPECT_NE(diagnostic.find("Pointer representations match"),
            std::string::npos);
}

/** Thin raw pointers must not compare equal to fat static-pointer descriptors.
 */
TEST(Ffi, native_pointer_and_descriptor_conflict) {
  for (bool reverse : {false, true}) {
    auto driver = Driver::createForAOT("native_descriptor");
    const std::string first = reverse ? "static_ptr<u8>" : "raw_ptr<u8>";
    const std::string second = reverse ? "raw_ptr<u8>" : "static_ptr<u8>";
    auto analyzed = driver->analyzeString(
        "/** First binding. */ extern \"C\" function first(value: " + first +
        ") void as \"native_descriptor\"; " +
        "/** Second binding. */ extern \"C\" function second(value: " + second +
        ") void as \"native_descriptor\";");
    ASSERT_TRUE(analyzed.error.has_value());
    EXPECT_NE(std::string(analyzed.error->what()).find("parameter 1"),
              std::string::npos);
  }
}

/** Compares explicit Sun alignment with native C sizes, offsets and calls. */
TEST(Ffi_Alignment, native_layout_and_calls) {
  ASSERT_TRUE(loadFfiTestLib());
  sun::driver::initTestEnvironment();
  auto driver = sun::driver::Driver::createForJIT();
  EXPECT_EQ(driver->executeString(R"(
    /** Mirrors the native padded reading. */
    class Reading { var status: u8; var value: i32; }
    /** Mirrors a C record explicitly aligned to a cache line. */
    class Aligned { alignment: 64 var value: i32; }
    /** Mirrors a C record containing an aligned array. */
    class Outer { var prefix: u8; var items: array<Aligned, 2>; var suffix: u8; }
    _assert_c_layout<Reading>(8, 4, 0, 4);
    _assert_c_layout<Aligned>(64, 64, 0);
    _assert_c_layout<Outer>(256, 64, 0, 64, 192);
    /** Reads native layout measurements. */
    extern "C" function sun_ffi_aligned_layout(index: i32) i64;
    /** Creates an aligned native value. */
    extern "C" function sun_ffi_aligned_make(value: i32) Aligned;
    /** Consumes an aligned native value. */
    extern "C" function sun_ffi_aligned_take(value: Aligned) i32;
    /** Checks a native pointer's alignment. */
    extern "C" function sun_ffi_aligned_address(value: ref Aligned) i32;
    /** Checks native layouts and both directions of by-value calls. */
    function main() i32 {
      unsafe {
        if (sun_ffi_aligned_layout(0) != _sizeof<Reading>()) { return 1; }
        if (sun_ffi_aligned_layout(1) != _alignof<Reading>()) { return 2; }
        if (sun_ffi_aligned_layout(2) != 4) { return 3; }
        if (sun_ffi_aligned_layout(3) != _sizeof<Aligned>()) { return 4; }
        if (sun_ffi_aligned_layout(4) != _alignof<Aligned>()) { return 5; }
        if (sun_ffi_aligned_layout(5) != _sizeof<Outer>()) { return 6; }
        if (sun_ffi_aligned_layout(6) != _alignof<Outer>()) { return 7; }
        if (sun_ffi_aligned_layout(7) != 64) { return 8; }
        if (sun_ffi_aligned_layout(8) != 192) { return 9; }
        var value = sun_ffi_aligned_make(42);
        if (sun_ffi_aligned_address(value) != 1) { return 10; }
        return sun_ffi_aligned_take(value);
      };
    }
  )"),
            42);
}
