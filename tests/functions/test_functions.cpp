// tests/functions/test_functions.cpp - Plain (non-generic) named functions
//
// Covers: parameter passing, recursion, declaration order, overload
// resolution, and how class arguments move or borrow. Generic functions
// live in Functions_Generic; lambdas live in Lambdas_*.

#include <gtest/gtest.h>

#include "driver/execution_utils.h"
#include "support/error.h"

using sun::driver::executeString;
using sun::support::SunError;

TEST(Functions, by_value_primitive_param) {
  auto value = executeString(R"(
    function double_it(x: i32) i32 {
        return x * 2;
    }

    function main() i32 {
        return double_it(21);
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Functions, multiple_params) {
  auto value = executeString(R"(
    function combine(a: i32, b: i32, c: i32) i32 {
        return a + b * c;
    }

    function main() i32 {
        return combine(2, 3, 4);
    }
  )");
  EXPECT_EQ(value, 14);
}

TEST(Functions, argument_is_a_copy_not_an_alias) {
  auto value = executeString(R"(
    function clobber(x: i32) i32 {
        x = 99;
        return x;
    }

    function main() i32 {
        var v = 5;
        clobber(v);
        return v;
    }
  )");
  EXPECT_EQ(value, 5);
}

TEST(Functions, call_before_definition) {
  // Declaration order does not matter at module level.
  auto value = executeString(R"(
    function main() i32 {
        return later(4);
    }

    function later(a: i32) i32 {
        return a * 2;
    }
  )");
  EXPECT_EQ(value, 8);
}

TEST(Functions, recursion) {
  auto value = executeString(R"(
    function fact(n: i32) i32 {
        if (n <= 1) {
            return 1;
        }
        return n * fact(n - 1);
    }

    function main() i32 {
        return fact(5);
    }
  )");
  EXPECT_EQ(value, 120);
}

TEST(Functions, mutual_recursion) {
  auto value = executeString(R"(
    function is_even(n: i32) bool {
        if (n == 0) {
            return true;
        }
        return is_odd(n - 1);
    }

    function is_odd(n: i32) bool {
        if (n == 0) {
            return false;
        }
        return is_even(n - 1);
    }

    function main() i32 {
        if (is_even(10)) {
            return 1;
        }
        return 0;
    }
  )");
  EXPECT_EQ(value, 1);
}

TEST(Functions, nested_calls) {
  auto value = executeString(R"(
    function inc(x: i32) i32 { return x + 1; }
    function twice(x: i32) i32 { return x * 2; }

    function main() i32 {
        return twice(inc(twice(5)));
    }
  )");
  EXPECT_EQ(value, 22);
}

TEST(Functions, void_return) {
  auto value = executeString(R"(
    var g: i32 = 0;

    function bump() void {
        g = g + 4;
    }

    function main() i32 {
        bump();
        bump();
        return g;
    }
  )");
  EXPECT_EQ(value, 8);
}

TEST(Functions, float_params_and_return) {
  auto value = executeString(R"(
    function half(x: f64) f64 {
        return x / 2.0;
    }

    function main() i32 {
        if (half(9.0) == 4.5) {
            return 1;
        }
        return 0;
    }
  )");
  EXPECT_EQ(value, 1);
}

TEST(Functions, ref_class_param_borrows) {
  // A ref parameter borrows, so the caller can keep using the value.
  auto value = executeString(R"(
    class Box {
        var v: i32;
        init(v: i32) { this.v = v; }
        method get() i32 { return this.v; }
    }

    function peek(b: ref Box) i32 {
        return b.get();
    }

    function main() i32 {
        var b = Box(6);
        return peek(b) + peek(b);
    }
  )");
  EXPECT_EQ(value, 12);
}

TEST(Functions, ref_class_param_can_mutate_caller_value) {
  auto value = executeString(R"(
    class Box {
        var v: i32;
        init(v: i32) { this.v = v; }
        method bump() void { this.v = this.v + 1; }
        method get() i32 { return this.v; }
    }

    function bump_twice(b: ref Box) void {
        b.bump();
        b.bump();
    }

    function main() i32 {
        var b = Box(5);
        bump_twice(b);
        return b.get();
    }
  )");
  EXPECT_EQ(value, 7);
}

TEST(Functions, returns_class_by_value) {
  auto value = executeString(R"(
    class Box {
        var v: i32;
        init(v: i32) { this.v = v; }
        method get() i32 { return this.v; }
    }

    function make(n: i32) Box {
        return Box(n);
    }

    function main() i32 {
        var b = make(21);
        return b.get() * 2;
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Functions, class_by_value_param_is_a_move) {
  auto value = executeString(R"(
    class Box {
        var v: i32;
        init(v: i32) { this.v = v; }
        method get() i32 { return this.v; }
    }

    function eat(b: Box) i32 {
        return b.get();
    }

    function main() i32 {
        var b = Box(6);
        return eat(b);
    }
  )");
  EXPECT_EQ(value, 6);
}

TEST(Functions, use_after_passing_class_by_value_is_error) {
  // Passing a class by value moves it; the caller cannot touch it again.
  EXPECT_THROW(executeString(R"(
        class Box {
            var v: i32;
            init(v: i32) { this.v = v; }
            method get() i32 { return this.v; }
        }

        function eat(b: Box) i32 {
            return b.get();
        }

        function main() i32 {
            var b = Box(6);
            var x = eat(b);
            return x + b.get();
        }
      )"),
               SunError);
}

TEST(Functions, overload_resolution_by_param_type) {
  auto value = executeString(R"(
    function f(a: i32) i32 { return 1; }
    function f(a: f64) i32 { return 2; }

    function main() i32 {
        return f(1.5);
    }
  )");
  EXPECT_EQ(value, 2);
}

TEST(Functions, overload_resolution_by_arity) {
  auto value = executeString(R"(
    function f(a: i32) i32 { return 1; }
    function f(a: i32, b: i32) i32 { return 2; }

    function main() i32 {
        return f(1, 2);
    }
  )");
  EXPECT_EQ(value, 2);
}

// A call site reads through a raw_ptr<T> where ref T or a primitive T is
// expected. Overload lookup follows the same rule, so the call finds the
// overload instead of reporting that none matches.
TEST(Functions, overload_lookup_reads_through_a_raw_ptr) {
  auto value = executeString(R"(
    class P { var v: i32; init() { this.v = 3; } }
    function read(p: ref P) i32 { return p.v; }
    function read(x: i32) i32 { return x + 100; }

    function main() i32 {
        var p = P();
        var rp: raw_ptr<P> = _address_of<P>(p);
        return read(rp);
    }
  )");
  EXPECT_EQ(value, 3);
}

TEST(Functions, overload_lookup_reads_a_primitive_through_a_raw_ptr) {
  auto value = executeString(R"(
    function twice(x: i32) i32 { return x * 2; }
    function twice(x: i64) i64 { return x * 3; }

    function main() i32 {
        var n: i32 = 4;
        var rp: raw_ptr<i32> = _address_of<i32>(n);
        return twice(rp);
    }
  )");
  EXPECT_EQ(value, 8);
}

TEST(Functions, wrong_argument_count_is_error) {
  EXPECT_THROW(executeString(R"(
        function f(a: i32) i32 { return a; }

        function main() i32 {
            return f(1, 2);
        }
      )"),
               SunError);
}

TEST(Functions, wrong_argument_type_is_error) {
  EXPECT_THROW(executeString(R"(
        function f(a: i32) i32 { return a; }

        function main() i32 {
            return f(true);
        }
      )"),
               SunError);
}

TEST(Functions, unknown_function_is_error) {
  EXPECT_THROW(executeString(R"(
        function main() i32 {
            return nowhere(1);
        }
      )"),
               SunError);
}

TEST(Functions, binding_void_call_to_inferred_var_is_error) {
  // A call that returns nothing gives an inferred `var` nothing to hold;
  // the compiler used to reach codegen and trap (issue #86).
  try {
    executeString(R"(
        function nothing() void { }

        function main() i32 {
            var t = nothing();
            return 0;
        }
      )");
    FAIL() << "Expected SunError for binding a void result";
  } catch (const SunError& e) {
    std::string msg = e.what();
    EXPECT_TRUE(msg.find("'t'") != std::string::npos)
        << "Error should name the variable, got: " << msg;
  }
}

TEST(Functions, binding_void_call_to_typed_var_is_error) {
  EXPECT_THROW(executeString(R"(
        function nothing() void { }

        function main() i32 {
            var t: void = nothing();
            return 0;
        }
      )"),
               SunError);
}

TEST(Functions, narrowing_float_argument_is_error) {
  EXPECT_SUN_ERROR_WITH_MESSAGE(executeString(R"(
    function half(x: f32) f32 { return x / 2.0; }
    function main() i32 {
        var d: f64 = 3.0;
        return _convert<i32>(half(d));
    }
  )"),
                                "expected f32, got f64");
}

TEST(Functions, widening_argument_conversions) {
  auto value = executeString(R"(
    function add(a: i64, b: f64) i64 { return a + _convert<i64>(b); }
    function main() i32 {
        var small: i16 = 40;
        var f: f32 = 2.0;
        return _convert<i32>(add(small, f));
    }
  )");
  EXPECT_EQ(value, 42);
}

// -------------------------------------------------------------------
// Returning a void expression
// -------------------------------------------------------------------
// `return f();` in a void function, where f is itself void. The expression
// is evaluated for its effect and there is no value to hand back. This is
// what lets a generic method forward a call whose result type is the type
// parameter, in the specialization where that parameter is void.

TEST(Functions, void_function_returns_a_void_call) {
  auto value = executeString(R"(
    var counter: i32 = 0;
    function bump() void { counter = counter + 1; }
    function forward() void { return bump(); }
    function main() i32 {
        forward();
        forward();
        return counter;
    }
  )");
  EXPECT_EQ(value, 2);
}

// The forwarded call still runs before the early exit it causes.
TEST(Functions, returning_a_void_call_stops_the_function) {
  auto value = executeString(R"(
    var counter: i32 = 0;
    function bump() void { counter = counter + 1; }
    function forward() void {
        return bump();
        counter = 100;
    }
    function main() i32 {
        forward();
        return counter;
    }
  )");
  EXPECT_EQ(value, 1);
}

// -------------------------------------------------------------------
// First-class function pointers
// -------------------------------------------------------------------

TEST(Functions, function_pointers_can_be_inferred_annotated_and_reassigned) {
  auto value = executeString(R"(
    function increment(x: i32) i32 { return x + 1; }
    function double(x: i32) i32 { return x * 2; }
    function apply(callback: function (i32) i32, x: i32) i32 {
        return callback(x);
    }

    function main() i32 {
        var inferred = increment;
        var callback: function (i32) i32 = inferred;
        callback = double;
        return apply(callback, 21);
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Functions, function_pointers_work_in_globals_and_fields) {
  auto value = executeString(R"(
    function add_one(x: i32) i32 { return x + 1; }
    function times_two(x: i32) i32 { return x * 2; }

    var global_callback: function (i32) i32 = add_one;

    class Handler {
        var callback: function (i32) i32;
        init(callback: function (i32) i32) { this.callback = callback; }
        method call(x: i32) i32 { return this.callback(x); }
    }

    function main() i32 {
        var handler = Handler(times_two);
        return handler.call(global_callback(20));
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Functions, function_pointers_can_be_returned_and_called_immediately) {
  auto value = executeString(R"(
    function add_one(x: i32) i32 { return x + 1; }
    function times_two(x: i32) i32 { return x * 2; }

    function choose(double_it: bool) function (i32) i32 {
        if (double_it) { return times_two; }
        return add_one;
    }

    function main() i32 { return choose(true)(21); }
  )");
  EXPECT_EQ(value, 42);
}

TEST(Functions, expected_pointer_type_selects_an_overload) {
  auto value = executeString(R"(
    function select(x: i32) i32 { return x * 2; }
    function select(x: f64) i32 { return 7; }

    function main() i32 {
        var callback: function (i32) i32 = select;
        return callback(21);
    }
  )");
  EXPECT_EQ(value, 42);
}

/** A pointer annotation selects a specialization from a named module. */
TEST(Functions, module_qualified_generic_function_pointer) {
  EXPECT_EQ(executeString(R"(
    module values {
      /** Returns its argument. */
      public function identity<T>(value: T) T { return value; }
    }
    /** Calls the specialization selected by the pointer type. */
    function main() i32 {
      var callback: function (i32) i32 = values.identity;
      return callback(42);
    }
  )"),
            42);
}

TEST(Functions, overloaded_function_value_without_context_is_ambiguous) {
  EXPECT_THROW(executeString(R"(
    function select(x: i32) i32 { return x; }
    function select(x: f64) i32 { return 0; }
    function main() i32 {
        var callback = select;
        return callback(1);
    }
  )"),
               SunError);
}

TEST(Functions, nonthrowing_pointer_widens_to_throwing_pointer) {
  auto value = executeString(R"(


/** Represents a fixture failure without a standard-library dependency. */
exception Error {
  /** Creates the fixture failure. */
  init() {}
  /** Returns its numeric code. */
  const method code() i32 {
    return 1;
  }
  /** Returns a static description. */
  const method message() static_ptr<u8> {
    return "failure";
  }
}
/** Owns successes and concrete fixture errors. */


function double(x: i32) i32 throws {
  return x * 2;
}

function invoke(callback: function (i32) i32 throws, x: i32) i32 throws {
  return  callback(x);
}

function main() i32 {
  try { var value = invoke(double, 21);
return value; } catch (error: Error) { return -1; }
}
)");
  EXPECT_EQ(value, 42);
}

TEST(Functions, throwing_pointer_propagates_indirect_exceptions) {
  auto value = executeString(R"(

/** Owns successes and concrete fixture errors. */


exception CallbackError {
  init() {}
  const method code() i32 {
    return 1;
  }
  const method message() static_ptr<u8> {
    return "callback failed";
  }
}

function fail(x: i32) i32 throws {
  throw CallbackError();
}

function main() i32 {
  var callback: function (i32) i32 throws = fail;
  try { var value = callback(1);
return value; } catch (error: CallbackError) { return 42; }
}
)");
  EXPECT_EQ(value, 42);
}

TEST(Functions, throwing_pointer_does_not_narrow) {
  EXPECT_THROW(executeString(R"(

    exception CallbackError {
        init() {}
        const method code() i32 { return 1; }
        const method message() static_ptr<u8> { return "callback failed"; }
    }
    function fail(x: i32) i32 throws { throw CallbackError(); }
    function main() i32 {
        var callback: function (i32) i32 = fail;
        return callback(1);
    }
  )"),
               SunError);
}

TEST(Functions, indirect_throwing_call_requires_error_handling) {
  EXPECT_THROW(executeString(R"(

    exception CallbackError {
        init() {}
        const method code() i32 { return 1; }
        const method message() static_ptr<u8> { return "callback failed"; }
    }
    function fail(x: i32) i32 throws { throw CallbackError(); }
    function main() i32 {
        var callback: function (i32) i32 throws = fail;
        return callback(1);
    }
  )"),
               SunError);
}

TEST(Functions, legacy_pointer_annotation_has_a_migration_diagnostic) {
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      executeString(R"(
    function main() i32 {
        var callback: _(i32) -> i32;
        return 0;
    }
  )"),
      "function pointer types use 'function (i32) i32'");
}

TEST(Functions, nested_function_declarations_are_rejected) {
  EXPECT_SUN_ERROR_WITH_MESSAGE(executeString(R"(
    function main() i32 {
        function helper() i32 { return 42; }
        return helper();
    }
  )"),
                                "only allowed at module scope");

  EXPECT_SUN_ERROR_WITH_MESSAGE(executeString(R"(
    function main() i32 {
        if (true) {
            declare function helper<T>(x: T) i32;
        }
        return 0;
    }
  )"),
                                "only allowed at module scope");

  EXPECT_SUN_ERROR_WITH_MESSAGE(executeString(R"(
    class Holder {
        init() { extern function helper(x: i32) i32; }
        method run() i32 { return 0; }
    }
    function main() i32 { return 0; }
  )"),
                                "only allowed at module scope");

  EXPECT_SUN_ERROR_WITH_MESSAGE(executeString(R"(
    class Holder {
        init() {}
        method run() i32 {
            function helper() i32 { return 42; }
            return helper();
        }
    }
    function main() i32 { return 0; }
  )"),
                                "only allowed at module scope");

  EXPECT_SUN_ERROR_WITH_MESSAGE(executeString(R"(
    function main() i32 {
        var callback = () => i32 {
            function helper() i32 { return 42; }
            return helper();
        };
        return callback();
    }
  )"),
                                "only allowed at module scope");
}

TEST(Functions, callable_variable_shadows_direct_function_target) {
  EXPECT_EQ(executeString(R"(
    function target(x: i32) i32 { return 0; }
    function replacement(x: i32) i32 { return x + 2; }
    function main() i32 {
      var target: function (i32) i32 = replacement;
      return target(40);
    }
  )"),
            42);
}

/** Constructor arguments accept widening from a stored infallible pointer. */
TEST(Functions, nonthrowing_pointer_widens_in_constructor) {
  EXPECT_EQ(executeString(R"(


/** Represents a fixture failure without a standard-library dependency. */
exception Error {
  /** Creates the fixture failure. */
  init() {}
  /** Returns its numeric code. */
  const method code() i32 {
    return 1;
  }
  /** Returns a static description. */
  const method message() static_ptr<u8> {
    return "failure";
  }
}
/** Owns successes and concrete fixture errors. */


/** Doubles its input without failure. */
function double(x: i32) i32 throws {
  return x * 2;
}
/** Stores a callback that may fail. */
class Handler {
  var callback: function (i32) i32 throws;
  /** Stores the callback. */
  init(callback: function (i32) i32 throws) {
    this.callback = callback;
  }
  /** Invokes the stored callback. */
  method call(x: i32) i32 throws {
    return  this.callback(x);
  }
}
/** Widens a stored pointer and handles the resulting error contract. */
function main() i32 {
  var callback: function (i32) i32 throws = double;
  var handler = Handler(callback);
  try { var value = handler.call(21);
return value; } catch (error: Error) { return 0; }
}
)"),
            42);
}
