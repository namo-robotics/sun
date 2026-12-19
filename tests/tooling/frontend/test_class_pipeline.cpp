/** @file Checks class field storage through the semantic compiler pipeline. */
#include <gtest/gtest.h>
#include <gtest/internal/gtest-port.h>

#include <cstdint>
#include <exception>

#include "driver/driver.h"

/** Keep class migration fixtures local to this translation unit. */
namespace {
using sun::driver::Driver;

/** Field literals preserve source evaluation order and selected field
 * identities. */
TEST(Tooling_Frontend_ClassPipeline, ConstructsFieldsInSourceOrder) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var calls = 0;
    /** Store two independent integer fields. */
    class Point { var x: i32; var y: i32; }
    /** Record the order in which field operands execute. */
    function mark(value: i32) i32 { calls = calls * 100 + value; return value; }
    /** Initialize fields in the opposite order from their declarations. */
    function main() i32 {
      var point: Point = { y: mark(22), x: mark(20) };
      if (calls != 2220) { return 1; }
      return point.x + point.y;
    }
  )")),
            42);
}

/** Class results and moves preserve field storage across borrowed updates. */
TEST(Tooling_Frontend_ClassPipeline, MovesAndUpdatesClassStorage) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store two independent integer fields. */
    class Point { var x: i32; var y: i32; }
    /** Return a freshly initialized class value. */
    function make() Point { var point: Point = { x: 19, y: 22 }; return point; }
    /** Update a selected field through a mutable reference. */
    function bump(point: ref Point) void { point.x += 1; }
    /** Move a returned class, then update and read its fields. */
    function main() i32 {
      var point = make();
      var moved = point;
      bump(moved);
      return moved.x + moved.y;
    }
  )")),
            42);
}

/** Default construction preserves the established zero value for scalar fields.
 */
TEST(Tooling_Frontend_ClassPipeline, DefaultsAndAssignsScalarFields) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store two independent integer fields. */
    class Point { var x: i32; var y: i32; }
    /** Read a default field and replace each selected destination. */
    function main() i32 {
      var point = Point();
      if (point.x != 0) { return 1; }
      point.x = 20;
      point.y = 22;
      return point.x + point.y;
    }
  )")),
            42);
}

/** Reading a field does not revive a class whose ownership already moved. */
TEST(Tooling_Frontend_ClassPipeline, RejectsFieldReadAfterMove) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Store an integer field. */
    class Value { var number: i32; }
    /** Attempt to read the old owner after transferring its storage. */
    function main() i32 {
      var first: Value = { number: 42 };
      var second = first;
      return first.number;
    }
  )"),
               std::exception);
}

/** Unsafe raw class fields use the same selected storage layout as ordinary
 * values. */
TEST(Tooling_Frontend_ClassPipeline, InitializesAndAccessesRawClassStorage) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store two scalar fields in inline class storage. */
    class Point { var x: i32; var y: i32; }
    /** Initialize raw class storage, update fields and release its allocation. */
    function main() i32 {
      return unsafe {
        var allocation = _malloc(_sizeof<Point>());
        var point = _bitcast<raw_ptr<Point>>(allocation);
        _init<Point>(point);
        point.x = 20;
        point.y = 22;
        var result = point.x + point.y;
        _deinit<Point>(point);
        _free(allocation);
        result;
      };
    }
  )")),
            42);
}

/** Constructors and ordinary methods share a published mutable receiver. */
TEST(Tooling_Frontend_ClassPipeline, CallsConstructorAndMethods) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store a counter updated through its selected methods. */
    class Counter {
      var value: i32;
      /** Initialize the receiver's field. */
      init(value: i32) { this.value = value; }
      /** Update the receiver once. */
      method add(amount: i32) void { this.value += amount; }
      /** Read the field without changing the receiver. */
      const method read() i32 { return this.value; }
    }
    /** Invoke a constructor, a mutable method, and a const method. */
    function main() i32 {
      var counter = Counter(40);
      counter.add(2);
      return counter.read();
    }
  )")),
            42);
}

/** Raw initialization invokes its selected constructor at the supplied address.
 */
TEST(Tooling_Frontend_ClassPipeline, InvokesRawConstructor) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store the value selected by an explicit initializer. */
    class Value {
      var number: i32;
      /** Initialize the field from a constructor argument. */
      init(number: i32) { this.number = number; }
    }
    /** Initialize raw class storage using its selected constructor. */
    function main() i32 {
      return unsafe {
        var allocation = _malloc(_sizeof<Value>());
        var address = _bitcast<raw_ptr<Value>>(allocation);
        _init<Value>(address, 42);
        var result = address.number;
        _deinit<Value>(address);
        _free(allocation);
        result;
      };
    }
  )")),
            42);
}

/** Const method results retain the reference permissions of each receiver. */
TEST(Tooling_Frontend_ClassPipeline, PreservesReceiverResultPermissions) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Retain an optional reference. */
    enum Maybe<T> { Some(T), None }
    /** Store an integer with a reference accessor. */
    class Cell {
      var v: i32;
      /** Initialize the integer field. */
      init(v: i32) { this.v = v; }
      /** Return a reference whose permissions follow the receiver. */
      const method peek() Maybe<ref i32> { return Maybe.Some(this.v); }
    }
    /** Read a constant receiver and update a mutable receiver. */
    function main() i32 {
      const c = Cell(21);
      var w = Cell(1);
      match w.peek() { Maybe.Some(r) => { r = 21; }, Maybe.None => {} };
      return match c.peek() { Maybe.Some(r) => r, Maybe.None => -1 } + w.v;
    }
  )")),
            42);
}

/** Scope exit destroys class values in reverse acquisition order. */
TEST(Tooling_Frontend_ClassPipeline, DestroysScopedValuesInReverseOrder) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var drops = 0;
    /** Record destruction of an integer tag. */
    class Item {
      var tag: i32;
      /** Store the tag. */
      init(tag: i32) { this.tag = tag; }
      /** Append the destroyed tag to the trace. */
      deinit() { drops = drops * 10 + this.tag; }
    }
    /** Create two values and leave their scope. */
    function work() void { var first = Item(2); var second = Item(4); }
    /** Observe destruction after the called function returns. */
    function main() i32 { work(); return drops; }
  )")),
            42);
}

