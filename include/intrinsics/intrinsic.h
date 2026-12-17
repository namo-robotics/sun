/** @file Compiler intrinsic identities and language-level safety rules. */
#pragma once

#include <optional>
#include <string>
#include <vector>

/** Defines compiler operations independently of syntax and target lowering. */
namespace sun::intrinsics {

/**
 * Intrinsic function identifiers
 * Generic intrinsics take a type argument: _sizeof&lt;T&gt;(),
 * _load&lt;T&gt;(ptr, idx) Non-generic intrinsics are called like regular
 * functions: _malloc(size)
 */
enum class Intrinsic {
  None,   // Not an intrinsic
  Panic,  // Report an unrecoverable failure and terminate without cleanup.
  ReportStackTrace,
  ReportException,
  ReportUnhandledException,
  ExceptionTraceFrames,
  ExceptionTraceStatus,

  // =========================================================================
  // Generic intrinsics (require type argument)
  // =========================================================================
  AlignedAlloc,
  AlignmentPadding,  // Bytes needed to align a raw address for a type
  CreateInterface,   // Internal allocator ownership transfer
  Alignof,           // _alignof<T>() -> i64
  AlignedMalloc,     // _aligned_malloc<T>(bytes) -> raw_ptr<u8>
  AssertCLayout,     // _assert_c_layout<T>(size, alignment, offsets...)
  AssertCTarget,     // _assert_c_target(triple)
  Sizeof,            // _sizeof<T>() -> i64
  Init,              // _init<T>(ptr, args...) -> void
  Load,              // _load<T>(ptr, index) -> T
  Store,             // _store<T>(ptr, index, value) -> void
  PtrAsRaw,          // _ptr_as_raw<T>(ptr<T>) -> raw_ptr<T>
  Is,                // _is<T>(value) -> bool (compile-time type check)
  AddressOf,         // _address_of<T>(ref T) -> raw_ptr<T>
  ToRef,             // _to_ref<T>(raw_ptr<T>) -> ref T (unsafe dereference)
  Deinit,            // _deinit<T>(raw_ptr<T>) -> void (call T.deinit if exists)
  EnumFromInt,       // _enum_from_int<T>(integer) -> std.Option<T>
  Convert,           // _convert<T>(numeric) -> T (explicit numeric conversion:
                     // trunc / extend / int<->float)
  Bitcast,           // _bitcast<T>(value) -> T (same-size bit reinterpretation,
                     // e.g. f32 <-> u32, f64 <-> u64)

  // Thread intrinsics. The pthread trampoline is built per lambda signature,
  // which cannot be written in Sun (pthread_create wants ptr(*)(ptr), Sun
  // lambdas use the fat-pointer ABI), so stdlib std.thread forwards to these.
  Spawn,           // _spawn<F>(fn, args...) -> raw_ptr<ThreadContext>
  ThreadJoin,      // _thread_join<T>(ctx) -> T (takes the thread's result)
  ThreadJoinDrop,  // _thread_join_drop<T>(ctx) -> void (drops it instead)

  // =========================================================================
  // Memory intrinsics
  // =========================================================================
  LoadI64,    // _load_i64(ptr, index) -> i64
  StoreI64,   // _store_i64(ptr, index, value) -> void
  Malloc,     // _malloc(size) -> raw_ptr<i8>
  Free,       // _free(ptr) -> void
  Memcpy,     // _memcpy(dst, src, len) -> void
  Memmove,    // _memmove(dst, src, len) -> void
  Memset,     // _memset(dst, value, len) -> void
  PtrOffset,  // _ptr_offset(ptr, byte_offset) -> raw_ptr

  // =========================================================================
  // Print intrinsics
  // =========================================================================
  PrintI32,      // _print_i32(value) -> void
  PrintI64,      // _print_i64(value) -> void
  PrintU64,      // _print_u64(value) -> void
  PrintF64,      // _print_f64(value) -> void
  PrintNewline,  // _print_newline() -> void
  PrintBytes,    // _print_bytes(ptr, len) -> void
  PrintChar,     // _print_char(scalar) -> void (writes UTF-8)
  PrintlnStr,    // _println_str(str) -> void

  // =========================================================================
  // Atomic intrinsics
  // =========================================================================
  AtomicCmpxchgI32,  // _atomic_cmpxchg_i32(ptr, expected, desired) -> old_value
  AtomicStoreI32,    // _atomic_store_i32(ptr, value) -> void
  SignalState,       // _signal_state() -> raw_ptr<u8> (process-lifetime handler
                     // state)
  SignalHandler,     // _signal_handler() -> raw_ptr<u8> (native C entrypoint)
  AtomicLoadI32,     // _atomic_load_i32(ptr) -> i32
  AtomicFetchAddI32,  // _atomic_fetch_add_i32(ptr, delta) -> old_value
  AtomicFetchSubI32,  // _atomic_fetch_sub_i32(ptr, delta) -> old_value
  AtomicCmpxchgI64,  // _atomic_cmpxchg_i64(ptr, expected, desired) -> old_value
  AtomicStoreI64,    // _atomic_store_i64(ptr, value) -> void
  AtomicLoadI64,     // _atomic_load_i64(ptr) -> i64
  AtomicFetchAddI64,  // _atomic_fetch_add_i64(ptr, delta) -> old_value
  AtomicFetchSubI64,  // _atomic_fetch_sub_i64(ptr, delta) -> old_value
  AtomicCmpxchgU64,  // _atomic_cmpxchg_u64(ptr, expected, desired) -> old_value
  AtomicStoreU64,    // _atomic_store_u64(ptr, value) -> void
  AtomicLoadU64,     // _atomic_load_u64(ptr) -> u64
  AtomicFetchAddU64,   // _atomic_fetch_add_u64(ptr, delta) -> old_value
  AtomicFetchSubU64,   // _atomic_fetch_sub_u64(ptr, delta) -> old_value
  AtomicFenceAcquire,  // _atomic_fence_acquire() -> void
  AtomicFenceRelease,  // _atomic_fence_release() -> void

