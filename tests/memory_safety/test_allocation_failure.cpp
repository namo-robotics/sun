/** Exercises allocation failure without exhausting the host's memory. */
#include <gtest/gtest.h>
#include <stdlib.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <unordered_set>

#include "driver/driver.h"
#include "driver/execution_utils.h"
#include "driver/sun_value.h"

/** Contains native allocation shims private to each test's JIT instance. */
namespace {
/** Tracks only allocations made by the generated program on this thread. */
struct AllocationState {
  std::int64_t remaining = -1;
  std::unordered_set<void*> live;
};

thread_local AllocationState* allocationState = nullptr;

/** Report whether the configured successful allocation budget is exhausted. */
bool failAllocation() {
  if (allocationState->remaining < 0) {
    return false;
  }
  if (allocationState->remaining == 0) {
    return true;
  }
  --allocationState->remaining;
  return false;
}

/** Allocate for generated code, with deterministic failure and leak tracking.
 */
void* checkedMalloc(std::size_t bytes) {
  if (failAllocation()) {
    return nullptr;
  }
  void* pointer = std::malloc(bytes);
  if (pointer) {
    allocationState->live.insert(pointer);
  }
  return pointer;
}

/** Preserve the POSIX failure contract while testing aligned allocation. */
int checkedAlignedMalloc(void** pointer, std::size_t alignment,
                         std::size_t bytes) {
  if (failAllocation()) {
    return ENOMEM;
  }
  int status = posix_memalign(pointer, alignment, bytes);
  if (status == 0) {
    EXPECT_GT(bytes, 0u);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(*pointer) % alignment, 0u);
    allocationState->live.insert(*pointer);
  }
  return status;
}

/** Release generated allocations and record that their owners cleaned up. */
void checkedFree(void* pointer) {
  if (pointer) {
    EXPECT_EQ(allocationState->live.erase(pointer), 1u);
  }
  std::free(pointer);
}

/** Allow Sun test code to select the allocation that will fail. */
void failAfter(std::int64_t remaining) {
  allocationState->remaining = remaining;
}

/** Restore native test state even when compilation or execution throws. */
struct AllocationScope {
  AllocationState state;

  /** Start an isolated allocation accounting scope. */
  AllocationScope() { allocationState = &state; }

  /** Detect leaked generated allocations and restore the host environment. */
  ~AllocationScope() {
    EXPECT_TRUE(state.live.empty());
    for (void* pointer : state.live) {
      std::free(pointer);
    }
    allocationState = nullptr;
  }
};

/** Execute a program with allocator shims bound only in its own JIT instance.
 */
sun::driver::SunValue executeWithAllocationFailures(const std::string& source) {
  sun::driver::initTestEnvironment();
  AllocationScope scope;
  auto driver = sun::driver::Driver::createForJIT();
  driver->setMoonImports(sun::driver::getStdlibMoonImports());
  driver->defineJITSymbol("malloc", reinterpret_cast<void*>(&checkedMalloc));
  driver->defineJITSymbol("posix_memalign",
                          reinterpret_cast<void*>(&checkedAlignedMalloc));
  driver->defineJITSymbol("free", reinterpret_cast<void*>(&checkedFree));
  driver->defineJITSymbol("allocation_fail_after",
                          reinterpret_cast<void*>(&failAfter));
  return driver->executeString(R"(
    using std;
    /** Configure failures in this test's native allocation shim. */
    extern function allocation_fail_after(count: i64) void;
  )" + source);
}
}  // namespace

/** Raw allocation reports a null native result as AllocationError. */
TEST(MemorySafety_AllocationFailure, raw_allocation_reports_failure) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Request storage after exhausting the test allocation budget. */
    function main() i32 {
      unsafe { allocation_fail_after(0); };
      try { std.mem.global_allocator.alloc_raw(64, 1);
return -1; } catch (error: AllocationError) { return _convert<i32>(error.requested_size()); } catch { return -1; }
    }
  )"),
            64);
}

/** Invalid sizes and typed multiplication overflow do not reach native
 * allocation. */
TEST(MemorySafety_AllocationFailure, invalid_sizes_are_rejected) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Check distinct invalid-argument and overflow outcomes. */
    function main() i32 {
      unsafe { allocation_fail_after(0); };
      var negative: i32 = 0;
      try { std.mem.global_allocator.alloc_raw(-1, 1); } catch (error: InvalidArgumentError) { negative = 1; }
      var overflow: i32 = 0;
      try { std.mem.alloc<i64>(std.mem.global_allocator, std.I64_MAX); } catch (error: OverflowError) { overflow = 2; }
      return negative + overflow;
    }
  )"),
            3);
}