/** A returned owner and a value parameter each transfer their cleanup once. */
TEST(Tooling_Frontend_ClassPipeline, TransfersCleanupThroughCalls) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var drops = 0;
    /** Record the destruction of one owner. */
    class Item {
      var tag: i32;
      /** Store the tag. */
      init(tag: i32) { this.tag = tag; }
      /** Add this owner's tag once. */
      deinit() { drops += this.tag; }
    }
    /** Return local storage by ownership transfer. */
    function make() Item { var item = Item(42); return item; }
    /** Receive and destroy an owned parameter. */
    function take(item: Item) void {}
    /** Forward the returned value into another call. */
    function main() i32 { var item = make(); take(item); return drops; }
  )")),
            42);
}

/** Loop exits release each iteration's owner before control leaves its body. */
TEST(Tooling_Frontend_ClassPipeline, CleansUpBreakAndContinue) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var drops = 0;
    /** Count destruction events. */
    class Item { /** Count this instance once. */ deinit() { drops += 21; } }
    /** Leave one iteration by continue and another by break. */
    function main() i32 {
      var index = 0;
      while (true) {
        var item = Item();
        index += 1;
        if (index == 1) { continue; }
        break;
      }
      return drops;
    }
  )")),
            42);
}

/** Explicit raw destruction invokes the selected class destructor. */
TEST(Tooling_Frontend_ClassPipeline, DestroysRawClassStorage) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var drops = 0;
    /** Record destruction of explicitly initialized storage. */
    class Item {
      var tag: i32;
      /** Store the tag. */
      init(tag: i32) { this.tag = tag; }
      /** Add this owner's tag. */
      deinit() { drops += this.tag; }
    }
    /** Initialize, destroy and release a raw allocation. */
    function main() i32 {
      unsafe {
        var allocation = _malloc(_sizeof<Item>());
        var item = _bitcast<raw_ptr<Item>>(allocation);
        _init<Item>(item, 42);
        _deinit<Item>(item);
        _free(allocation);
      };
      return drops;
    }
  )")),
            42);
}

/** Conditional results transfer the selected owner into caller storage. */
TEST(Tooling_Frontend_ClassPipeline, TransfersConditionalCleanup) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
var drops = 0;
/** Track one scalar owner. */
class Item {
 var tag: i32;
 /** Retain the tag. */
 init(tag: i32) { this.tag = tag; }
 /** Record destruction. */
 deinit() { drops += this.tag; }
}
/** Return a selected owner. */
function choose(flag: bool) Item { return flag ? Item(20) : Item(22); }
/** Destroy a returned owner after its call completes. */
function work(flag: bool) void { var item = choose(flag); }
/** Check both runtime branch paths. */
function main() i32 { work(true); work(false); return drops; }
  )")),
            42);
}

/** Moving an array transfers the cleanup of all of its elements. */
TEST(Tooling_Frontend_ClassPipeline, DestroysMovedArrayElements) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
var drops = 0;
/** Track one scalar owner. */
class Item {
 var tag: i32;
 /** Retain the tag. */
 init(tag: i32) { this.tag = tag; }
 /** Record destruction. */
 deinit() { drops += this.tag; }
}
/** Destroy every array element after transferring the whole array. */
function work() void {
 var items = [Item(20), Item(22)];
 var moved = items;
}
/** Check aggregate cleanup. */
function main() i32 { work(); return drops; }
  )")),
            42);
}

/** A consuming match destroys each transferred or ignored payload once. */
TEST(Tooling_Frontend_ClassPipeline, DestroysRemainingMatchPayload) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
var drops = 0;
/** Track one scalar owner. */
class Item {
  var tag: i32;
  /** Retain the tag. */
  init(tag: i32) { this.tag = tag; }
  /** Record destruction. */
  deinit() { drops += this.tag; }
}
/** Own a pair of independent values. */
enum Pair { Both(Item, Item), None }
/** Destroy a transferred value. */
function take(item: Item) void {}
/** Move one payload and destroy the other at the end of its match arm. */
function work() void {
  var pair = Pair.Both(Item(20), Item(22));
  match pair { Pair.Both(first, _) => { take(first); }, Pair.None => {} };
}
/** Observe all cleanup after the match. */
function main() i32 { work(); return drops; }
  )")),
            42);
}

/** Field defaults execute in declaration order before an explicit constructor
 * body. */
TEST(Tooling_Frontend_ClassPipeline,
     InitializesDefaultFieldsBeforeConstructorBody) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
var order = 0;
/** Record initializer order and return the supplied field value. */
function mark(value: i32) i32 { order = order * 10 + value; return value; }
/** Initialize fields before the constructor body executes. */
class Pair {
 var first: i32 = mark(2);
 var second: i32 = mark(4);
 /** Read initialized fields before replacing one. */
 init() { this.first += this.second; }
 /** Return the field sum. */
 const method total() i32 { return this.first + this.second; }
}
/** Use a synthesized constructor for a complete set of defaults. */
class Defaulted { var number: i32 = 8; }
/** Check initializer ordering and synthesized construction. */
function main() i32 {
 var pair = Pair();
 var other = Defaulted();
 return order + pair.total() + other.number;
}
  )")),
            42);
}

/** Class arithmetic evaluates the receiver and operand once in source order. */
TEST(Tooling_Frontend_ClassPipeline, EvaluatesClassOperatorOperandsOnce) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var order = 0;
    /** Provide the selected arithmetic hook. */
    class Number {
      var value: i32 = 30;
      /** Combine the stored value with the evaluation trace. */
      public const method __add__(unused: i32) i32 { return this.value + order; }
    }
    /** Record receiver evaluation. */
    function left() Number { order = order * 10 + 1; return Number(); }
    /** Record argument evaluation. */
    function right() i32 { order = order * 10 + 2; return 0; }
    /** Call the class operator with ordered side effects. */
    function main() i32 { return left() + right(); }
  )")),
            42);
}

/** Indexed writes evaluate operands once and invoke only the required hooks. */
TEST(Tooling_Frontend_ClassPipeline, EvaluatesIndexedWriteOperandsOnce) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
var indexCalls = 0;
/** Count each evaluation of an index operand. */
function index() i64 { indexCalls += 1; return 0; }
/** Retain a value and count its indexed operations. */
class Box {
 var slot: i32 = 0;
 var gets: i32 = 0;
 var sets: i32 = 0;
 /** Read the selected scalar value. */
 method __index__(indices: ref array<i64>) i32 { this.gets += 1; return this.slot; }
 /** Replace the selected scalar value. */
 method __setindex__(indices: ref array<i64>, value: i32) void { this.sets += 1; this.slot = value; }
}
/** Check that assignment skips the getter and compound update reuses its index. */
function main() i32 {
 var box = Box();
 box[index()] = 20;
 box[index()] += 22;
 if (indexCalls != 2 or box.gets != 1 or box.sets != 2) { return 1; }
 return box.slot;
}
  )")),
            42);
}