  // Futex intrinsics (Linux-specific thread synchronization)
  FutexWait,  // _futex_wait(ptr, expected) -> void
  FutexWake,  // _futex_wake(ptr) -> void

  // =========================================================================
  // Bit intrinsics (wide multiply, leading/trailing zero counts)
  // =========================================================================
  CpuAvx2Fma,
  GemmTileAvx2Fma,
  GemmBlockAvx2Fma,
  StackAlloc,
  SimdF32x4Copy,
  SimdF32x4Splat,
  SimdF32x4Add,
  SimdF32x4Sub,
  SimdF32x4Mul,
  SimdF32x4Fma,
  SimdF32x4MulAdd,
  SimdF32x8Copy,
  SimdF32x8Splat,
  SimdF32x8Add,
  SimdF32x8Sub,
  SimdF32x8Mul,
  SimdF32x8Fma,
  SimdF32x8MulAdd,
  MulHiU64,  // _mul_hi_u64(a, b) -> u64 (high 64 bits of the 128-bit product)
  CtlzU64,   // _ctlz_u64(x) -> u64 (leading zero bits; 64 for 0)
  CttzU64,   // _cttz_u64(x) -> u64 (trailing zero bits; 64 for 0)
  BswapU16,  // _bswap_u16(x) -> u16 (bytes reversed)
  BswapU32,  // _bswap_u32(x) -> u32 (bytes reversed)
  BswapU64,  // _bswap_u64(x) -> u64 (bytes reversed)

  // =========================================================================
  // Target intrinsics (compile-time facts about the compilation target)
  // =========================================================================
  TargetIs,  // _target_is("macos") -> bool (folds to a constant; branches on
             // it keep only the live side, so per-OS code costs nothing and
             // may call externs the other targets lack)

  // =========================================================================
  // File I/O intrinsics (libc calls)
  // =========================================================================
  FileOpen,   // __file_open(path, flags) -> i32
  FileClose,  // __file_close(fd) -> i32
  FileWrite,  // __file_write(fd, data) -> i32
  FileRead,   // __file_read(fd, size) -> raw_ptr<i8>
  Lseek,      // __lseek(fd, offset, whence) -> i64
  Fstat,      // __fstat(fd, stat_buf) -> i32
  Fsync,      // __fsync(fd) -> i32
  Ftruncate,  // __ftruncate(fd, length) -> i32
  Unlink,     // __unlink(path) -> i32
  Rename,     // __rename(old_path, new_path) -> i32
  Mkdir,      // __mkdir(path, mode) -> i32
  Rmdir,      // __rmdir(path) -> i32
  Write,      // __write(fd, buf, len) -> i64
  Read,       // __read(fd, buf, len) -> i64

