// Tests for block-scope drop correctness: owners (classes with deinit) must
// be dropped at the end of the scope they were declared in — if/else blocks,
// per loop iteration, on break/continue, and on returns that jump out of
// nested scopes.

#include <gtest/gtest.h>

#include <exception>
#include <string>

#include "driver/execution_utils.h"

using sun::driver::executeString;

/** Keeps test fixtures and helpers local to this source file. */
namespace {

// Shared preamble: a global counter and a class whose deinit increments it.
const char* kOwnerPreamble = R"(
    var counter: i32 = 0;

    class Owner {
      init() {}
      deinit() {
        counter = counter + 1;
      }
    }
)";

/** Prepends shared fixture declarations to a test program. */
std::string withPreamble(const std::string& body) {
  return std::string(kOwnerPreamble) + body;
}

}  // namespace

// A void method that falls off its end (no `return;`) still drops its
// locals, exactly as a void function does.
TEST(MemorySafety_Drops_ScopeCleanup, void_method_without_return_drops_locals) {
  auto value = executeString(withPreamble(R"(
    class Worker {
      var runs: i32;
      init() { this.runs = 0; }
      public method work() void {
        var f = Owner();
        this.runs = this.runs + 1;
      }
    }

    function main() i32 {
      var w = Worker();
      w.work();
      w.work();
      return counter * 10 + w.runs;
    }
  )"));
  EXPECT_EQ(value, 22);
}

// The same for an interface's default method body.
TEST(MemorySafety_Drops_ScopeCleanup,
     void_default_method_without_return_drops_locals) {
  auto value = executeString(withPreamble(R"(
    interface IWorker {
      method work() void {
        var f = Owner();
      }
    }
    class Worker implements IWorker {
      init() {}
    }

    function main() i32 {
      var w = Worker();
      w.work();
      w.work();
      return counter;
    }
  )"));
  EXPECT_EQ(value, 2);
}

TEST(MemorySafety_Drops_ScopeCleanup, if_block_owner_dropped_at_block_exit) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      if (true) {
        var f = Owner();
      }
      return counter;
    }

    function main() i32 {
      return helper();
    }
  )"));
  // Dropped when the if-block ends, before helper returns
  EXPECT_EQ(value, 1);
}

TEST(MemorySafety_Drops_ScopeCleanup, else_block_owner_dropped_at_block_exit) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      if (false) {
        var f = Owner();
      } else {
        var g = Owner();
        var h = Owner();
      }
      return counter;
    }

    function main() i32 {
      return helper();
    }
  )"));
  EXPECT_EQ(value, 2);
}

TEST(MemorySafety_Drops_ScopeCleanup, while_body_owner_dropped_per_iteration) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      var i: i32 = 0;
      while (i < 3) {
        var f = Owner();
        i = i + 1;
      }
      return counter;
    }

    function main() i32 {
      return helper();
    }
  )"));
  // One drop per iteration, not one at loop end
  EXPECT_EQ(value, 3);
}

TEST(MemorySafety_Drops_ScopeCleanup, for_body_owner_dropped_per_iteration) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      for (var i: i32 = 0; i < 4; i = i + 1) {
        var f = Owner();
      }
      return counter;
    }

    function main() i32 {
      return helper();
    }
  )"));
  EXPECT_EQ(value, 4);
}

TEST(MemorySafety_Drops_ScopeCleanup, break_drops_body_owner) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      while (true) {
        var f = Owner();
        break;
      }
      return counter;
    }

    function main() i32 {
      return helper();
    }
  )"));
  EXPECT_EQ(value, 1);
}

TEST(MemorySafety_Drops_ScopeCleanup,
     break_from_nested_if_drops_all_jumped_scopes) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      while (true) {
        var b = Owner();
        if (true) {
          var c = Owner();
          break;
        }
      }
      return counter;
    }

    function main() i32 {
      return helper();
    }
  )"));
  // break jumps out of the if scope and the loop body scope: both drop
  EXPECT_EQ(value, 2);
}

TEST(MemorySafety_Drops_ScopeCleanup,
     continue_drops_body_owner_each_iteration) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      for (var i: i32 = 0; i < 3; i = i + 1) {
        var f = Owner();
        continue;
      }
      return counter;
    }

    function main() i32 {
      return helper();
    }
  )"));
  EXPECT_EQ(value, 3);
}