/** Moving and restoring one owned field preserves sibling access and exact
 * cleanup. */
TEST(Tooling_Frontend_ClassPipeline, MovesAndRestoresOwnedFields) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
var drops = 0;
/** Own one scalar tag and record its destruction. */
class Item {
 var tag: i32;
 /** Initialize the tag. */
 init(tag: i32) { this.tag = tag; }
 /** Record the released owner. */
 deinit() { drops += this.tag; }
}
/** Own two independently movable fields. */
class Holder {
 var first: Item;
 var second: Item;
 /** Initialize each owned field exactly once. */
 init() { this.first = Item(10); this.second = Item(11); }
}
/** Move, restore and replace selected field owners. */
function work() void {
 var holder = Holder();
 var moved = holder.first;
 if (holder.second.tag != 11) { return; }
 holder.first = Item(9);
 moved = Item(12);
}
/** Check destruction of the original and restored owners. */
function main() i32 { work(); return drops; }

  )")),
            42);
}

/** A partially moved owner cannot be borrowed before its missing field is
 * restored. */
TEST(Tooling_Frontend_ClassPipeline, RejectsBorrowOfPartiallyMovedOwner) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Store a movable integer owner. */
    class Item { var number: i32; }
    /** Own an independently movable field. */
    class Holder { var item: Item; }
    /** Read an intact owner through a shared reference. */
    function read(value: const ref Holder) i32 { return value.item.number; }
    /** Attempt to borrow an owner after transferring its field. */
    function main() i32 {
      var owner = Holder();
      var moved = owner.item;
      return read(owner);
    }
  )"),
               std::exception);
}

/** Unsafe methods retain their call contract and explicit body boundaries. */
TEST(Tooling_Frontend_ClassPipeline, ChecksUnsafeMethodBoundary) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Read explicitly supplied raw integer storage. */
    class Reader {
      /** Load one integer under the caller's unsafe contract. */
      public const unsafe method read(pointer: raw_ptr<i32>) i32 {
        return unsafe { _load<i32>(pointer, 0); };
      }
    }
    /** Supply live local storage to the unsafe method. */
    function main() i32 {
      var reader = Reader();
      var value = 42;
      return unsafe { reader.read(_address_of<i32>(value)); };
    }
  )")),
            42);
}

/** Raw class receivers retain the selected method and explicit unsafe
 * conversion. */
TEST(Tooling_Frontend_ClassPipeline, CallsMethodThroughRawPointer) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store a value read by an ordinary method. */
    class Item {
      var number: i32;
      /** Return the stored value. */
      public const method read() i32 { return this.number; }
    }
    /** Call the selected method using a pointer to live local storage. */
    function main() i32 {
      var item: Item = { number: 42 };
      return unsafe { _address_of<Item>(item).read(); };
    }
  )")),
            42);
}

/** Enum fields preserve payload ownership when moved out of a class. */
TEST(Tooling_Frontend_ClassPipeline, MovesOwnedEnumField) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var drops = 0;
    /** Record destruction of an owned payload. */
    class Item {
      var number: i32;
      /** Accumulate the released payload value. */
      deinit() { drops += this.number; }
    }
    /** Carry an owned class payload. */
    enum Value { Some(Item), None }
    /** Own an enum field. */
    class Holder { var value: Value; }
    /** Transfer the enum field and release its payload once. */
    function work() void {
      var item: Item = { number: 42 };
      var holder: Holder = { value: Value.Some(item) };
      var moved = holder.value;
    }
    /** Report destruction after both scopes have ended. */
    function main() i32 { work(); return drops; }
  )")),
            42);
}

/** A reference carried inside an enum field survives moving its enclosing
 * class. */
TEST(Tooling_Frontend_ClassPipeline, PreservesEnumFieldReferent) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Carry a borrowed integer. */
    enum Value { Some(ref i32), None }
    /** Own the borrowed enum value. */
    class Holder { var value: Value; }
    /** Move the class and read the original referent. */
    function main() i32 {
      var number = 42;
      var holder: Holder = { value: Value.Some(number) };
      var moved = holder;
      return match moved.value { Value.Some(value) => value, Value.None => 0 };
    }
  )")),
            42);
}

/** Class storage cannot extend the lifetime of an enum payload's local
 * reference. */
TEST(Tooling_Frontend_ClassPipeline, RejectsEnumFieldReferenceEscape) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Carry a borrowed integer. */
    enum Value { Some(ref i32), None }
    /** Own the borrowed enum value. */
    class Holder { var value: Value; }
    /** Attempt to hide a local reference inside a returned class. */
    function invalid() Holder {
      var number = 42;
      var holder: Holder = { value: Value.Some(number) };
      return holder;
    }
    /** Trigger analysis of the invalid factory. */
    function main() i32 { var holder = invalid(); return 0; }
  )"),
               std::exception);
}

/** Stored reference fields retain referent identity across enclosing class
 * moves. */
TEST(Tooling_Frontend_ClassPipeline, ReadsStoredReferenceAfterMove) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store a borrowed integer. */
    class Holder {
      var value: ref i32;
      /** Bind the field to the caller's integer. */
      init(value: ref i32) { this.value = value; }
      /** Read the stored referent. */
      public const method read() i32 { return this.value; }
    }
    /** Move the holder while its original referent remains live. */
    function main() i32 {
      var number = 42;
      var holder = Holder(number);
      var moved = holder;
      return moved.read();
    }
  )")),
            42);
}

/** An array-view field keeps the original descriptor and selected array
 * storage. */
TEST(Tooling_Frontend_ClassPipeline, ReadsStoredArrayView) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store a shared array view. */
    class Holder {
      var values: const ref array<i32>;
      /** Bind the field to the caller's view. */
      init(values: const ref array<i32>) { this.values = values; }
      /** Read one selected element. */
      public const method read(index: i64) i32 { return this.values[index]; }
    }
    /** Keep the backing array live throughout the holder's use. */
    function main() i32 {
      var values = [20, 42];
      var holder = Holder(values);
      return holder.read(1);
    }
  )")),
            42);
}

/** Explicit class alignment survives nesting, array layout and value transfer.
 */