  // =========================================================================
  // Network intrinsics (libc calls)
  // =========================================================================
  Socket,      // __socket(domain, type, protocol) -> i32
  Bind,        // __bind(fd, addr, addrlen) -> i32
  Listen,      // __listen(fd, backlog) -> i32
  Accept,      // __accept(fd, addr, addrlen) -> i32
  Connect,     // __connect(fd, addr, addrlen) -> i32
  Send,        // __send(fd, buf, len, flags) -> i64
  Recv,        // __recv(fd, buf, len, flags) -> i64
  Shutdown,    // __shutdown(fd, how) -> i32
  SetSockOpt,  // __setsockopt(fd, level, opt, val, len) -> i32
  GetSockOpt,  // __getsockopt(fd, level, opt, val, len) -> i32
  /** Native IPv4 helpers with explicit scalar and pointer operands. */
  BindIPv4,
  ConnectIPv4,
  AcceptFd,
  SendToIPv4,
  RecvFromIPv4,
  GetSockNameIPv4,

};

/** Report whether an operation uses the fixed-width integer bit generators. */
inline bool isBitIntrinsic(Intrinsic operation) {
  switch (operation) {
    case Intrinsic::MulHiU64:
    case Intrinsic::CtlzU64:
    case Intrinsic::CttzU64:
    case Intrinsic::BswapU16:
    case Intrinsic::BswapU32:
    case Intrinsic::BswapU64:
      return true;
    default:
      return false;
  }
}

/** Report whether an operation uses the raw-memory and allocation generators.
 */
inline bool isMemoryIntrinsic(Intrinsic operation) {
  switch (operation) {
    case Intrinsic::Malloc:
    case Intrinsic::Free:
    case Intrinsic::Memcpy:
    case Intrinsic::Memmove:
    case Intrinsic::Memset:
    case Intrinsic::PtrOffset:
    case Intrinsic::LoadI64:
    case Intrinsic::StoreI64:
    case Intrinsic::AlignedAlloc:
    case Intrinsic::AlignmentPadding:
      return true;
    default:
      return false;
  }
}

/** Report whether an operation writes through the existing output helpers. */
inline bool isPrintIntrinsic(Intrinsic operation) {
  switch (operation) {
    case Intrinsic::PrintI32:
    case Intrinsic::PrintI64:
    case Intrinsic::PrintU64:
    case Intrinsic::PrintF64:
    case Intrinsic::PrintNewline:
    case Intrinsic::PrintBytes:
    case Intrinsic::PrintChar:
    case Intrinsic::PrintlnStr:
      return true;
    default:
      return false;
  }
}

/** Identify the memory-ordering operation selected for an atomic builtin. */
enum class AtomicOperation {
  Load,
  Store,
  CompareExchange,
  Add,
  Subtract,
  AcquireFence,
  ReleaseFence,
  Wait,
  Wake
};

/** Describe an atomic builtin independently of source spelling and LLVM.
 * For example, an unsigned fetch-add has Add, width 64, and signedValues false.
 */
struct AtomicIntrinsic {
  AtomicOperation operation;
  unsigned bitWidth;
  bool signedValues;
};

/** Return the selected atomic operation and representation, when applicable. */
inline std::optional<AtomicIntrinsic> atomicIntrinsic(Intrinsic intrinsic) {
  switch (intrinsic) {
    case Intrinsic::AtomicLoadI32:
      return AtomicIntrinsic{AtomicOperation::Load, 32, true};
    case Intrinsic::AtomicStoreI32:
      return AtomicIntrinsic{AtomicOperation::Store, 32, true};
    case Intrinsic::AtomicCmpxchgI32:
      return AtomicIntrinsic{AtomicOperation::CompareExchange, 32, true};
    case Intrinsic::AtomicFetchAddI32:
      return AtomicIntrinsic{AtomicOperation::Add, 32, true};
    case Intrinsic::AtomicFetchSubI32:
      return AtomicIntrinsic{AtomicOperation::Subtract, 32, true};
    case Intrinsic::AtomicLoadI64:
      return AtomicIntrinsic{AtomicOperation::Load, 64, true};
    case Intrinsic::AtomicStoreI64:
      return AtomicIntrinsic{AtomicOperation::Store, 64, true};
    case Intrinsic::AtomicCmpxchgI64:
      return AtomicIntrinsic{AtomicOperation::CompareExchange, 64, true};
    case Intrinsic::AtomicFetchAddI64:
      return AtomicIntrinsic{AtomicOperation::Add, 64, true};
    case Intrinsic::AtomicFetchSubI64:
      return AtomicIntrinsic{AtomicOperation::Subtract, 64, true};
    case Intrinsic::AtomicLoadU64:
      return AtomicIntrinsic{AtomicOperation::Load, 64, false};
    case Intrinsic::AtomicStoreU64:
      return AtomicIntrinsic{AtomicOperation::Store, 64, false};
    case Intrinsic::AtomicCmpxchgU64:
      return AtomicIntrinsic{AtomicOperation::CompareExchange, 64, false};
    case Intrinsic::AtomicFetchAddU64:
      return AtomicIntrinsic{AtomicOperation::Add, 64, false};
    case Intrinsic::AtomicFetchSubU64:
      return AtomicIntrinsic{AtomicOperation::Subtract, 64, false};
    case Intrinsic::AtomicFenceAcquire:
      return AtomicIntrinsic{AtomicOperation::AcquireFence, 0, true};
    case Intrinsic::AtomicFenceRelease:
      return AtomicIntrinsic{AtomicOperation::ReleaseFence, 0, true};
    case Intrinsic::FutexWait:
      return AtomicIntrinsic{AtomicOperation::Wait, 32, true};
    case Intrinsic::FutexWake:
      return AtomicIntrinsic{AtomicOperation::Wake, 32, true};
    default:
      return std::nullopt;
  }
}

/** Describe scalar and pointer representations accepted by native IO helpers.
 */
enum class IntrinsicValueKind {
  Void,
  Bool,
  F32,
  I32,
  I64,
  RawI8,
  RawU8,
  RawI32,
  RawF32,
  StaticU8
};

/** A fixed builtin's checked signature, independent of syntax and target ABI.
 * For example, closing a descriptor takes I32 and returns I32.
 */
struct IntrinsicSignature {
  IntrinsicValueKind result;
  std::vector<IntrinsicValueKind> parameters;
};

/** Return the declared signature for a fixed scalar or pointer builtin. */
inline std::optional<IntrinsicSignature> fixedIntrinsicSignature(
    Intrinsic operation) {
  /** Keep signature entries compact while retaining explicit representation
   * kinds. */
  using V = IntrinsicValueKind;
  switch (operation) {
    case Intrinsic::Accept:
      return IntrinsicSignature{V::I32, {V::I32, V::RawU8, V::RawI32}};
    case Intrinsic::AcceptFd:
      return IntrinsicSignature{V::I32, {V::I32}};
    case Intrinsic::Bind:
      return IntrinsicSignature{V::I32, {V::I32, V::RawU8, V::I32}};
    case Intrinsic::BindIPv4:
      return IntrinsicSignature{V::I32, {V::I32, V::I32, V::I32}};
    case Intrinsic::Connect:
      return IntrinsicSignature{V::I32, {V::I32, V::RawU8, V::I32}};
    case Intrinsic::ConnectIPv4:
      return IntrinsicSignature{V::I32, {V::I32, V::I32, V::I32}};
    case Intrinsic::FileClose:
      return IntrinsicSignature{V::I32, {V::I32}};
    case Intrinsic::FileOpen:
      return IntrinsicSignature{V::I32, {V::StaticU8, V::I32}};
    case Intrinsic::FileRead:
      return IntrinsicSignature{V::RawI8, {V::I32, V::I32}};
    case Intrinsic::FileWrite:
      return IntrinsicSignature{V::I32, {V::I32, V::StaticU8}};
    case Intrinsic::Fstat:
      return IntrinsicSignature{V::I32, {V::I32, V::RawI8}};
    case Intrinsic::Fsync:
      return IntrinsicSignature{V::I32, {V::I32}};
    case Intrinsic::Ftruncate:
      return IntrinsicSignature{V::I32, {V::I32, V::I64}};
    case Intrinsic::GetSockNameIPv4:
      return IntrinsicSignature{V::I32, {V::I32, V::RawI32, V::RawI32}};
    case Intrinsic::GetSockOpt:
      return IntrinsicSignature{V::I32,
                                {V::I32, V::I32, V::I32, V::RawU8, V::RawI32}};
    case Intrinsic::Listen:
      return IntrinsicSignature{V::I32, {V::I32, V::I32}};
    case Intrinsic::Lseek:
      return IntrinsicSignature{V::I64, {V::I32, V::I64, V::I32}};
    case Intrinsic::Mkdir:
      return IntrinsicSignature{V::I32, {V::StaticU8, V::I32}};
    case Intrinsic::Read:
      return IntrinsicSignature{V::I64, {V::I32, V::RawU8, V::I64}};
    case Intrinsic::Recv:
      return IntrinsicSignature{V::I64, {V::I32, V::RawU8, V::I64, V::I32}};
    case Intrinsic::RecvFromIPv4:
      return IntrinsicSignature{
          V::I64, {V::I32, V::RawU8, V::I64, V::I32, V::RawI32, V::RawI32}};
    case Intrinsic::Rename:
      return IntrinsicSignature{V::I32, {V::StaticU8, V::StaticU8}};
    case Intrinsic::Rmdir:
      return IntrinsicSignature{V::I32, {V::StaticU8}};
    case Intrinsic::Send:
      return IntrinsicSignature{V::I64, {V::I32, V::RawU8, V::I64, V::I32}};
    case Intrinsic::SendToIPv4:
      return IntrinsicSignature{
          V::I64, {V::I32, V::RawU8, V::I64, V::I32, V::I32, V::I32}};
    case Intrinsic::SetSockOpt:
      return IntrinsicSignature{V::I32,
                                {V::I32, V::I32, V::I32, V::RawU8, V::I32}};
    case Intrinsic::Shutdown:
      return IntrinsicSignature{V::I32, {V::I32, V::I32}};
    case Intrinsic::Socket:
      return IntrinsicSignature{V::I32, {V::I32, V::I32, V::I32}};
    case Intrinsic::Unlink:
      return IntrinsicSignature{V::I32, {V::StaticU8}};
    case Intrinsic::Write:
      return IntrinsicSignature{V::I64, {V::I32, V::RawU8, V::I64}};
    case Intrinsic::SignalState:
      return IntrinsicSignature{V::RawU8, {}};
    case Intrinsic::SignalHandler:
      return IntrinsicSignature{V::RawU8, {}};
    case Intrinsic::CpuAvx2Fma:
      return IntrinsicSignature{V::Bool, {}};
    case Intrinsic::StackAlloc:
      return IntrinsicSignature{V::RawU8, {V::I64}};
    case Intrinsic::TargetIs:
      return IntrinsicSignature{V::Bool, {V::StaticU8}};
    case Intrinsic::AssertCTarget:
    case Intrinsic::Panic:
      return IntrinsicSignature{V::Void, {V::StaticU8}};
    case Intrinsic::GemmTileAvx2Fma:
      return IntrinsicSignature{
          V::Void, {V::RawU8, V::RawU8, V::RawU8, V::I64, V::I64, V::F32}};
    case Intrinsic::GemmBlockAvx2Fma:
      return IntrinsicSignature{V::Void,
                                {V::RawU8, V::RawU8, V::RawU8, V::I64, V::I64,
                                 V::F32, V::I64, V::I64}};
    case Intrinsic::SimdF32x4Copy:
      return IntrinsicSignature{V::Void, {V::RawF32, V::RawF32}};
    case Intrinsic::SimdF32x4Splat:
      return IntrinsicSignature{V::Void, {V::RawF32, V::F32}};
    case Intrinsic::SimdF32x4Add:
      return IntrinsicSignature{V::Void, {V::RawF32, V::RawF32, V::RawF32}};
    case Intrinsic::SimdF32x4Sub:
      return IntrinsicSignature{V::Void, {V::RawF32, V::RawF32, V::RawF32}};
    case Intrinsic::SimdF32x4Mul:
      return IntrinsicSignature{V::Void, {V::RawF32, V::RawF32, V::RawF32}};
    case Intrinsic::SimdF32x4Fma:
      return IntrinsicSignature{V::Void,
                                {V::RawF32, V::RawF32, V::RawF32, V::RawF32}};
    case Intrinsic::SimdF32x4MulAdd:
      return IntrinsicSignature{V::Void,
                                {V::RawF32, V::RawF32, V::RawF32, V::RawF32}};
    case Intrinsic::SimdF32x8Copy:
      return IntrinsicSignature{V::Void, {V::RawF32, V::RawF32}};
    case Intrinsic::SimdF32x8Splat:
      return IntrinsicSignature{V::Void, {V::RawF32, V::F32}};
    case Intrinsic::SimdF32x8Add:
      return IntrinsicSignature{V::Void, {V::RawF32, V::RawF32, V::RawF32}};
    case Intrinsic::SimdF32x8Sub:
      return IntrinsicSignature{V::Void, {V::RawF32, V::RawF32, V::RawF32}};
    case Intrinsic::SimdF32x8Mul:
      return IntrinsicSignature{V::Void, {V::RawF32, V::RawF32, V::RawF32}};
    case Intrinsic::SimdF32x8Fma:
      return IntrinsicSignature{V::Void,
                                {V::RawF32, V::RawF32, V::RawF32, V::RawF32}};
    case Intrinsic::SimdF32x8MulAdd:
      return IntrinsicSignature{V::Void,
                                {V::RawF32, V::RawF32, V::RawF32, V::RawF32}};
    default:
      return std::nullopt;
  }
}

/** Recognize target predicate names without selecting the compilation target.
 */
inline bool isTargetPredicate(const std::string& name) {
  return name == "linux" || name == "macos" || name == "windows" ||
         name == "x86_64" || name == "aarch64";
}

/** Recognize reporting and borrowed metadata operations handled by exception
 * generation. */
inline bool isExceptionIntrinsic(Intrinsic operation) {
  return operation == Intrinsic::ReportStackTrace ||
         operation == Intrinsic::ReportException ||
         operation == Intrinsic::ReportUnhandledException ||
         operation == Intrinsic::ExceptionTraceFrames ||
         operation == Intrinsic::ExceptionTraceStatus;
}

/** Report whether an ordinary intrinsic has migrated semantic consumers. */
inline bool hasSemanticIntrinsic(Intrinsic operation) {
  return isExceptionIntrinsic(operation) || isBitIntrinsic(operation) ||
         isMemoryIntrinsic(operation) || isPrintIntrinsic(operation) ||
         atomicIntrinsic(operation).has_value() ||
         fixedIntrinsicSignature(operation).has_value();
}

/**
 * Convert intrinsic function name to enum
 * Returns Intrinsic::None if not recognized
 */
inline Intrinsic getIntrinsic(const std::string& name) {
  if (name == "_panic") {
    return Intrinsic::Panic;
  }
  if (name == "_report_stack_trace") {
    return Intrinsic::ReportStackTrace;
  }
  if (name == "_report_exception") {
    return Intrinsic::ReportException;
  }
  if (name == "_report_unhandled_exception") {
    return Intrinsic::ReportUnhandledException;
  }
  if (name == "_exception_trace_frames") {
    return Intrinsic::ExceptionTraceFrames;
  }
  if (name == "_exception_trace_status") {
    return Intrinsic::ExceptionTraceStatus;
  }
  if (name == "__bind_ipv4") {
    return Intrinsic::BindIPv4;
  }
  if (name == "__connect_ipv4") {
    return Intrinsic::ConnectIPv4;
  }
  if (name == "__accept_fd") {
    return Intrinsic::AcceptFd;
  }
  if (name == "__sendto_ipv4") {
    return Intrinsic::SendToIPv4;
  }
  if (name == "__recvfrom_ipv4") {
    return Intrinsic::RecvFromIPv4;
  }
  if (name == "__getsockname_ipv4") {
    return Intrinsic::GetSockNameIPv4;
  }
  // -------------------------------------------------------------------------
  // Generic intrinsics
  // -------------------------------------------------------------------------
  if (name == "_alignof") {
    return Intrinsic::Alignof;
  }
  if (name == "_aligned_alloc") {
    return Intrinsic::AlignedAlloc;
  }
  if (name == "_alignment_padding") {
    return Intrinsic::AlignmentPadding;
  }
  if (name == "_create_interface") {
    return Intrinsic::CreateInterface;
  }
  if (name == "_aligned_malloc") {
    return Intrinsic::AlignedMalloc;
  }
  if (name == "_assert_c_layout") {
    return Intrinsic::AssertCLayout;
  }
  if (name == "_assert_c_target") {
    return Intrinsic::AssertCTarget;
  }
  if (name == "_sizeof") {
    return Intrinsic::Sizeof;
  }
  if (name == "_init") {
    return Intrinsic::Init;
  }
  if (name == "_load") {
    return Intrinsic::Load;
  }
  if (name == "_store") {
    return Intrinsic::Store;
  }
  if (name == "_ptr_as_raw") {
    return Intrinsic::PtrAsRaw;
  }
  if (name == "_is") {
    return Intrinsic::Is;
  }
  if (name == "_address_of") {
    return Intrinsic::AddressOf;
  }
  if (name == "_to_ref") {
    return Intrinsic::ToRef;
  }
  if (name == "_deinit") {
    return Intrinsic::Deinit;
  }
  if (name == "_enum_from_int") {
    return Intrinsic::EnumFromInt;
  }
  if (name == "_convert") {
    return Intrinsic::Convert;
  }
  if (name == "_bitcast") {
    return Intrinsic::Bitcast;
  }
  if (name == "_spawn") {
    return Intrinsic::Spawn;
  }
  if (name == "_thread_join") {
    return Intrinsic::ThreadJoin;
  }
  if (name == "_thread_join_drop") {
    return Intrinsic::ThreadJoinDrop;
  }

  // -------------------------------------------------------------------------
  // Memory intrinsics
  // -------------------------------------------------------------------------
  if (name == "_load_i64") {
    return Intrinsic::LoadI64;
  }
  if (name == "_store_i64") {
    return Intrinsic::StoreI64;
  }
  if (name == "_malloc") {
    return Intrinsic::Malloc;
  }
  if (name == "_free") {
    return Intrinsic::Free;
  }
  if (name == "_memcpy") {
    return Intrinsic::Memcpy;
  }
  if (name == "_memmove") {
    return Intrinsic::Memmove;
  }
  if (name == "_memset") {
    return Intrinsic::Memset;
  }
  if (name == "_ptr_offset") {
    return Intrinsic::PtrOffset;
  }

  // -------------------------------------------------------------------------
  // Print intrinsics
  // -------------------------------------------------------------------------
  if (name == "_print_i32") {
    return Intrinsic::PrintI32;
  }
  if (name == "_print_i64") {
    return Intrinsic::PrintI64;
  }
  if (name == "_print_u64") {
    return Intrinsic::PrintU64;
  }
  if (name == "_print_f64") {
    return Intrinsic::PrintF64;
  }
  if (name == "_print_newline") {
    return Intrinsic::PrintNewline;
  }
  if (name == "_print_bytes") {
    return Intrinsic::PrintBytes;
  }
  if (name == "_print_char") {
    return Intrinsic::PrintChar;
  }
  if (name == "_println_str") {
    return Intrinsic::PrintlnStr;
  }

  // -------------------------------------------------------------------------
  // Atomic intrinsics
  // -------------------------------------------------------------------------
  if (name == "_atomic_cmpxchg_i32") {
    return Intrinsic::AtomicCmpxchgI32;
  }
  if (name == "_atomic_store_i32") {
    return Intrinsic::AtomicStoreI32;
  }
  if (name == "_signal_state") {
    return Intrinsic::SignalState;
  }
  if (name == "_signal_handler") {
    return Intrinsic::SignalHandler;
  }
  if (name == "_atomic_load_i32") {
    return Intrinsic::AtomicLoadI32;
  }
  if (name == "_atomic_fetch_add_i32") {
    return Intrinsic::AtomicFetchAddI32;
  }
  if (name == "_atomic_fetch_sub_i32") {
    return Intrinsic::AtomicFetchSubI32;
  }
  if (name == "_atomic_cmpxchg_i64") {
    return Intrinsic::AtomicCmpxchgI64;
  }
  if (name == "_atomic_store_i64") {
    return Intrinsic::AtomicStoreI64;
  }
  if (name == "_atomic_load_i64") {
    return Intrinsic::AtomicLoadI64;
  }
  if (name == "_atomic_fetch_add_i64") {
    return Intrinsic::AtomicFetchAddI64;
  }
  if (name == "_atomic_fetch_sub_i64") {
    return Intrinsic::AtomicFetchSubI64;
  }
  if (name == "_atomic_cmpxchg_u64") {
    return Intrinsic::AtomicCmpxchgU64;
  }
  if (name == "_atomic_store_u64") {
    return Intrinsic::AtomicStoreU64;
  }
  if (name == "_atomic_load_u64") {
    return Intrinsic::AtomicLoadU64;
  }
  if (name == "_atomic_fetch_add_u64") {
    return Intrinsic::AtomicFetchAddU64;
  }
  if (name == "_atomic_fetch_sub_u64") {
    return Intrinsic::AtomicFetchSubU64;
  }
  if (name == "_atomic_fence_acquire") {
    return Intrinsic::AtomicFenceAcquire;
  }
  if (name == "_atomic_fence_release") {
    return Intrinsic::AtomicFenceRelease;
  }

  // Futex intrinsics
  if (name == "_futex_wait") {
    return Intrinsic::FutexWait;
  }
  if (name == "_futex_wake") {
    return Intrinsic::FutexWake;
  }

  // Bit intrinsics
  if (name == "_stack_alloc") {
    return Intrinsic::StackAlloc;
  }
  if (name == "_cpu_avx2_fma") {
    return Intrinsic::CpuAvx2Fma;
  }
  if (name == "_gemm_block_avx2_fma") {
    return Intrinsic::GemmBlockAvx2Fma;
  }
  if (name == "_gemm_tile_avx2_fma") {
    return Intrinsic::GemmTileAvx2Fma;
  }
  if (name == "_simd_f32x8_copy") {
    return Intrinsic::SimdF32x8Copy;
  }
  if (name == "_simd_f32x8_splat") {
    return Intrinsic::SimdF32x8Splat;
  }
  if (name == "_simd_f32x8_add") {
    return Intrinsic::SimdF32x8Add;
  }
  if (name == "_simd_f32x8_sub") {
    return Intrinsic::SimdF32x8Sub;
  }
  if (name == "_simd_f32x8_mul_add") {
    return Intrinsic::SimdF32x8MulAdd;
  }
  if (name == "_simd_f32x8_fma") {
    return Intrinsic::SimdF32x8Fma;
  }
  if (name == "_simd_f32x8_mul") {
    return Intrinsic::SimdF32x8Mul;
  }
  if (name == "_simd_f32x4_copy") {
    return Intrinsic::SimdF32x4Copy;
  }
  if (name == "_simd_f32x4_splat") {
    return Intrinsic::SimdF32x4Splat;
  }
  if (name == "_simd_f32x4_add") {
    return Intrinsic::SimdF32x4Add;
  }
  if (name == "_simd_f32x4_sub") {
    return Intrinsic::SimdF32x4Sub;
  }
  if (name == "_simd_f32x4_mul_add") {
    return Intrinsic::SimdF32x4MulAdd;
  }
  if (name == "_simd_f32x4_fma") {
    return Intrinsic::SimdF32x4Fma;
  }
  if (name == "_simd_f32x4_mul") {
    return Intrinsic::SimdF32x4Mul;
  }
  if (name == "_mul_hi_u64") {
    return Intrinsic::MulHiU64;
  }
  if (name == "_ctlz_u64") {
    return Intrinsic::CtlzU64;
  }
  if (name == "_cttz_u64") {
    return Intrinsic::CttzU64;
  }
  if (name == "_bswap_u16") {
    return Intrinsic::BswapU16;
  }
  if (name == "_bswap_u32") {
    return Intrinsic::BswapU32;
  }
  if (name == "_bswap_u64") {
    return Intrinsic::BswapU64;
  }

  // Target intrinsics
  if (name == "_target_is") {
    return Intrinsic::TargetIs;
  }

  // -------------------------------------------------------------------------
  // File I/O intrinsics
  // -------------------------------------------------------------------------
  if (name == "__file_open") {
    return Intrinsic::FileOpen;
  }
  if (name == "__file_close") {
    return Intrinsic::FileClose;
  }
  if (name == "__file_write") {
    return Intrinsic::FileWrite;
  }
  if (name == "__file_read") {
    return Intrinsic::FileRead;
  }
  if (name == "__lseek") {
    return Intrinsic::Lseek;
  }
  if (name == "__fstat") {
    return Intrinsic::Fstat;
  }
  if (name == "__fsync") {
    return Intrinsic::Fsync;
  }
  if (name == "__ftruncate") {
    return Intrinsic::Ftruncate;
  }
  if (name == "__unlink") {
    return Intrinsic::Unlink;
  }
  if (name == "__rename") {
    return Intrinsic::Rename;
  }
  if (name == "__mkdir") {
    return Intrinsic::Mkdir;
  }
  if (name == "__rmdir") {
    return Intrinsic::Rmdir;
  }
  if (name == "__write") {
    return Intrinsic::Write;
  }
  if (name == "__read") {
    return Intrinsic::Read;
  }

  // -------------------------------------------------------------------------
  // Network intrinsics
  // -------------------------------------------------------------------------
  if (name == "__socket") {
    return Intrinsic::Socket;
  }
  if (name == "__bind") {
    return Intrinsic::Bind;
  }
  if (name == "__listen") {
    return Intrinsic::Listen;
  }
  if (name == "__accept") {
    return Intrinsic::Accept;
  }
  if (name == "__connect") {
    return Intrinsic::Connect;
  }
  if (name == "__send") {
    return Intrinsic::Send;
  }
  if (name == "__recv") {
    return Intrinsic::Recv;
  }
  if (name == "__shutdown") {
    return Intrinsic::Shutdown;
  }
  if (name == "__setsockopt") {
    return Intrinsic::SetSockOpt;
  }
  if (name == "__getsockopt") {
    return Intrinsic::GetSockOpt;
  }

  return Intrinsic::None;
}

/**
 * Check if a name is a generic intrinsic (requires type argument)
 */
inline bool isGenericIntrinsic(Intrinsic i) {
  switch (i) {
    case Intrinsic::Alignof:
    case Intrinsic::CreateInterface:
    case Intrinsic::AlignedMalloc:
    case Intrinsic::AssertCLayout:
    case Intrinsic::Sizeof:
    case Intrinsic::Init:
    case Intrinsic::Load:
    case Intrinsic::Store:
    case Intrinsic::PtrAsRaw:
    case Intrinsic::Is:
    case Intrinsic::AddressOf:
    case Intrinsic::ToRef:
    case Intrinsic::Deinit:
    case Intrinsic::EnumFromInt:
    case Intrinsic::Convert:
    case Intrinsic::Bitcast:
    case Intrinsic::Spawn:
    case Intrinsic::ThreadJoin:
    case Intrinsic::ThreadJoinDrop:
      return true;
    default:
      return false;
  }
}

/**
 * Check if a name is any intrinsic
 */
inline bool isIntrinsic(const std::string& name) {
  return getIntrinsic(name) != Intrinsic::None;
}

/**
 * Does this intrinsic have to be written inside an `unsafe { }` block?
 *
 * The line is whether it reads or writes memory nothing has checked: through a
 * raw pointer, or across the boundary into libc and the kernel. Intrinsics that
 * only compute — a size, a type check, an address, a numeric conversion — are
 * safe, and so are the print intrinsics, which the standard library treats as
 * ordinary output. Semantic analysis is the one place this is applied, for
 * generic and non-generic intrinsics alike.
 */
inline bool requiresUnsafeBlock(Intrinsic i) {
  switch (i) {
    case Intrinsic::GemmBlockAvx2Fma:
    case Intrinsic::GemmTileAvx2Fma:
    case Intrinsic::StackAlloc:
    case Intrinsic::SimdF32x8Copy:
    case Intrinsic::SimdF32x8Splat:
    case Intrinsic::SimdF32x8Add:
    case Intrinsic::SimdF32x8Sub:
    case Intrinsic::SimdF32x8MulAdd:
    case Intrinsic::SimdF32x8Fma:
    case Intrinsic::SimdF32x8Mul:
    case Intrinsic::SimdF32x4Copy:
    case Intrinsic::SimdF32x4Splat:
    case Intrinsic::SimdF32x4Add:
    case Intrinsic::SimdF32x4Sub:
    case Intrinsic::SimdF32x4MulAdd:
    case Intrinsic::SimdF32x4Fma:
    case Intrinsic::SimdF32x4Mul:
    case Intrinsic::CreateInterface:
    // Reads and writes through a raw pointer
    case Intrinsic::Load:
    case Intrinsic::Store:
    case Intrinsic::ToRef:
    case Intrinsic::Init:
    case Intrinsic::Deinit:
    case Intrinsic::LoadI64:
    case Intrinsic::StoreI64:
    case Intrinsic::Memcpy:
    case Intrinsic::Memmove:
    case Intrinsic::Memset:
    case Intrinsic::PtrOffset:
    // Untracked heap memory
    case Intrinsic::AlignmentPadding:
    case Intrinsic::AlignedAlloc:
    case Intrinsic::AlignedMalloc:
    case Intrinsic::Malloc:
    case Intrinsic::Free:
    // Cross-thread reads and writes the borrow checker cannot see
    case Intrinsic::Spawn:
    case Intrinsic::ThreadJoin:
    case Intrinsic::ThreadJoinDrop:
    case Intrinsic::AtomicCmpxchgI32:
    case Intrinsic::AtomicStoreI32:
    case Intrinsic::SignalState:
    case Intrinsic::SignalHandler:
    case Intrinsic::AtomicLoadI32:
    case Intrinsic::AtomicFetchAddI32:
    case Intrinsic::AtomicFetchSubI32:
    case Intrinsic::AtomicCmpxchgI64:
    case Intrinsic::AtomicStoreI64:
    case Intrinsic::AtomicLoadI64:
    case Intrinsic::AtomicFetchAddI64:
    case Intrinsic::AtomicFetchSubI64:
    case Intrinsic::AtomicCmpxchgU64:
    case Intrinsic::AtomicStoreU64:
    case Intrinsic::AtomicLoadU64:
    case Intrinsic::AtomicFetchAddU64:
    case Intrinsic::AtomicFetchSubU64:
    case Intrinsic::AtomicFenceAcquire:
    case Intrinsic::AtomicFenceRelease:
    case Intrinsic::FutexWait:
    case Intrinsic::FutexWake:
    // libc and the kernel, with their contracts and none of Sun's
    case Intrinsic::FileOpen:
    case Intrinsic::FileClose:
    case Intrinsic::FileWrite:
    case Intrinsic::FileRead:
    case Intrinsic::Lseek:
    case Intrinsic::Fstat:
    case Intrinsic::Fsync:
    case Intrinsic::Ftruncate:
    case Intrinsic::Unlink:
    case Intrinsic::Rename:
    case Intrinsic::Mkdir:
    case Intrinsic::Rmdir:
    case Intrinsic::Write:
    case Intrinsic::Read:
    case Intrinsic::Socket:
    case Intrinsic::Bind:
    case Intrinsic::Listen:
    case Intrinsic::Accept:
    case Intrinsic::Connect:
    case Intrinsic::BindIPv4:
    case Intrinsic::ConnectIPv4:
    case Intrinsic::AcceptFd:
    case Intrinsic::SendToIPv4:
    case Intrinsic::RecvFromIPv4:
    case Intrinsic::GetSockNameIPv4:
    case Intrinsic::Send:
    case Intrinsic::Recv:
    case Intrinsic::Shutdown:
    case Intrinsic::SetSockOpt:
    case Intrinsic::GetSockOpt:
      return true;
    default:
      return false;
  }
}

/** Reports whether the named intrinsic may only be called in unsafe code. */
inline bool requiresUnsafeBlock(const std::string& name) {
  return requiresUnsafeBlock(getIntrinsic(name));
}

}  // namespace sun::intrinsics