/** A zero-size allocation succeeds with normal ownership and deallocation. */
TEST(MemorySafety_AllocationFailure, zero_size_has_freeable_storage) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Allocate and release zero logical bytes through the global allocator. */
    function main() i32 {
      try { var pointer = std.mem.global_allocator.alloc_raw(0, 1);
var valid = pointer != null;
          std.mem.global_allocator.dealloc_raw(pointer, 0, 1);return valid ? 1 : 0; } catch { return 0; }
    }
  )"),
            1);
}

/** Failed storage allocation must not invoke the requested constructor. */
TEST(MemorySafety_AllocationFailure, allocation_failure_skips_constructor) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    var constructions: i32 = 0;
    /** Records construction without allocating. */
    class Value {
      /** Record that initialized storage was available. */
      init() { constructions = constructions + 1; }
    }
    /** Verify failure happens before initialization. */
    function main() i32 {
      unsafe { allocation_fail_after(0); };
      var failed: i32 = 0;
      try { std.mem.create<Value>(std.mem.global_allocator); } catch (error: AllocationError) { failed = 1; }
      return failed - constructions;
    }
  )"),
            1);
}

/** Vector growth failure preserves all existing initialized values. */
TEST(MemorySafety_AllocationFailure, vector_growth_preserves_contents) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Fill a vector, then fail its next growth. */
    function check() i32 throws {
      var values =  Vec<i32>(std.mem.global_allocator, 1);
       values.push(42);
      unsafe { allocation_fail_after(0); };
      var failed: i32 = 0;
      try { values.push(99); } catch (error: AllocationError) { failed = 1; }
      return _convert<i32>(failed == 1 and values.size() == 1 and values.capacity() == 1 and values[0] == 42 ? 1 : 0);
    }
    /** Translate the checked scenario into a test exit value. */
    function main() i32 { try { var value = check();
return value; } catch { return -1; } }
  )"),
            1);
}

/** Over-aligned requests propagate native allocation failure too. */
TEST(MemorySafety_AllocationFailure, aligned_allocation_reports_failure) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Forces the allocator to use its aligned allocation path. */
    class Aligned {
      alignment: 256
      var value: i64 = 0;
    }
    /** Fail aligned storage allocation deterministically. */
    function main() i32 {
      unsafe { allocation_fail_after(0); };
      try { std.mem.alloc<Aligned>(std.mem.global_allocator, 1);
return 0; } catch (ignored_error: AllocationError) { return 1; } catch { return 0; }
    }
  )"),
            1);
}

/** Failed constructors drop initialized fields once and release raw storage. */
TEST(MemorySafety_AllocationFailure, failed_constructor_releases_storage) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    var field_drops: i32 = 0;
    var object_drops: i32 = 0;
    /** Records destruction of an initialized field. */
    class Field {
      /** Count the field's cleanup. */
      deinit() { field_drops += 1; }
    }
    /** Fails after initializing one field. */
    class Value {
      var field: Field;
      /** Initialize a field, then report a supported constructor error. */
      init()  throws {
        this.field = Field();
        throw IndexOutOfBoundsError(7);
      }
      /** Count only fully initialized object destruction. */
      deinit() { object_drops += 1; }
    }
    /** Observe the propagated error and partial-object cleanup. */
    function main() i32 {
      var failed: i32 = 0;
      try { std.mem.create_unique<Value>(std.mem.global_allocator); } catch (error: IndexOutOfBoundsError) { failed = 1; }
      return failed == 1 and field_drops == 1 and object_drops == 0 ? 1 : 0;
    }
  )"),
            1);
}

/** A later map storage failure must leave the original table intact. */
TEST(MemorySafety_AllocationFailure, map_growth_preserves_contents) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Fail the second replacement allocation during rehashing. */
    function check() i32 throws {
      var values =  Map<i64, i32>(std.mem.global_allocator, 2);
       values.insert(1, 42);
      unsafe { allocation_fail_after(1); };
      var failed: i32 = 0;
      try { values.insert(2, 99); } catch (error: AllocationError) { failed = 1; }
      var value =  values.get(1);
      return _convert<i32>(failed == 1 and values.size() == 1 and values.capacity() == 2 and value == 42 ? 1 : 0);
    }
    /** Translate the checked scenario into a test exit value. */
    function main() i32 { try { var value = check();
return value; } catch { return -1; } }
  )"),
            1);
}

/** Interpolation returns an error and releases its partial string. */
TEST(MemorySafety_AllocationFailure, interpolation_propagates_failure) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Deny the allocation needed by a long interpolation. */
    function main() i32 {
      unsafe { allocation_fail_after(0); };
      try { `this string is longer than inline storage: ${42}`;
return 0; } catch (ignored_error: AllocationError) { return 1; } catch { return 0; }
    }
  )"),
            1);
}