TEST(Tooling_Frontend_ClassPipeline, PreservesExplicitAlignment) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store an integer in explicitly aligned storage. */
    class Item { alignment: 64 var number: i32; }
    /** Place an aligned field after a small prefix. */
    class Holder { var prefix: u8; var item: Item; }
    /** Transfer the aligned value through the ordinary call convention. */
    function make(number: i32) Item {
      var item: Item = { number: number };
      return item;
    }
    /** Check sizes, required alignment and the transferred field. */
    function main() i32 {
      if (_alignof<Item>() != 64 or _sizeof<Item>() != 64) { return 1; }
      if (_alignof<Holder>() != 64 or _sizeof<Holder>() != 128) { return 2; }
      if (_sizeof<array<Item, 2>>() != 128) { return 3; }
      var holder: Holder = { prefix: 1u8, item: make(42) };
      return holder.item.number;
    }
  )")),
            42);
}

/** Packed fields use their actual address alignment across writes and moves. */
TEST(Tooling_Frontend_ClassPipeline, PreservesPackedFieldAccess) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store an integer immediately after a byte. */
    packed_class Item {
      var tag: u8;
      var number: i32;
      /** Initialize both packed fields. */
      init(number: i32) { this.tag = 1u8; this.number = number; }
      /** Update the potentially unaligned integer. */
      public method bump() void { this.number += 1; }
    }
    /** Move packed values through arrays and a function result. */
    function make() array<Item, 2> { return [Item(20), Item(20)]; }
    /** Check packed size and read each updated element. */
    function main() i32 {
      if (_sizeof<Item>() != 5 or _alignof<Item>() != 1) { return 1; }
      var values = make();
      values[0].bump();
      values[1].bump();
      return values[0].number + values[1].number;
    }
  )")),
            42);
}

/** Mixed slices preserve missing bounds and evaluate singleton indices once. */
TEST(Tooling_Frontend_ClassPipeline, EvaluatesSliceBoundsOnce) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var calls = 0;
    /** Store the selected range bounds and their presence. */
    class Range { var start: i64; var end: i64; var has_start: bool; var has_end: bool; }
    /** Inspect two ranges supplied by slicing syntax. */
    class Row {
      /** Validate an open range and return the selected singleton range. */
      public const method __slice__(ranges: const ref array<Range>) i32 {
        if (ranges[0].has_start or not ranges[0].has_end or ranges[0].end != 5) { return 1; }
        if (not ranges[1].has_start or not ranges[1].has_end) { return 2; }
        return _convert<i32>(ranges[1].start + ranges[1].end + 1);
      }
    }
    /** Record one index evaluation. */
    function mark() i64 { calls += 1; return 20; }
    /** Check the bound is evaluated once despite its use in both endpoints. */
    function main() i32 {
      var row = Row();
      var result = row[:5, mark()];
      if (calls != 1) { return 3; }
      return result;
    }
  )")),
            42);
}

/** Generic classes publish distinct concrete fields, constructors and method
 * signatures. */
TEST(Tooling_Frontend_ClassPipeline, SpecializesClassStorageAndMethods) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
/** Store a value with the selected concrete representation. */
class Box<T> {
 var value: T;
 /** Initialize the selected payload. */
 init(value: T) { this.value = value; }
 /** Read the selected payload by borrowing the receiver. */
 public const method read() T { return this.value; }
}
/** Construct distinct specializations and call their selected methods. */
function main() i32 {
 var first = Box<i32>(20);
 var second = Box<i64>(22);
 return first.read() + _convert<i32>(second.read());
}

  )")),
            42);
}

/** A generic class transfers its owned field through construction and cleanup.
 */
TEST(Tooling_Frontend_ClassPipeline, DestroysGenericOwnedField) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var drops = 0;
    /** Record destruction of an owned payload. */
    class Item {
      var number: i32;
      /** Initialize the payload value. */
      init(number: i32) { this.number = number; }
      /** Record the released payload. */
      deinit() { drops += this.number; }
    }
    /** Own a payload with its concrete representation. */
    class Box<T> {
      var value: T;
      /** Transfer the supplied owner into the field. */
      init(value: T) { this.value = value; }
    }
    /** Move the class once and release its remaining field. */
    function work() void {
      var box = Box<Item>(Item(42));
      var moved = box;
    }
    /** Check destruction after the owner leaves scope. */
    function main() i32 { work(); return drops; }
  )")),
            42);
}

/** Generic methods retain their receiver and distinct specialized signatures.
 */
TEST(Tooling_Frontend_ClassPipeline, SpecializesGenericMethods) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store a base value independently of method type arguments. */
    class Calculator<T> {
      var base: T;
      /** Initialize the class-level type argument. */
      init(base: T) { this.base = base; }
      /** Combine class and method type bindings. */
      public const method add<U>(value: U) i32 {
        return _convert<i32>(this.base) + _convert<i32>(value);
      }
    }
    /** Select a concrete class and an independently specialized method. */
    function main() i32 {
      var calculator = Calculator<i64>(20);
      return calculator.add<i32>(22);
    }
  )")),
            42);
}

/** Partial definitions publish methods owned by the original class identity. */
TEST(Tooling_Frontend_ClassPipeline, AddsPartialClassMethods) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store the value shared by primary and extension methods. */
    class Item {
      var number: i32;
      /** Initialize the shared field. */
      init(number: i32) { this.number = number; }
      /** Read the field from the primary definition. */
      public const method read() i32 { return this.number; }
    }
    /** Extend the existing class with mutually callable methods. */
    partial class Item {
      /** Call the primary method from the extension. */
      public const method twice() i32 { return this.read() * 2; }
      /** Call another method in the same extension. */
      public const method result() i32 { return this.twice() + 2; }
    }
    /** Invoke a method declared by the extension. */
    function main() i32 { var item = Item(20); return item.result(); }
  )")),
            42);
}

/** Named class lifetimes remain attached to stored references and method
 * contracts. */
TEST(Tooling_Frontend_ClassPipeline, PreservesNamedClassLifetime) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store an integer borrowed for the declared lifetime. */
    class Holder<'a> {
      var number: ref 'a i32;
      /** Bind the field to the supplied referent. */
      init(number: ref 'a i32) { this.number = number; }
      /** Read the stored referent. */
      public const method read() i32 { return this.number; }
    }
    /** Keep the declared referent live throughout the holder's use. */
    function main() i32 {
      var number = 42;
      var holder = Holder(number);
      return holder.read();
    }
  )")),
            42);
}

