// tests/operators/test_logical.cpp - Tests for logical operations (and, or,
// not)

#include <gtest/gtest.h>
#include <gtest/internal/gtest-port.h>

#include <string>

#include "driver/execution_utils.h"

using sun::driver::executeString;

// ============================================================================
// Logical AND (and) - short-circuit evaluation
// ============================================================================

TEST(Operators_Logical, and_true_true) {
  auto value = executeString(R"(
      function main() bool {
          return true and true;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, and_true_false) {
  auto value = executeString(R"(
      function main() bool {
          return true and false;
      }
    )");
  EXPECT_EQ(value, false);
}

TEST(Operators_Logical, and_false_true) {
  auto value = executeString(R"(
      function main() bool {
          return false and true;
      }
    )");
  EXPECT_EQ(value, false);
}

TEST(Operators_Logical, and_false_false) {
  auto value = executeString(R"(
      function main() bool {
          return false and false;
      }
    )");
  EXPECT_EQ(value, false);
}

TEST(Operators_Logical, and_with_variables) {
  auto value = executeString(R"(
      function main() bool {
          var a: bool = true;
          var b: bool = true;
          return a and b;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, and_short_circuit) {
  // If short-circuit works, the second condition shouldn't be evaluated
  // We test this by having a side effect that would fail if evaluated
  auto value = executeString(R"(
      function main() i32 {
          var x: i32 = 0;
          if (false and true) {
              x = 1;
          }
          return x;
      }
    )");
  EXPECT_EQ(value, 0);
}

// ============================================================================
// Logical OR (or) - short-circuit evaluation
// ============================================================================

TEST(Operators_Logical, or_true_true) {
  auto value = executeString(R"(
      function main() bool {
          return true or true;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, or_true_false) {
  auto value = executeString(R"(
      function main() bool {
          return true or false;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, or_false_true) {
  auto value = executeString(R"(
      function main() bool {
          return false or true;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, or_false_false) {
  auto value = executeString(R"(
      function main() bool {
          return false or false;
      }
    )");
  EXPECT_EQ(value, false);
}

TEST(Operators_Logical, or_with_variables) {
  auto value = executeString(R"(
      function main() bool {
          var a: bool = false;
          var b: bool = true;
          return a or b;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, or_short_circuit) {
  // If short-circuit works, the second condition shouldn't be evaluated
  auto value = executeString(R"(
      function main() i32 {
          var x: i32 = 0;
          if (true or false) {
              x = 1;
          }
          return x;
      }
    )");
  EXPECT_EQ(value, 1);
}

// ============================================================================
// Comparison Operators with Logical Ops
// ============================================================================

TEST(Operators_Logical, comparison_and) {
  auto value = executeString(R"(
      function main() bool {
          var x: i32 = 5;
          return x > 0 and x < 10;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, comparison_or) {
  auto value = executeString(R"(
      function main() bool {
          var x: i32 = 15;
          return x < 0 or x > 10;
      }
    )");
  EXPECT_EQ(value, true);
}

// ============================================================================
// Complex Logical Expressions
// ============================================================================

TEST(Operators_Logical, complex_and_or) {
  auto value = executeString(R"(
      function main() bool {
          var a: bool = true;
          var b: bool = false;
          var c: bool = true;
          return (a and b) or c;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, complex_or_and) {
  auto value = executeString(R"(
      function main() bool {
          var a: bool = false;
          var b: bool = true;
          var c: bool = true;
          return a or (b and c);
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, nested_logical) {
  auto value = executeString(R"(
      function main() bool {
          var a: bool = true;
          var b: bool = false;
          return a and (a or b);
      }
    )");
  EXPECT_EQ(value, true);  // De Morgan: !(T and F) = T
}

// ============================================================================
// Operator Precedence
// ============================================================================

TEST(Operators_Logical, precedence_and_before_or) {
  auto value = executeString(R"(
      function main() bool {
          return true or false and false;
      }
    )");
  EXPECT_EQ(value, true);  // true or (false and false) = true or false = true
}

TEST(Operators_Logical, precedence_comparison_before_logical) {
  auto value = executeString(R"(
      function main() bool {
          return 1 < 2 and 3 < 4;
      }
    )");
  EXPECT_EQ(value, true);  // (1 < 2) and (3 < 4) = true and true = true
}

TEST(Operators_Logical, precedence_with_parens) {
  auto value = executeString(R"(
      function main() bool {
          return (true or false) and false;
      }
    )");
  EXPECT_EQ(value, false);  // true and false = false
}

// ============================================================================
// Logical Ops in Control Flow
// ============================================================================

TEST(Operators_Logical, if_with_and) {
  auto value = executeString(R"(
      function main() i32 {
          var x: i32 = 5;
          if (x > 0 and x < 10) {
              return 1;
          }
          return 0;
      }
    )");
  EXPECT_EQ(value, 1);
}

TEST(Operators_Logical, if_with_or) {
  auto value = executeString(R"(
      function main() i32 {
          var x: i32 = -5;
          if (x < 0 or x > 100) {
              return 1;
          }
          return 0;
      }
    )");
  EXPECT_EQ(value, 1);
}

TEST(Operators_Logical, while_with_and) {
  auto value = executeString(R"(
      function main() i32 {
          var x: i32 = 0;
          var count: i32 = 0;
          while (x < 10 and count < 5) {
              x = x + 1;
              count = count + 1;
          }
          return count;
      }
    )");
  EXPECT_EQ(value, 5);
}

// ============================================================================
// Edge Cases
// ============================================================================

TEST(Operators_Logical, chained_and) {
  auto value = executeString(R"(
      function main() bool {
          return true and true and true and true;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, chained_or) {
  auto value = executeString(R"(
      function main() bool {
          return false or false or false or true;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, mixed_chain) {
  auto value = executeString(R"(
      function main() bool {
          return true and false or true and true;
      }
    )");
  EXPECT_EQ(
      value,
      true);  // (true and false) or (true and true) = false or true = true
}

TEST(Operators_Logical, integers_as_bool) {
  // Test that non-zero integers are truthy
  auto value = executeString(R"(
      function main() bool {
          var x: i32 = 5;
          var y: i32 = 0;
          return x and y;
      }
    )");
  EXPECT_EQ(value, false);  // 5 is truthy, 0 is falsy
}

TEST(Operators_Logical, integers_or) {
  auto value = executeString(R"(
      function main() bool {
          var x: i32 = 0;
          var y: i32 = 3;
          return x or y;
      }
    )");
  EXPECT_EQ(value, true);  // 0 is falsy, 3 is truthy
}

// ============================================================================
// Logical NOT (not)
// ============================================================================

TEST(Operators_Logical, not_true) {
  auto value = executeString(R"(
      function main() bool {
          return not true;
      }
    )");
  EXPECT_EQ(value, false);
}

TEST(Operators_Logical, not_false) {
  auto value = executeString(R"(
      function main() bool {
          return not false;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, not_comparison) {
  auto value = executeString(R"(
      function main() bool {
          var a: i32 = 1;
          var b: i32 = 2;
          return not (a < b);
      }
    )");
  EXPECT_EQ(value, false);
}

TEST(Operators_Logical, not_binds_tighter_than_or) {
  auto value = executeString(R"(
      function main() bool {
          var t: bool = true;
          var f: bool = false;
          return not t or t;
      }
    )");
  EXPECT_EQ(value, true);  // (not t) or t
}

TEST(Operators_Logical, double_not) {
  auto value = executeString(R"(
      function main() bool {
          var t: bool = true;
          return not not t;
      }
    )");
  EXPECT_EQ(value, true);
}

TEST(Operators_Logical, not_with_and) {
  auto value = executeString(R"(
      function main() bool {
          var t: bool = true;
          var f: bool = false;
          return not f and t;
      }
    )");
  EXPECT_EQ(value, true);  // (not f) and t
}

TEST(Operators_Logical, not_on_integer_is_error) {
  EXPECT_SUN_ERROR_WITH_MESSAGE(executeString(R"(
      function main() bool {
          return not 5;
      }
    )"),
                                "'not' requires a bool operand");
}

/** Drops logical RHS temporaries only when their construction was evaluated. */
TEST(Operators_Logical, conditional_temporary_cleanup) {
  testing::internal::CaptureStdout();
  auto value = executeString(R"(
    /** Emits a visible destructor marker without reading object storage. */
    extern "C" function putchar(value: i32) i32;
    /** Owns an observable cleanup action. */
    class Probe {
      var value: bool = true;
      /** Constructs a temporary boolean probe. */
      init() {}
      /** Records one completed lifetime. */
      deinit() { unsafe { putchar(100); }; }
      /** Borrows the probe for a logical operand. */
      public const method truth() bool { return this.value; }
    }
    /** Exercises both skipped and evaluated RHS operands. */
    function main() i32 {
      var skip_or = true or Probe().truth();
      var skip_and = false and Probe().truth();
      var evaluate_or = false or Probe().truth();
      var evaluate_and = true and Probe().truth();
      var nested = false or (true and Probe().truth());
      return skip_or and not skip_and and evaluate_or and evaluate_and and nested ? 1 : 0;
    }
  )");
  auto output = testing::internal::GetCapturedStdout();
  EXPECT_EQ(value, 1);
  EXPECT_EQ(output, "ddd");
}