/** Building an allocation error does not itself need memory. */
TEST(MemorySafety_AllocationFailure, diagnostic_allocation_is_fallible) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Handle a message-copy failure independently from creating the error. */
    function main() i32 {
      unsafe { allocation_fail_after(0); };
      var error = AllocationError(42);
      try { error.message();
return 0; } catch (ignored_error: AllocationError) { return 1; } catch { return 0; }
    }
  )"),
            1);
}

/** Every thread allocation failure cleans up arguments already moved into
 * spawn. */
TEST(MemorySafety_AllocationFailure, thread_setup_releases_partial_storage) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    var drops: i32 = 0;
    /** Carries one owned argument into thread creation. */
    class Owner {
      var value: i32 = 42;
      /** Count destruction whether the worker starts or setup fails. */
      deinit() { drops += 1; }
    }
    /** Would consume the argument if thread creation succeeded. */
    function work(value: Owner) i32 { return value.value; }
    /** Fail the argument, context, and result allocations in turn. */
    function main() i32 {
      var failures: i32 = 0;
      for (var budget: i64 = 0; budget < 3; budget += 1) {
        unsafe { allocation_fail_after(budget); };
        try { std.thread.spawn(work, Owner());
 } catch (ignored_error: AllocationError) {  failures += 1;  } catch {  }
      }
      return failures == 3 and drops == 3 ? 1 : 0;
    }
  )"),
            1);
}

/** Global allocation remains explicit and callable through an immutable module
 * borrow. */
TEST(MemorySafety_AllocationFailure, global_allocator_across_modules) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Provides allocation operations across a module boundary. */
    module client {
      /** Allocate typed storage through a const allocator reference. */
      public function allocate(allocator: const ref std.mem.HeapAllocator) i32 throws {
        var pointer =  std.mem.alloc<i32>(allocator, 1);
        unsafe { _store<i32>(pointer, 0, 42); };
        var value = unsafe { _load<i32>(pointer, 0); };
        std.mem.dealloc<i32>(allocator, pointer, 1);
        var values =  Vec<i32>(allocator, 1);
         values.push(value);
        return values.size() == 1 ? value : 0;
      }
    }
    /** Pass the immutable standard allocator into another module. */
    function main() i32 {
      try { var value = client.allocate(std.mem.global_allocator);
return value; } catch { return -1; }
    }
  )"),
            42);
}

/** Constructor errors must fit the factory result instead of being silently
 * lost. */
TEST(MemorySafety_AllocationFailure,
     custom_constructor_exception_releases_storage) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Carries a constructor-specific code outside standard error categories. */
    exception CustomError { public var code: i32 = 100; }
    /** Always fails after raw storage has been allocated. */
    class Object {
      /** Reports the custom failure. */
      init() throws { throw CustomError(); }
    }
    /** Checks propagation while the native fixture checks for leaked storage. */
    function main() i32 {
      try { std.mem.create<Object>(std.mem.global_allocator); }
      catch (error: CustomError) { return error.code; }
      return -1;
    }
  )"),
            100);
}

/** Error reporting uses fixed text when allocating a diagnostic also fails. */
TEST(MemorySafety_AllocationFailure, diagnostic_reporting_uses_fixed_fallback) {
  const auto status = executeWithAllocationFailures(R"(
    /** Raises a diagnostic that needs allocated storage when copied to String. */
    function fail_test() void throws {
      throw std.test.AssertionError("this diagnostic exceeds inline String storage and needs an allocation to copy");
    }
    /** Reports a failed diagnostic without trying to allocate another message. */
    function main() i32 {
      unsafe { allocation_fail_after(0); };
      var result = std.test.run_one("allocation", fail_test);
      if (result.passed) { return 0; }
      return match result.message {
        Option.Some(_) => 0,
        Option.None => 1
      };
    }
  )");
  EXPECT_EQ(status, 1);
}

/** Zero logical elements retain alignment and ordinary deallocation semantics.
 */
TEST(MemorySafety_AllocationFailure, zero_size_aligned_storage) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Requires the native aligned allocation path. */
    class Aligned { alignment: 256 var value: i64 = 0; }
    /** Release aligned storage without constructing an element. */
    function main() i32 {
      try { var pointer = std.mem.alloc<Aligned>(std.mem.global_allocator, 0);
var valid = pointer != null;
          std.mem.dealloc<Aligned>(std.mem.global_allocator, pointer, 0);return valid ? 1 : 0; } catch { return 0; }
    }
  )"),
            1);
}