/** A receiver lifetime records a returned borrow of the selected class field.
 */
TEST(Tooling_Frontend_ClassPipeline, PreservesReceiverLifetime) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store a directly borrowed integer field. */
    class Item {
      var number: i32;
      /** Borrow the field for the receiver's lifetime. */
      public method value() ref 'this i32 { return this.number; }
    }
    /** Update a field through the method's returned reference. */
    function main() i32 {
      var item: Item = { number: 41 };
      var number: ref i32 = item.value();
      number += 1;
      return number;
    }
  )")),
            42);
}

/** Pack specializations preserve each arity and the constructor's selected
 * types. */
TEST(Tooling_Frontend_ClassPipeline, SpecializesVariadicMethods) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store the result of either constructor overload. */
    class Number {
      var value: i32;
      /** Initialize from one integer. */
      init(value: i32) { this.value = value; }
      /** Initialize from a sum. */
      init(left: i32, right: i32) { this.value = left + right; }
    }
    /** Forward an argument pack into explicitly allocated storage. */
    function construct<T>(args...: _params_of<T>) raw_ptr<T> {
      var memory: raw_ptr<i8> = unsafe { _malloc(_sizeof<T>()); };
      unsafe { _init<T>(memory, args...); };
      return memory;
    }
    /** Expose pack forwarding through an ordinary receiver. */
    class Factory {
      /** Construct the requested type with the supplied argument tuple. */
      public method make<T>(args...: _params_of<T>) raw_ptr<T> {
        return construct<T>(args...);
      }
    }
    /** Exercise two method and free-function specializations. */
    function main() i32 {
      var factory = Factory();
      var first = factory.make<Number>(10);
      var second = factory.make<Number>(12, 20);
      return unsafe {
        var result = first.value + second.value;
        _deinit<Number>(first);
        _deinit<Number>(second);
        _free(first);
        _free(second);
        result;
      };
    }
  )")),
            42);
}

/** Dynamic dispatch keeps the concrete receiver borrowed through an interface.
 */
TEST(Tooling_Frontend_ClassPipeline, DispatchesBorrowedInterface) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Require an update operation without prescribing storage. */
    interface Counter {
      /** Update and return the current value. */
      method add(amount: i32) i32;
    }
    /** Implement the contract with an inline integer. */
    class Number implements Counter {
      var value: i32;
      /** Store the initial value. */
      init(value: i32) { this.value = value; }
      /** Apply the requested increment. */
      method add(amount: i32) i32 { this.value += amount; return this.value; }
    }
    /** Invoke the selected slot through borrowed interface storage. */
    function increment(counter: ref Counter) i32 { return counter.add(2); }
    /** Preserve updates to the concrete owner after dispatch. */
    function main() i32 {
      var number = Number(40);
      var result = increment(number);
      if (number.value != result) { return 1; }
      return result;
    }
  )")),
            42);
}

/** Returning an interface borrow copies its view while retaining the external
 * owner. */
TEST(Tooling_Frontend_ClassPipeline, ReturnsBorrowedInterfaceView) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Require access to the stored integer. */
    interface Value { /** Read the value. */ method read() i32; }
    /** Own the integer independently of any interface view. */
    class Item implements Value {
      var number: i32;
      /** Store the supplied integer. */ init(number: i32) { this.number = number; }
      /** Return the stored integer. */ method read() i32 { return this.number; }
    }
    /** Return a view of storage borrowed from the caller. */
    function view(item: ref Item) ref Value { return item; }
    /** Keep the owner live across the returned view's use. */
    function main() i32 {
      var item = Item(42);
      var borrowed: ref Value = view(item);
      return borrowed.read();
    }
  )")),
            42);
}

/** Parent views preserve dispatch through defaults checked against concrete
 * fields. */
TEST(Tooling_Frontend_ClassPipeline, DispatchesInheritedInterfaceDefaults) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Require stored data and provide a default reader. */
    interface Base {
      var number: i32;
      /** Read the implementation's inherited field. */
      const method read() i32 { return this.number; }
    }
    /** Extend the parent with a default using its reader. */
    interface Child extends Base {
      /** Read the value twice. */
      const method twice() i32 { return this.read() * 2; }
    }
    /** Initialize the field required by both inherited defaults. */
    class Item implements Child {
      /** Store the initial value. */ init() { this.number = 21; }
    }
    /** Return the parent view without extending the borrowed owner's lifetime. */
    function parent(child: const ref Child) const ref Base { return child; }
    /** Exercise both the child and returned parent dispatch tables. */
    function main() i32 {
      var item = Item();
      var child: const ref Child = item;
      var base: const ref Base = parent(child);
      return child.twice() + base.read() - 21;
    }
  )")),
            42);
}

/** Generic contracts retain their concrete slots, inherited defaults and
 * receiver storage. */
TEST(Tooling_Frontend_ClassPipeline, SpecializesGenericInterface) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Require a reader for one selected value type. */
    interface Reader<T> { /** Read a value. */ const method read() T; }
    /** Forward the inherited reader through a default method. */
    interface Child<T> extends Reader<T> {
      /** Invoke the inherited operation on the concrete receiver. */
      const method forwarded() T { return this.read(); }
    }
    /** Store the value required by a concrete contract instance. */
    class Item<T> implements Child<T> {
      var value: T;
      /** Move the supplied value into storage. */ init(value: T) { this.value = value; }
      /** Return the stored value. */ const method read() T { return this.value; }
    }
    /** Dispatch through the specialized child contract. */
    function read(item: const ref Child<i32>) i32 { return item.forwarded(); }
    /** Preserve the selected integer specialization throughout dispatch. */
    function main() i32 { var item = Item<i32>(42); return read(item); }
  )")),
            42);
}

/** An inherited generic default specializes for the concrete class receiver. */
TEST(Tooling_Frontend_ClassPipeline, SpecializesInterfaceMethodDefault) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Supply a default with its own type parameter. */
    interface Base {
      /** Return the supplied value. */
      const method identity<T>(value: T) T { return value; }
    }
    /** Retain the inherited generic requirement. */
    interface Child extends Base {}
    /** Use the default without adding stored fields. */
    class Item implements Child { /** Initialize the empty value. */ init() {} }
    /** Request two independent method specializations. */
    function main() i32 {
      var item = Item();
      return item.identity<i32>(21) + item.identity<i64>(21);
    }
  )")),
            42);
}

