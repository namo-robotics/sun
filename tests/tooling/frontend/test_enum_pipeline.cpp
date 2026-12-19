/** @file Checks nested enum ownership through the semantic compiler pipeline.
 */
#include <gtest/gtest.h>

#include <cstdint>
#include <exception>

#include "driver/driver.h"
#include "driver/execution_utils.h"

/** Keep compiler test names local to this translation unit. */
namespace {
using sun::driver::Driver;

/** Nested payloads can be inspected repeatedly without consuming their owner.
 */
TEST(Tooling_Frontend_EnumPipeline, BorrowsNestedPayloads) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Carry an integer. */
    enum Inner { Some(i32), None }
    /** Own an inline nested enum. */
    enum Outer { Wrap(Inner), Empty }
    /** Inspect two nested payloads through a borrowed owner. */
    function read(value: ref Outer) i32 {
      return match value {
        Outer.Wrap(inner) => match inner { Inner.Some(n) => n, Inner.None => 0 },
        Outer.Empty => 0
      };
    }
    /** Repeated inspection preserves the original owner. */
    function main() i32 {
      var value = Outer.Wrap(Inner.Some(21));
      return read(value) + read(value);
    }
  )")),
            42);
}

/** Moving an inner enum out of a match transfers ownership of its outer input.
 */
TEST(Tooling_Frontend_EnumPipeline, TransfersNestedPayload) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Carry an integer. */
    enum Inner { Some(i32), None }
    /** Own an inline nested enum. */
    enum Outer { Wrap(Inner), Empty }
    /** Extract an owned nested payload. */
    function unwrap(value: Outer) Inner {
      return match value { Outer.Wrap(inner) => inner, Outer.Empty => Inner.None };
    }
    /** Read the transferred payload after its enclosing function returns. */
    function main() i32 {
      var value = unwrap(Outer.Wrap(Inner.Some(42)));
      return match value { Inner.Some(n) => n, Inner.None => 0 };
    }
  )")),
            42);
}

/** An owner cannot be read after a match transfers one of its owned payloads.
 */
TEST(Tooling_Frontend_EnumPipeline, RejectsOwnerAfterPayloadTransfer) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Carry an integer. */
    enum Inner { Some(i32), None }
    /** Own an inline nested enum. */
    enum Outer { Wrap(Inner), Empty }
    /** Attempt to inspect an owner after extracting its payload. */
    function main() i32 {
      var owner = Outer.Wrap(Inner.Some(42));
      var moved = match owner { Outer.Wrap(inner) => inner, Outer.Empty => Inner.None };
      return match owner { Outer.Wrap(inner) => 1, Outer.Empty => 0 };
    }
  )"),
               std::exception);
}

/** Extracting an owned payload through a shared reference is forbidden. */
TEST(Tooling_Frontend_EnumPipeline, RejectsTransferThroughBorrow) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Carry an integer. */
    enum Inner { Some(i32), None }
    /** Own an inline nested enum. */
    enum Outer { Wrap(Inner), Empty }
    /** Attempt to extract an owned value through borrowed storage. */
    function unwrap(owner: ref Outer) Inner {
      return match owner { Outer.Wrap(inner) => inner, Outer.Empty => Inner.None };
    }
    /** Supply a borrowed owner to the invalid extractor. */
    function main() i32 {
      var owner = Outer.Wrap(Inner.Some(42));
      var value = unwrap(owner);
      return 0;
    }
  )"),
               std::exception);
}

/** Concrete generic enum instances retain separate layouts and unit variants.
 */
TEST(Tooling_Frontend_EnumPipeline, SpecializesGenericEnums) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Carry a selected value type or no payload. */
    enum Option<T> { Some(T), None }
    /** Construct a generic unit variant using the selected return type. */
    function none() Option<i32> { return Option.None; }
    /** Inspect a concrete borrowed specialization. */
    function read(value: ref Option<i32>) i32 {
      return match value { Option.Some(n) => n, Option.None => 0 };
    }
    /** Keep integer and floating instances distinct. */
    function main() i32 {
      var number = Option.Some(40);
      var fraction = Option.Some(2.5);
      var empty = none();
      var extra = match fraction { Option.Some(n) => _convert<i32>(n), Option.None => 0 };
      return read(number) + read(empty) + extra;
    }
  )")),
            42);
}

/** Default raw initialization recursively zeroes resource-free enum payloads.
 */
TEST(Tooling_Frontend_EnumPipeline, ZeroInitializesNestedStorage) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Carry an integer inside nested inline storage. */
    enum Inner { Some(i32), None }
    /** Own a nested enum as the first variant. */
    enum Outer { Wrap(Inner), Empty }
    /** Inspect initialized nested storage before releasing its allocation. */
    function main() i32 {
      return unsafe {
        var allocation = _malloc(_sizeof<Outer>());
        var address = _bitcast<raw_ptr<Outer>>(allocation);
        _init<Outer>(address);
        var value = _load<Outer>(address, 0);
        var result = match value {
          Outer.Wrap(inner) => match inner { Inner.Some(n) => n + 42, Inner.None => 1 },
          Outer.Empty => 2
        };
        _deinit<Outer>(address);
        _free(allocation);
        result;
      };
    }
  )")),
            42);
}