/** Typed negative counts fail before any native allocation is attempted. */
TEST(MemorySafety_AllocationFailure, negative_typed_count) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Distinguish invalid input from an exhausted allocation budget. */
    function main() i32 {
      unsafe { allocation_fail_after(0); };
      try { std.mem.alloc<i64>(std.mem.global_allocator, -1);
return 0; } catch (ignored_error: InvalidArgumentError) { return 1; } catch { return 0; }
    }
  )"),
            1);
}

/** A later interpolation allocation failure drops previously allocated text. */
TEST(MemorySafety_AllocationFailure, interpolation_releases_partial_string) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Permit the first expansion and fail the next expansion. */
    function check() i32 throws {
      var part =  String(std.mem.global_allocator, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdefgh");
      unsafe { allocation_fail_after(1); };
      try { `${part}${part}`;
return 0; } catch (ignored_error: AllocationError) { return 1; } catch { return 0; }
    }
    /** Return the checked scenario's result to the harness. */
    function main() i32 {
      try { var value = check();
return value; } catch { return -1; }
    }
  )"),
            1);
}

/** Copying a bounded diagnostic and throwing it still works with allocation
 * disabled. */
TEST(MemorySafety_AllocationFailure,
     bounded_diagnostic_throw_does_not_allocate) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Throws inline text after exhausting all generated-code allocation. */
    function main() i32 {
      unsafe { allocation_fail_after(0); };
      try {
        throw Error(42, "this diagnostic is copied into the bounded exception payload without allocating");
      } catch (error: Error) { return error.code(); }
    }
  )"),
            42);
}

/** An allocation failure destroys a consumed interface argument exactly once.
 */
TEST(MemorySafety_AllocationFailure, interface_allocation_consumes_argument) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    var drops: i32 = 0;
    /** Defines the erased contract. */ interface Value {}
    /** Records destruction of a moved argument. */ class Item implements Value {
      /** Initializes the argument. */ init() {}
      /** Records destruction. */ deinit() { drops += 1; }
    }
    /** Exhausts allocation after constructing the argument. */
    function main() i32 {
      var item = Item();
      unsafe { allocation_fail_after(0); };
      try { var owner = std.mem.create_interface<Value>(std.mem.global_allocator, item); }
      catch (error: AllocationError) { return drops; }
      return 0;
    }
  )"),
            1);
}

/** Moving and borrowing owners do not allocate new concrete objects. */
TEST(MemorySafety_AllocationFailure, interface_moves_do_not_allocate) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Requires a readable value. */ interface Value {
      /** Reads the object. */ public const method read() i32;
    }
    /** Owns a readable object. */ class Item implements Value {
      /** Initializes the object. */ init() {}
      /** Reads the object. */ public const method read() i32 { return 42; }
    }
    /** Transfers ownership without allocation. */ function move(value: Value) Value { return value; }
    /** Disallows further allocations after constructing one owner. */
    function main() i32 throws {
      var owner = std.mem.create_interface<Value>(std.mem.global_allocator, Item());
      unsafe { allocation_fail_after(0); };
      var moved = move(owner);
      var borrowed: const ref Value = moved;
      return borrowed.read();
    }
  )"),
            42);
}

/** Exception unwinding destroys the erased concrete object and its owned
 * fields. */
TEST(MemorySafety_AllocationFailure, interface_unwind_drops_fields) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    var drops: i32 = 0;
    /** Defines an erased owner. */ interface Value {}
    /** Records recursive field cleanup. */ class Payload {
      /** Initializes the field. */ init() {}
      /** Records field destruction. */ deinit() { drops += 10; }
    }
    /** Owns a field in addition to its concrete destructor. */ class Item implements Value {
      var payload: Payload;
      /** Constructs the owned field. */ init() { this.payload = Payload(); }
      /** Records concrete destruction. */ deinit() { drops += 1; }
    }
    /** Throws with a live owner that must be unwound. */ function fail() void throws {
      var owner = std.mem.create_interface<Value>(std.mem.global_allocator, Item());
      throw InvalidArgumentError("unwind");
    }
    /** Checks both levels of destruction after the catch. */ function main() i32 {
      try { fail(); } catch (error: InvalidArgumentError) { return drops; }
      return 0;
    }
  )"),
            11);
}

/** Arena backing-buffer failure releases the already allocated state. */
TEST(MemorySafety_AllocationFailure, arena_constructor_failure_releases_state) {
  EXPECT_EQ(executeWithAllocationFailures(R"(
    /** Fails the second allocation made by the arena constructor. */
    function main() i32 {
      unsafe { allocation_fail_after(1); };
      try { var arena = std.mem.ArenaAllocator(64); }
      catch (error: AllocationError) { return 1; }
      return 0;
    }
  )"),
            1);
}