/** A for-in loop evaluates the selected next method until its None result. */
TEST(Tooling_Frontend_ClassPipeline, IteratesThroughSelectedProtocol) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Represent either a yielded value or the end of iteration. */
    enum Option<T> { Some(T), None }
    /** Require the iteration step for a concrete container. */
    interface IIterator<T, C> {
      /** Yield the next value or report exhaustion. */
      method next(container: ref C) Option<T>;
    }
    /** Yield the integers from zero through six. */
    class Counter implements IIterator<i32, Counter> {
      var current: i32;
      /** Start at zero. */ init() { this.current = 0; }
      /** Advance the state after yielding one integer. */
      method next(container: ref Counter) Option<i32> {
        if (this.current == 7) { return Option.None; }
        var value = this.current;
        this.current += 1;
        return Option.Some(value);
      }
    }
    /** Consume the selected protocol without copying the iterator. */
    function main() i32 {
      var sum = 0;
      for (var value: i32 in Counter()) { sum += value; }
      return sum * 2;
    }
  )")),
            42);
}

/** Separate iterators retain their container and honor continue and break
 * targets. */
TEST(Tooling_Frontend_ClassPipeline, IteratesWithFactoryAndLoopExits) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Represent a yielded value or exhaustion. */
    enum Option<T> { Some(T), None }
    /** Require the selected next operation. */
    interface IIterator<T, C> { /** Advance the iterator. */ method next(container: ref C) Option<T>; }
    /** Require construction of an iterator. */
    interface IIterable<T, C> { /** Create an iterator. */ method iter() IIterator<T, C>; }
    /** Keep the upper bound alive while an independent iterator advances. */
    class Range implements IIterable<i32, Range> {
      var end: i32;
      /** Store the upper bound. */ init(end: i32) { this.end = end; }
      /** Start an independent cursor. */ method iter() Cursor { return Cursor(); }
    }
    /** Store only iteration progress. */
    class Cursor implements IIterator<i32, Range> {
      var current: i32;
      /** Start at zero. */ init() { this.current = 0; }
      /** Read the retained container before advancing. */
      method next(container: ref Range) Option<i32> {
        if (this.current == container.end) { return Option.None; }
        this.current += 1;
        return Option.Some(this.current);
      }
    }
    /** Continue and break inside payload bindings without losing the loop target. */
    function main() i32 {
      var sum = 0;
      for (var value: i32 in Range(10)) {
        if (value == 1) { continue; }
        if (value == 8) { break; }
        sum += value;
      }
      return sum + 15;
    }
  )")),
            42);
}

/** Environment-free lambdas retain their signature across storage and indirect
 * calls. */
TEST(Tooling_Frontend_ClassPipeline, CallsEnvironmentFreeLambda) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Invoke the supplied callable with one integer. */
    function apply(value: (i32) => i32) i32 { return value(21); }
    /** Create and pass a callable with no captured state. */
    function main() i32 {
      var twice = (value: i32) => i32 { return value * 2; };
      return apply(twice);
    }
  )")),
            42);
}

/** Returning an empty environment preserves the lambda value representation. */
TEST(Tooling_Frontend_ClassPipeline, ReturnsEnvironmentFreeLambda) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Return a callable whose lifetime does not depend on this activation. */
    function make() (i32) => i32 {
      return (value: i32) => i32 { return value + 1; };
    }
    /** Store the returned callable and invoke it after the factory returns. */
    function main() i32 { var next = make(); return next(41); }
  )")),
            42);
}

/** Implicit scalar captures read their saved value after the original changes.
 */
TEST(Tooling_Frontend_ClassPipeline, CapturesScalarValue) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Retain a scalar snapshot in an environment on this frame. */
    function main() i32 {
      var offset = 20;
      var add = (value: i32) => i32 { return value + offset; };
      offset = 99;
      return add(22);
    }
  )")),
            42);
}

/** A lambda cannot return the environment stored in its creator's activation.
 */
TEST(Tooling_Frontend_ClassPipeline, RejectsCapturedEnvironmentEscape) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Attempt to return a callable that retains this activation's environment. */
    function make() () => i32 {
      var value = 42;
      return () => i32 { return value; };
    }
    /** Attempt to invoke the escaped callable after its creator returns. */
    function main() i32 { var value = make(); return value(); }
  )"),
               std::exception);
}

/** Borrowed captures update their original storage through the closure
 * environment. */
TEST(Tooling_Frontend_ClassPipeline, CapturesMutableBorrow) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Invoke a frame-bound callable while its environment is alive. */
    function apply(value: <'_>(i32) => void) void { value(22); }
    /** Capture one scalar by reference and update it through a parameter call. */
    function main() i32 {
      var total = 20;
      var add = [ref total](value: i32) => void { total += value; };
      apply(add);
      return total;
    }
  )")),
            42);
}

/** Owned capture replacement shares cleanup state with the creating scope. */
TEST(Tooling_Frontend_ClassPipeline, ReplacesOwnedCaptureAcrossCalls) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var drops = 0;
    /** Record destruction of each acquired resource. */
    class Resource {
      var value: i32;
      /** Store the supplied value. */ init(value: i32) { this.value = value; }
      /** Count one release of this resource. */ deinit() { drops += 1; }
    }
    /** Replace a captured owner twice and release the final owner at scope exit. */
    function main() i32 {
      var result = 0;
      if (true) {
        var resource = Resource(1);
        var replace = [resource](value: i32) => i32 {
          resource = Resource(value);
          return resource.value;
        };
        result = replace(20) + replace(22);
        if (drops != 2) { return 1; }
      }
      if (drops != 3) { return 2; }
      return result;
    }
  )")),
            42);
}

/** Bound method values retain a receiver and use the closure call convention.
 */
TEST(Tooling_Frontend_ClassPipeline, CallsBoundMethodValue) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Store a running total for the bound operation. */
    class Counter {
      var total: i32;
      /** Start with the supplied total. */ init(total: i32) { this.total = total; }
      /** Add to this receiver and return the updated value. */
      public method add(value: i32) i32 { this.total += value; return this.total; }
    }
    /** Invoke a receiver-bound callable while the receiver remains alive. */
    function apply(value: <'_>(i32) => i32) i32 { return value(22); }
    /** Retain the selected method independently of immediate call syntax. */
    function main() i32 {
      var counter = Counter(20);
      var add = counter.add;
      return apply(add);
    }
  )")),
            42);
}

/** Explicit captured-field cleanup suppresses the creator's matching field
 * drop. */