/** Borrowed payloads retain their external referent across calls and owner
 * moves. */
TEST(Tooling_Frontend_EnumPipeline, RetainsReferencePayloadAcrossMoves) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store a reference to an integer owned elsewhere. */
    enum Holder { Of(ref i32), Empty }
    /** Return a holder borrowing the caller's integer. */
    function make(value: ref i32) Holder { return Holder.Of(value); }
    /** Transfer the holder without changing its referent. */
    function forward(value: Holder) Holder { return value; }
    /** Read the original referent after moving its holder. */
    function main() i32 {
      var number = 41;
      var holder = forward(make(number));
      number += 1;
      return match holder { Holder.Of(value) => value, Holder.Empty => 0 };
    }
  )")),
            42);
}

/** A generic reference payload retains the selected reference representation.
 */
TEST(Tooling_Frontend_EnumPipeline, SpecializesReferencePayload) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Carry the selected value or reference type. */
    enum Option<T> { Some(T), None }
    /** Borrow the caller's integer through a generic enum. */
    function make(value: ref i32) Option<ref i32> { return Option.Some(value); }
    /** Read the original value through its generic reference payload. */
    function main() i32 {
      var number = 42;
      var holder = make(number);
      return match holder { Option.Some(value) => value, Option.None => 0 };
    }
  )")),
            42);
}

/** Returning an enum cannot hide a reference to storage owned by the callee. */
TEST(Tooling_Frontend_EnumPipeline, RejectsLocalReferencePayloadReturn) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Store a borrowed integer. */
    enum Holder { Of(ref i32), Empty }
    /** Attempt to return a borrow of a local integer. */
    function invalid() Holder { var local = 42; return Holder.Of(local); }
    /** Trigger analysis of the invalid factory. */
    function main() i32 { var holder = invalid(); return 0; }
  )"),
               std::exception);
}

/** An outer enum variable cannot retain a reference from an inner scope. */
TEST(Tooling_Frontend_EnumPipeline, RejectsReferencePayloadScopeEscape) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Store a borrowed integer. */
    enum Holder { Of(ref i32), Empty }
    /** Attempt to keep a reference after its inner scope ends. */
    function main() i32 {
      var holder = Holder.Empty;
      if (true) { var local = 42; holder = Holder.Of(local); }
      return 0;
    }
  )"),
               std::exception);
}

/** A retained payload reference prevents moving its owned referent. */
TEST(Tooling_Frontend_EnumPipeline, RejectsMoveOfRetainedReferent) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Own an integer payload. */
    enum Inner { Some(i32), None }
    /** Retain a borrow of an owned enum. */
    enum Holder { Of(ref Inner), Empty }
    /** Attempt to move an enum while a holder retains its address. */
    function main() i32 {
      var inner = Inner.Some(42);
      var holder = Holder.Of(inner);
      var moved = inner;
      return 0;
    }
  )"),
               std::exception);
}

/** One construction cannot both retain and consume the same storage. */
TEST(Tooling_Frontend_EnumPipeline, RejectsBorrowAndMoveInOneVariant) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Own an integer payload. */
    enum Inner { Some(i32), None }
    /** Carry borrowed and owned payloads. */
    enum Pair { Both(ref Inner, Inner), Empty }
    /** Attempt to invalidate a reference during the same construction. */
    function main() i32 {
      var inner = Inner.Some(42);
      var pair = Pair.Both(inner, inner);
      return 0;
    }
  )"),
               std::exception);
}

/** Alternative branches borrowing the same referent retain one selected loan.
 */
TEST(Tooling_Frontend_EnumPipeline, JoinsReferencePayloadAlternatives) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store a borrowed integer. */
    enum Holder { Of(ref i32), Empty }
    /** Join alternatives that refer to the same storage. */
    function main() i32 {
      var number = 42;
      var holder = true ? Holder.Of(number) : Holder.Of(number);
      return match holder { Holder.Of(value) => value, Holder.Empty => 0 };
    }
  )")),
            42);
}

/** Standard-library imports share the checked generic enum pipeline. */
TEST(Tooling_Frontend_EnumPipeline, ImportsStandardLibraryOption) {
  sun::driver::initTestEnvironment();
  auto imports = sun::driver::getStdlibMoonImports();
  ASSERT_FALSE(imports.empty());
  auto driver = Driver::createForJIT("semantic_stdlib_option");
  driver->setMoonImports(imports);
  EXPECT_EQ(driver->executeString(R"(
    /** Match a concrete standard-library enum without duplicating its payload. */
    function main() i32 {
      var value: std.Option<i32> = std.Option.Some(42);
      return match value { std.Option.Some(answer) => answer, std.Option.None => 0 };
    }
  )"),
            42);
}
}  // namespace