TEST(MemorySafety_Drops_ScopeCleanup,
     return_from_nested_block_drops_outer_scopes) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      var outer = Owner();
      if (true) {
        var inner = Owner();
        return 0;
      }
      return 1;
    }

    function main() i32 {
      helper();
      return counter;
    }
  )"));
  // Return inside the if must drop both the if-scope owner and the
  // function-scope owner
  EXPECT_EQ(value, 2);
}

TEST(MemorySafety_Drops_ScopeCleanup, return_from_loop_drops_all_live_scopes) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      var a = Owner();
      for (var i: i32 = 0; i < 5; i = i + 1) {
        var b = Owner();
        if (i == 2) {
          var c = Owner();
          return 0;
        }
      }
      return 1;
    }

    function main() i32 {
      helper();
      return counter;
    }
  )"));
  // Iterations 0 and 1 drop b at the back-edge (2 drops); at i == 2 the
  // return drops c, b, and a (3 drops)
  EXPECT_EQ(value, 5);
}

TEST(MemorySafety_Drops_ScopeCleanup, explicit_deinit_in_block_no_double_drop) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      if (true) {
        var f = Owner();
        f.deinit();
      }
      return counter;
    }

    function main() i32 {
      return helper();
    }
  )"));
  EXPECT_EQ(value, 1);
}

TEST(MemorySafety_Drops_ScopeCleanup,
     loop_scoped_init_var_dropped_once_after_loop) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      var before: i32 = 0;
      for (var i: i32 = 0; i < 3; i = i + 1) {
        before = counter;
      }
      return before;
    }

    function main() i32 {
      helper();
      return counter;
    }
  )"));
  // No owners in this loop at all; sanity-check counter stays 0
  EXPECT_EQ(value, 0);
}

// -------------------------------------------------------------------
// A call result nobody takes
// -------------------------------------------------------------------
// A function returning a class by value hands the caller something the
// caller owns. `var x = f();` adopts it, and passing it straight on moves
// it, but a result that is simply discarded used to be materialized into an
// untracked slot and never dropped.