TEST(Tooling_Frontend_ClassPipeline, ReleasesCapturedFieldOnce) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
var drops = 0;
/** Count resource releases. */
class Resource {
  /** Acquire a resource. */ init() {}
  /** Release a resource. */ deinit() { drops += 1; }
}
/** Own two resources. */
class Pair {
  var first: Resource;
  var second: Resource;
  /** Acquire both resources. */ init() { this.first = Resource(); this.second = Resource(); }
}
/** Release a captured field and then the remaining environment. */
function main() i32 {
  if (true) {
    var pair = Pair();
    var release = [pair]() => void { pair.first.deinit(); };
    release();
  }
  return drops;
}
)")),
            2);
}

/** Nested argument calls must preserve an earlier temporary receiver loan. */
TEST(Tooling_Frontend_ClassPipeline,
     PreservesTemporaryCallbackLoanAcrossArguments) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
/** A receiver borrowed by a temporary callable. */
class Counter {
  var total: i32;
  /** Initialize the total. */ init() { this.total = 0; }
  /** Change the total. */ method add(value: i32) i32 { this.total += value; return this.total; }
}
/** Invoke the callback after evaluating both arguments. */
function apply(callback: <'_>(i32) => i32, value: i32) i32 { return callback(value); }
/** Supply an unrelated nested call. */
function unrelated() i32 { return 1; }
/** Attempt mutation while the first argument holds the receiver loan. */
function main() i32 {
  var counter = Counter();
  return apply(counter.add, unrelated() + counter.add(41));
}
)"),
               std::exception);
}

/** Typed catches preserve the concrete payload across a family rethrow. */
TEST(Tooling_Frontend_ClassPipeline, RethrowsConcreteExceptionThroughFamily) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
/** Group related failures. */
exception Family {}
/** Retain a concrete member of the family. */
exception Failure extends Family { var code: i32; }
/** Raise a concrete payload. */
function fail() void throws { var error: Failure = {code: 42}; throw error; }
/** Rethrow the concrete record through its family view. */
function forward() void throws { try { fail(); } catch (error: Family) { throw error; } }
/** Read the original concrete payload. */
function main() i32 {
  try { forward(); } catch (error: Failure) { return error.code; }
  return 0;
}
)")),
            42);
}

/** Failed construction releases a field initialized in either branch exactly
 * once. */
TEST(Tooling_Frontend_ClassPipeline, UnwindsInitializedConstructorFields) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
var drops = 0;
/** Identify construction failure. */
exception Failure {}
/** Count destruction of a completed field. */
class Resource {
  /** Acquire the resource. */ init() {}
  /** Release the resource. */ deinit() { drops += 1; }
}
/** Fail after initializing a field in a nested scope. */
class Owner {
  var first: Resource;
  var second: Resource;
  /** Preserve cleanup of completed fields across branches. */
  init(flag: bool) throws {
    if (flag) { this.first = Resource(); } else { this.first = Resource(); }
    throw Failure();
  }
  /** Never destroy an incomplete owner. */ deinit() { drops += 100; }
}
/** Verify cleanup after a failed constructor call. */
function main() i32 {
  try { var owner = Owner(true); } catch { return drops * 42; }
  return 0;
}
)")),
            42);
}

/** An earlier owned payload remains live until every variant argument succeeds.
 */
TEST(Tooling_Frontend_ClassPipeline, ReleasesPendingEnumPayloadOnThrow) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    var drops = 0;
    /** Identify failure during payload evaluation. */ exception Failure {}
    /** Count one acquired resource. */
    class Resource {
      /** Acquire a resource. */ init() {}
      /** Release a resource. */ deinit() { drops += 1; }
    }
    /** Store an owner with a later computed scalar payload. */
    enum Value { Pair(Resource, i32) }
    /** Fail before the variant acquires its pending owner. */
    function fail() i32 throws { throw Failure(); }
    /** Observe cleanup of the first payload when the second raises. */
    function main() i32 {
      try { var value = Value.Pair(Resource(), fail()); }
      catch { return drops; }
      return 0;
    }
  )")),
            1);
}

/** Nested handlers preserve a shared trace view of the outer caught record. */
TEST(Tooling_Frontend_ClassPipeline, BorrowsExceptionTraceAcrossNestedCatch) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
/** Carry a small diagnostic. */
exception Failure { var code: i32; }
/** Retain a trace while a nested handler uses its own trace record. */
function main() i32 {
  try { var error: Failure = {code: 42}; throw error; }
  catch (error: Failure) {
    var frames: const ref array<u64> = _exception_trace_frames(error);
    var count = frames.dim(0);
    try { var nested: Failure = {code: 7}; throw nested; }
    catch (nested: Failure) {
      var status = _exception_trace_status<Failure>(nested);
      if (status > 4u32) { return 1; }
    }
    if (frames.dim(0) != count) { return 2; }
    return error.code;
  }
  return 0;
}
)")),
            42);
}

/** A trace view cannot escape the catch activation that stores its frames. */
TEST(Tooling_Frontend_ClassPipeline, RejectsExceptionTraceEscape) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
    /** Identify the caught failure. */ exception Failure {}
    /** Attempt to retain frames after the handler returns. */
    function escape() const ref array<u64> {
      try { throw Failure(); }
      catch (error: Failure) { return _exception_trace_frames(error); }
    }
    /** Keep the invalid function in the analyzed program. */
    function main() i32 { return 0; }
  )"),
               std::exception);
}

/** C calls receive the addresses selected by reference parameter contracts. */
TEST(Tooling_Frontend_ClassPipeline, PassesReferencesThroughCAbi) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
    /** Copy one scalar through the existing C runtime. */
    extern "C" function copy(destination: ref i32, source: const ref i32, bytes: u64) raw_ptr<i8> as "memcpy";
    /** Verify that the C call updates the original destination. */
    function main() i32 {
      var source = 42;
      var destination = 0;
      unsafe { copy(destination, source, 4u64); };
      return destination;
    }
  )")),
            42);
}

/** Borrowed array views retain the existing aggregate C calling convention. */
TEST(Tooling_Frontend_ClassPipeline, PassesTraceViewThroughCAbi) {
  auto driver = Driver::createForJIT();
  testing::internal::CaptureStderr();
  auto result = driver->executeString(R"(
    /** Send borrowed frame addresses to the existing runtime writer. */
    extern "C" function print_trace(frames: const ref array<u64>, status: u32) void as "sun_eh_print_trace";
    /** Report an empty trace with a bounded status. */
    function main() i32 {
      var frames: array<u64, 1> = [0u64];
      unsafe { print_trace(frames, 4u32); };
      return 42;
    }
  )");
  auto output = testing::internal::GetCapturedStderr();
  EXPECT_EQ(std::get<int32_t>(result), 42);
  EXPECT_NE(output.find("Exception trace"), std::string::npos);
}

/** Named worker functions use the existing thread trampoline and context ABI.
 */
TEST(Tooling_Frontend_ClassPipeline, SpawnsAndJoinsNamedWorker) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
/** Describe the runtime fields shared with the thread generator. */
module std.thread {
  /** Hold the running worker and its transferred result. */
  class ThreadContext {
    var func: raw_ptr<i8>;
    var env: raw_ptr<i8>;
    var result: raw_ptr<i8>;
    var tid: i64;
    var args: raw_ptr<i8>;
  }
}
/** Compute a scalar result on the worker. */
function worker(value: i32) i32 { return value + 22; }
/** Start and join a named callable through the explicit runtime operations. */
function main() i32 {
  var context = unsafe { _spawn<function (i32) i32>(worker, 20); };
  if (context == null) { return 1; }
  return unsafe { _thread_join<i32>(context); };
}
)")),
            42);
}

/** Opaque compound results retain the lifetime of their callback arguments. */
TEST(Tooling_Frontend_ClassPipeline, RejectsOpaqueCallbackHandleEscape) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
/** Represent a handle whose callback storage is hidden behind its API. */
class Handle { var token: i32; }
/** Return an opaque handle associated with the supplied callback. */
function wrap(callback: <'_>() => i32) Handle { var handle: Handle = { token: callback() }; return handle; }
/** Attempt to return a handle tied to this frame's callback environment. */
function escape() Handle {
  var value = 42;
  var handle = wrap([ref value]() => i32 { return value; });
  return handle;
}
/** Force checking of the escaping factory. */
function main() i32 { var handle = escape(); return handle.token; }
)"),
               std::exception);
}

/** A transferred worker argument and result each retain one cleanup owner. */
TEST(Tooling_Frontend_ClassPipeline, TransfersOwnedThreadResult) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
/** Describe the runtime fields shared with the thread generator. */
module std.thread {
  /** Hold the running worker and its transferred result. */
  class ThreadContext {
    var func: raw_ptr<i8>; var env: raw_ptr<i8>; var result: raw_ptr<i8>;
    var tid: i64; var args: raw_ptr<i8>;
  }
}
var drops = 0;
/** Own a value whose destructor records release. */
class Resource {
  var value: i32;
  /** Acquire the supplied value. */ init(value: i32) { this.value = value; }
  /** Record release after the worker has joined. */ deinit() { drops += 1; }
}
/** Transfer ownership unchanged through the worker. */
function worker(value: Resource) Resource { return value; }
/** Join one result and discard another through the runtime cleanup operation. */
function main() i32 {
  if (true) {
    var context = unsafe { _spawn<function (Resource) Resource>(worker, Resource(40)); };
    if (context == null) { return 1; }
    var result = unsafe { _thread_join<Resource>(context); };
    if (result.value != 40) { return 2; }
  }
  var context = unsafe { _spawn<function (Resource) Resource>(worker, Resource(2)); };
  if (context == null) { return 3; }
  unsafe { _thread_join_drop<Resource>(context); };
  return drops + 40;
}
)")),
            42);
}

/** Foreign function values preserve the selected C ABI behind an indirect call.
 */
TEST(Tooling_Frontend_ClassPipeline, CallsForeignFunctionValue) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
/** Compute an absolute value using the platform C library. */
extern "C" function absolute(value: i32) i32 as "abs";
/** Invoke the selected foreign function through a local callable. */
function main() i32 {
  var selected = absolute;
  return unsafe { selected(-42); };
}
)")),
            42);
}

/** Taking a foreign callable value must preserve its unsafe-call requirement.
 */
TEST(Tooling_Frontend_ClassPipeline, RejectsSafeForeignFunctionAliasCall) {
  auto driver = Driver::createForJIT();
  EXPECT_THROW(driver->executeString(R"(
/** Compute an absolute value using the platform C library. */
extern "C" function absolute(value: i32) i32 as "abs";
/** Attempt to erase the foreign boundary by storing the callable locally. */
function main() i32 { var selected = absolute; return selected(-42); }
)"),
               std::exception);
}

/** Aggregate C results use the same ABI conversion for direct and indirect
 * calls. */
TEST(Tooling_Frontend_ClassPipeline, ReturnsForeignAggregateThroughCallable) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
/** Match the C library's quotient and remainder record. */
class Division { var quotient: i32; var remainder: i32; }
/** Return the quotient and remainder of integer division. */
extern "C" function divide(numerator: i32, denominator: i32) Division as "div";
/** Compare a direct C aggregate return with a selected callable return. */
function main() i32 {
  var first = unsafe { divide(82, 2); };
  var selected = divide;
  var second = unsafe { selected(3, 2); };
  return first.quotient + second.remainder;
}
)")),
            42);
}

/** Owning interface upcasts transfer dispatch and cleanup together. */
TEST(Tooling_Frontend_ClassPipeline, MovesOwnedInterfaceThroughUpcast) {
  auto driver = Driver::createForJIT();
  EXPECT_EQ(std::get<int32_t>(driver->executeString(R"(
var drops = 0;
/** Expose a readable erased value. */
interface Value { /** Read the value. */ public const method read() i32; }
/** Add a more specific contract with the same operation. */
interface Child extends Value {}
/** Provide a concrete receiver in stable global storage. */
class Item implements Child {
  var value: i32;
  /** Read the stored value. */ public const method read() i32 { return this.value; }
}
var item: Item = { value: 41 };
/** Record release of the explicit ownership token without freeing global storage. */
function release(owner: raw_ptr<Item>) void { drops += 1; }
/** Produce an owner using the explicit runtime ownership operation. */
function make() Child {
  return unsafe { _create_interface<Child>(_address_of<Item>(item), _address_of<Item>(item), release); };
}
/** Transfer an owning child handle to its ancestor contract. */
function widen(value: Child) Value { return value; }
/** Check dispatch after the move and exactly one release at scope exit. */
function main() i32 {
  var result = 0;
  if (true) {
    var child = make();
    var parent = widen(child);
    result = parent.read();
  }
  return result + drops;
}
)")),
            42);
}

}  // namespace