TEST(MemorySafety_Drops_ScopeCleanup, discarded_call_result_is_dropped) {
  auto value = executeString(withPreamble(R"(
    function make() Owner { return Owner(); }

    function helper() i32 {
      if (true) {
        make();
        make();
      }
      return counter;
    }

    function main() i32 { return helper(); }
  )"));
  EXPECT_EQ(value, 2);
}

// The taken and the discarded result must each be dropped exactly once —
// tracking the temporary must not double up with the variable that adopts it.
TEST(MemorySafety_Drops_ScopeCleanup, taken_and_discarded_results_drop_once) {
  auto value = executeString(withPreamble(R"(
    function make() Owner { return Owner(); }

    function helper() i32 {
      if (true) {
        var a = make();
        make();
      }
      return counter;
    }

    function main() i32 { return helper(); }
  )"));
  EXPECT_EQ(value, 2);
}

// A discarded method result is dropped the same way a free function's is.
TEST(MemorySafety_Drops_ScopeCleanup, discarded_method_result_is_dropped) {
  auto value = executeString(withPreamble(R"(
    class Factory {
      init() {}
      method make() Owner { return Owner(); }
    }

    function helper() i32 {
      var f = Factory();
      if (true) {
        f.make();
      }
      return counter;
    }

    function main() i32 { return helper(); }
  )"));
  EXPECT_EQ(value, 1);
}

// -------------------------------------------------------------------
// By-value compound parameters
// -------------------------------------------------------------------
// Passing a class by value moves it, so the callee owns it from then on and
// is what drops it. A parameter the body passes on is marked moved and
// dropped wherever it landed instead.

TEST(MemorySafety_Drops_ScopeCleanup, by_value_param_is_dropped_by_the_callee) {
  auto value = executeString(withPreamble(R"(
    function ignore(o: Owner) void { }

    function helper() i32 {
      if (true) {
        ignore(Owner());
      }
      return counter;
    }

    function main() i32 { return helper(); }
  )"));
  EXPECT_EQ(value, 1);
}

// The parameter is read but not moved on, so the callee still drops it.
TEST(MemorySafety_Drops_ScopeCleanup, read_only_param_is_still_dropped) {
  auto value = executeString(withPreamble(R"(
    class Boxed {
      public var n: i32;
      init(n: i32) { this.n = n; }
      deinit() { counter = counter + 1; }
    }
    function read(b: Boxed) i32 { return b.n; }

    function helper() i32 {
      if (true) {
        var n = read(Boxed(7));
      }
      return counter;
    }

    function main() i32 { return helper(); }
  )"));
  EXPECT_EQ(value, 1);
}

// Handed straight on: dropped once, at the end of the chain.
TEST(MemorySafety_Drops_ScopeCleanup, param_passed_on_is_dropped_once) {
  auto value = executeString(withPreamble(R"(
    function ignore(o: Owner) void { }
    function relay(o: Owner) void { ignore(o); }
    function relay2(o: Owner) void { relay(o); }

    function helper() i32 {
      if (true) {
        relay2(Owner());
      }
      return counter;
    }

    function main() i32 { return helper(); }
  )"));
  EXPECT_EQ(value, 1);
}

// Returned rather than dropped: the caller takes it over.
TEST(MemorySafety_Drops_ScopeCleanup, param_returned_is_dropped_by_the_caller) {
  auto value = executeString(withPreamble(R"(
    function give_back(o: Owner) Owner { return o; }

    function helper() i32 {
      var seen: i32 = 0;
      if (true) {
        var back = give_back(Owner());
        seen = counter;   // nothing dropped yet
      }
      return seen * 10 + counter;
    }

    function main() i32 { return helper(); }
  )"));
  EXPECT_EQ(value, 1);  // 0 while the caller holds it, 1 once it goes
}

// Stored into a field: the object owns it, and drops it when the object goes.
// Tagged rather than Owner because assigning a class-typed field drops what
// the field held first, and a fresh object's field is zeroed — so this needs
// the usual discipline of a deinit that is a no-op on the all-zero state.
TEST(MemorySafety_Drops_ScopeCleanup, param_stored_in_a_field_is_dropped_once) {
  auto value = executeString(withPreamble(R"(
    class Tagged {
      public var id: i32;
      init(id: i32) { this.id = id; }
      deinit() {
        if (this.id != 0) { counter = counter + 1; this.id = 0; }
      }
    }
    class Holder {
      public var t: Tagged;
      init(t: Tagged) { this.t = t; }
    }

    function helper() i32 {
      if (true) {
        var h = Holder(Tagged(7));
      }
      return counter;
    }

    function main() i32 { return helper(); }
  )"));
  EXPECT_EQ(value, 1);
}

// A borrow is not an owner: only the caller's own value is dropped.
TEST(MemorySafety_Drops_ScopeCleanup, ref_param_is_not_dropped_by_the_callee) {
  auto value = executeString(withPreamble(R"(
    function borrow(o: ref Owner) void { }
    function look(o: const ref Owner) void { }

    function helper() i32 {
      if (true) {
        var a = Owner();
        borrow(a);
        look(a);
      }
      return counter;
    }

    function main() i32 { return helper(); }
  )"));
  EXPECT_EQ(value, 1);
}

// A lambda parameter is owned the same way a function's is.
TEST(MemorySafety_Drops_ScopeCleanup, by_value_lambda_param_is_dropped) {
  auto value = executeString(withPreamble(R"(
    function helper() i32 {
      var take = (o: Owner) => i32 { return 0; };
      if (true) {
        var n = take(Owner());
      }
      return counter;
    }

    function main() i32 { return helper(); }
  )"));
  EXPECT_EQ(value, 1);
}

// A method's by-value parameter, and its receiver, which is a borrow.
TEST(MemorySafety_Drops_ScopeCleanup, by_value_method_param_is_dropped) {
  auto value = executeString(withPreamble(R"(
    class Sink {
      init() {}
      public method take(o: Owner) i32 { return 0; }
    }

    function helper() i32 {
      var s = Sink();
      if (true) {
        var n = s.take(Owner());
      }
      return counter;
    }

    function main() i32 { return helper(); }
  )"));
  EXPECT_EQ(value, 1);
}

// ---------------------------------------------------------------------
// Values moved on only some paths out of a branch (issue #146). The paths
// that did not move it still own it and must drop it there, which is decided
// at run time by a drop flag.
// ---------------------------------------------------------------------

TEST(MemorySafety_Drops_ScopeCleanup,
     conditional_move_drops_on_the_other_path) {
  auto value = executeString(withPreamble(R"(
    function sink(o: Owner) void { }

    function maybe_move(take: bool) void {
      var o = Owner();
      if (take) { sink(o); }
    }

    function main() i32 {
      maybe_move(true);
      var afterTaken = counter;
      maybe_move(false);
      // Either path leaves exactly one owner, so exactly one drop
      return afterTaken * 10 + (counter - afterTaken);
    }
  )"));
  EXPECT_EQ(value, 11);
}

TEST(MemorySafety_Drops_ScopeCleanup, conditional_move_of_by_value_param) {
  auto value = executeString(withPreamble(R"(
    function sink(o: Owner) void { }
    function maybe(o: Owner, take: bool) void { if (take) { sink(o); } }

    function main() i32 {
      maybe(Owner(), false);
      var afterNotTaken = counter;
      maybe(Owner(), true);
      return afterNotTaken * 10 + (counter - afterNotTaken);
    }
  )"));
  EXPECT_EQ(value, 11);
}

TEST(MemorySafety_Drops_ScopeCleanup, move_on_every_path_still_drops_once) {
  auto value = executeString(withPreamble(R"(
    function sink(o: Owner) void { }

    function both(take: bool) void {
      var o = Owner();
      if (take) { sink(o); } else { sink(o); }
    }

    function main() i32 {
      both(true);
      both(false);
      return counter;
    }
  )"));
  EXPECT_EQ(value, 2);
}

TEST(MemorySafety_Drops_ScopeCleanup, conditional_move_in_match_arm) {
  auto value = executeString(withPreamble(R"(
    function sink(o: Owner) void { }

    function pick(which: i32) void {
      var o = Owner();
      match which {
        0 => { sink(o); },
        _ => { }
      };
    }

    function main() i32 {
      pick(0);
      var afterMoved = counter;
      pick(1);
      return afterMoved * 10 + (counter - afterMoved);
    }
  )"));
  EXPECT_EQ(value, 11);
}

// The returning path gave the value away, so only the path that falls past the
// return still owns it.
TEST(MemorySafety_Drops_ScopeCleanup, early_return_past_a_move) {
  auto value = executeString(withPreamble(R"(
    function sink(o: Owner) void { }

    function maybe(take: bool) i32 {
      var o = Owner();
      if (take) { sink(o); return 0; }
      return 0;
    }

    function main() i32 {
      var ignored = maybe(true);
      var afterTaken = counter;
      var ignored2 = maybe(false);
      return afterTaken * 10 + (counter - afterTaken);
    }
  )"));
  EXPECT_EQ(value, 11);
}

// The flag is re-armed where the value is created, so an iteration that does
// not move still drops even after one that did.
TEST(MemorySafety_Drops_ScopeCleanup, conditional_move_inside_a_loop_body) {
  auto value = executeString(withPreamble(R"(
    function sink(o: Owner) void { }

    function helper() i32 {
      var i: i32 = 0;
      while (i < 4) {
        var o = Owner();
        if (i < 2) { sink(o); }
        i = i + 1;
      }
      return counter;
    }

    function main() i32 { return helper(); }
  )"));
  // Four iterations, one owner each: the first two are dropped inside sink,
  // the last two at the back-edge. Four owners, four drops.
  EXPECT_EQ(value, 4);
}

TEST(MemorySafety_Drops_ScopeCleanup, conditional_explicit_deinit) {
  auto value = executeString(withPreamble(R"(
    function maybe(call: bool) void {
      var o = Owner();
      if (call) { o.deinit(); }
    }

    function main() i32 {
      maybe(true);
      var afterCalled = counter;
      maybe(false);
      return afterCalled * 10 + (counter - afterCalled);
    }
  )"));
  EXPECT_EQ(value, 11);
}

TEST(MemorySafety_Drops_ScopeCleanup, bool_leading_return_field_drops_once) {
  auto value = executeString(R"(
    var counter: i32 = 0;
    class R {
      public var ok: bool;
      public var t: i64;
      init() { this.ok = true; this.t = 37; }
      deinit() { counter = counter + 1; }
    }
    class M {
      init() {}
      method make() R { return R(); }
    }
    function read_field() i32 {
      var m = M();
      if (m.make().ok) {
        if (counter != 0) { return 1; }
        return 42;
      }
      return 0;
    }
    function main() i32 {
      var result = read_field();
      if (counter != 1) { return 2; }
      return result;
    }
  )");
  EXPECT_EQ(value, 42);
}

TEST(MemorySafety_Drops_ScopeCleanup, moved_local_can_be_initialized_again) {
  auto value = executeString(withPreamble(R"(
    function run() void {
      var original = Owner();
      var moved = original;
      original = Owner();
    }
    function main() i32 { run(); return counter; }
  )"));
  EXPECT_EQ(value, 2);
}

TEST(MemorySafety_Drops_ScopeCleanup, moved_field_is_not_destroyed_again) {
  auto value = executeString(withPreamble(R"(
    class Pair {
      var first: Owner;
      var second: Owner;
      init() { this.first = Owner(); this.second = Owner(); }
    }
    function run(take: bool) void {
      var pair = Pair();
      if (take) { var moved = pair.first; }
    }
    function main() i32 { run(true); run(false); return counter; }
  )"));
  EXPECT_EQ(value, 4);
}

TEST(MemorySafety_Drops_ScopeCleanup, moved_field_can_be_initialized_again) {
  auto value = executeString(withPreamble(R"(
    class Pair {
      var first: Owner;
      var second: Owner;
      init() { this.first = Owner(); this.second = Owner(); }
    }
    function run(take: bool) void {
      var pair = Pair();
      if (take) { var moved = pair.first; }
      pair.first = Owner();
    }
    function main() i32 { run(true); run(false); return counter; }
  )"));
  EXPECT_EQ(value, 6);
}

TEST(MemorySafety_Drops_ScopeCleanup, returned_field_transfers_ownership) {
  auto value = executeString(withPreamble(R"(
    class Pair {
      var first: Owner;
      var second: Owner;
      init() { this.first = Owner(); this.second = Owner(); }
    }
    function extract() Owner {
      var pair = Pair();
      return pair.first;
    }
    function run() void { var moved = extract(); }
    function main() i32 { run(); return counter; }
  )"));
  EXPECT_EQ(value, 2);
}

TEST(MemorySafety_Drops_ScopeCleanup, conditional_refill_of_moved_local) {
  auto value = executeString(withPreamble(R"(
    function run(refill: bool) void {
      var original = Owner();
      var moved = original;
      if (refill) { original = Owner(); }
    }
    function main() i32 { run(true); run(false); return counter; }
  )"));
  EXPECT_EQ(value, 3);
}

TEST(MemorySafety_Drops_ScopeCleanup,
     field_move_through_reference_is_rejected) {
  EXPECT_THROW(executeString(withPreamble(R"(
    class Holder {
      var value: Owner;
      init() { this.value = Owner(); }
    }
    function extract(holder: ref Holder) Owner { return holder.value; }
    function main() i32 {
      var holder = Holder();
      var moved = extract(holder);
      return 0;
    }
  )")),
               std::exception);
}

TEST(MemorySafety_Drops_ScopeCleanup, reassignment_preserves_moved_value) {
  auto value = executeString(R"(
    class Value {
      var id: i32;
      init(id: i32) { this.id = id; }
      deinit() {}
    }
    function main() i32 {
      var original = Value(7);
      var moved = original;
      original = Value(3);
      return moved.id * 10 + original.id;
    }
  )");
  EXPECT_EQ(value, 73);
}

TEST(MemorySafety_Drops_ScopeCleanup,
     moving_to_inner_scope_drops_at_inner_exit) {
  auto value = executeString(withPreamble(R"(
    function main() i32 {
      var original = Owner();
      if (true) { var moved = original; }
      return counter;
    }
  )"));
  EXPECT_EQ(value, 1);
}

TEST(MemorySafety_Drops_ScopeCleanup, nested_field_move_and_refill) {
  auto value = executeString(withPreamble(R"(
    class Pair {
      var first: Owner;
      var second: Owner;
      init() { this.first = Owner(); this.second = Owner(); }
    }
    class Outer {
      var pair: Pair;
      init() { this.pair = Pair(); }
    }
    function run() void {
      var outer = Outer();
      var moved = outer.pair.first;
      outer.pair.first = Owner();
    }
    function main() i32 { run(); return counter; }
  )"));
  EXPECT_EQ(value, 3);
}

TEST(MemorySafety_Drops_ScopeCleanup,
     moved_array_field_is_not_destroyed_again) {
  auto value = executeString(withPreamble(R"(
    class Holder {
      var values: array<Owner, 2>;
      init() { this.values = [Owner(), Owner()]; }
    }
    function run() void {
      var holder = Holder();
      var moved = holder.values;
    }
    function main() i32 { run(); return counter; }
  )"));
  EXPECT_EQ(value, 2);
}

TEST(MemorySafety_Drops_ScopeCleanup, custom_destructor_prevents_partial_move) {
  EXPECT_THROW(executeString(withPreamble(R"(
    class Holder {
      var value: Owner;
      init() { this.value = Owner(); }
      deinit() { counter = counter + 1; }
    }
    function main() i32 {
      var holder = Holder();
      var moved = holder.value;
      return 0;
    }
  )")),
               std::exception);
}
