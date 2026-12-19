#pragma once

#include <functional>

/** Owns resolved compiler operations independently of syntax. */
namespace sun::semantic_analysis::program {
struct IntrinsicNode;
}

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {
class CodegenVisitor;
}

/** Provides the scope manager responsible for variable storage and cleanup. */
namespace sun::codegen::scopes {
class ScopeManager;
}

// intrinsics_generator.h — Compiler intrinsics and libc built-ins
//
// Two families of call that never reach a user-written function body:
//
//   intrinsics  spelled with a leading underscore (_sizeof<T>, _malloc,
//               _atomic_load_i32, _spawn<F>) and lowered straight to IR
//   built-ins   thin wrappers over libc and syscalls (_print_i32, __socket,
//               __file_open) that the stdlib calls rather than declaring
//               extern "C" itself
//
// Both are pure emission: they read arguments, build instructions, and hand
// back a value. Nothing here owns compiler state beyond the thread helpers,
// which is why this is the piece of codegen that leans least on the rest.
// See intrinsics/intrinsics.h for what each name means.

#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Value.h>

#include <memory>
#include <string>
#include <vector>

#include "codegen/codegen_state.h"
#include "codegen/intrinsics/thread_utils.h"

/** Provides the generator for built-in operations. */
namespace sun::codegen::intrinsics {

/**
 * Emits every intrinsic and built-in call. Holds the thread helpers it needs
 * for _spawn and _thread_join; everything else it reaches through the shared
 * state or the visitor it was given.
 */
class IntrinsicsGenerator {
 public:
  /** Binds built-in operation generation to the shared visitor and state. */
  IntrinsicsGenerator(sun::codegen::CodegenState& state,
                      sun::codegen::CodegenVisitor& gen)
      : state_(state),
        gen_(gen),
        ctx(state.ctx),
        module(state.module),
        typeResolver(state.typeResolver),
        threadUtils(state.ctx, state.module) {}

  /** Binds built-in operation generation to the shared visitor and state. */
  IntrinsicsGenerator(const IntrinsicsGenerator&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  IntrinsicsGenerator& operator=(const IntrinsicsGenerator&) = delete;

  /** Return alignment padding for an evaluated raw address and alignment. */
  llvm::Value* codegenAlignmentPaddingIntrinsic(llvm::Value* pointer,
                                                llvm::Value* alignment);
  /** Allocate evaluated byte and alignment counts while preserving null
   * failure. */
  llvm::Value* codegenAlignedAllocIntrinsic(llvm::Value* bytes,
                                            llvm::Value* alignment);
  /** Read an i64 using an evaluated pointer and element offset. */
  llvm::Value* codegenLoadI64Intrinsic(llvm::Value* pointer,
                                       llvm::Value* index);
  /** Write an i64 using evaluated address, element offset, and value operands.
   */
  llvm::Value* codegenStoreI64Intrinsic(llvm::Value* pointer,
                                        llvm::Value* index, llvm::Value* value);
  /** Allocate an evaluated byte count and preserve observable allocation
   * failure. */
  llvm::Value* codegenMallocIntrinsic(llvm::Value* bytes);
  /** Release the evaluated allocation without invoking a Sun destructor. */
  llvm::Value* codegenFreeIntrinsic(llvm::Value* pointer);
  /** Copy an evaluated byte count between non-overlapping raw buffers. */
  llvm::Value* codegenMemcpyIntrinsic(llvm::Value* destination,
                                      llvm::Value* source, llvm::Value* length);
  /** Copy an evaluated byte count between possibly overlapping raw buffers. */
  llvm::Value* codegenMemmoveIntrinsic(llvm::Value* destination,
                                       llvm::Value* source,
                                       llvm::Value* length);
  /** Fill an evaluated byte count using the low byte of the supplied value. */
  llvm::Value* codegenMemsetIntrinsic(llvm::Value* destination,
                                      llvm::Value* value, llvm::Value* length);
  /** Advance the evaluated raw address by a signed byte offset. */
  llvm::Value* codegenPtrOffsetIntrinsic(llvm::Value* pointer,
                                         llvm::Value* offset);

  /** Print a signed i32 from an evaluated operand. */
  llvm::Value* codegenPrintI32(llvm::Value* value);
  /** Print a signed i64 from an evaluated operand. */
  llvm::Value* codegenPrintI64(llvm::Value* value);
  /** Print an unsigned u64 from an evaluated operand. */
  llvm::Value* codegenPrintU64(llvm::Value* value);
  /** Print the established floating representation from an evaluated operand.
   */
  llvm::Value* codegenPrintF64(llvm::Value* value);
  /** Print a null-terminated string from an evaluated operand. */
  llvm::Value* codegenPrintString(llvm::Value* value);
  /** Print a Unicode scalar as UTF-8 from an evaluated operand. */
  llvm::Value* codegenPrintChar(llvm::Value* value);
  /** Print the evaluated byte range, retaining embedded zero bytes. */
  llvm::Value* codegenPrintBytes(llvm::Value* pointer, llvm::Value* length);
  /** Compare and exchange evaluated atomic operands with acquire-release
   * ordering. */
  llvm::Value* codegenAtomicCmpxchgIntrinsic(llvm::Value* pointer,
                                             llvm::Value* expected,
                                             llvm::Value* desired,
                                             unsigned bitWidth,
                                             bool signedValues);
  /** Store an evaluated atomic integer with release ordering. */
  llvm::Value* codegenAtomicStoreIntrinsic(llvm::Value* pointer,
                                           llvm::Value* value,
                                           unsigned bitWidth,
                                           bool signedValues);
  /** Load an evaluated atomic address with acquire ordering. */
  llvm::Value* codegenAtomicLoadIntrinsic(llvm::Value* pointer,
                                          unsigned bitWidth);
  /** Add or subtract an evaluated delta atomically and return the previous
   * value. */
  llvm::Value* codegenAtomicFetchOpIntrinsic(llvm::Value* pointer,
                                             llvm::Value* delta,
                                             unsigned bitWidth,
                                             bool signedValues, bool subtract);
  /** Emit the selected acquire or release fence. */
  llvm::Value* codegenAtomicFenceIntrinsic(bool acquire);
  /** Wait on the evaluated address only while its value equals the expected
   * integer. */
  llvm::Value* codegenFutexWaitIntrinsic(llvm::Value* pointer,
                                         llvm::Value* expected);
  /** Wake a waiter at the evaluated address through the existing platform
   * helper. */
  llvm::Value* codegenFutexWakeIntrinsic(llvm::Value* pointer);

  /** Emit __accept with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenAccept(llvm::Value* fd, llvm::Value* addr,
                             llvm::Value* addrlen);
  /** Emit __accept_fd with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenAcceptFd(llvm::Value* fd);
  /** Emit __bind with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenBind(llvm::Value* fd, llvm::Value* addr,
                           llvm::Value* addrlen);
  /** Emit __bind_ipv4 with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenBindIPv4(llvm::Value* fd, llvm::Value* ip,
                               llvm::Value* port);
  /** Emit __connect with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenConnect(llvm::Value* fd, llvm::Value* addr,
                              llvm::Value* addrlen);
  /** Emit __connect_ipv4 with already evaluated operands using the existing
   * native helper. */
  llvm::Value* codegenConnectIPv4(llvm::Value* fd, llvm::Value* ip,
                                  llvm::Value* port);
  /** Emit __file_close with already evaluated operands using the existing
   * native helper. */
  llvm::Value* codegenFileClose(llvm::Value* fd);
  /** Emit __file_open with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenFileOpen(llvm::Value* path, llvm::Value* flags);
  /** Emit __file_read with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenFileRead(llvm::Value* fd, llvm::Value* count);
  /** Emit __file_write with already evaluated operands using the existing
   * native helper. */
  llvm::Value* codegenFileWrite(llvm::Value* fd, llvm::Value* data);
  /** Emit __fstat with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenFstat(llvm::Value* fd, llvm::Value* statBuf);
  /** Emit __fsync with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenFsync(llvm::Value* fd);
  /** Emit __ftruncate with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenFtruncate(llvm::Value* fd, llvm::Value* length);
  /** Emit __getsockname_ipv4 with already evaluated operands using the existing
   * native helper. */
  llvm::Value* codegenGetSockNameIPv4(llvm::Value* fd, llvm::Value* outIp,
                                      llvm::Value* outPort);
  /** Emit __getsockopt with already evaluated operands using the existing
   * native helper. */
  llvm::Value* codegenGetSockOpt(llvm::Value* fd, llvm::Value* level,
                                 llvm::Value* optname, llvm::Value* optval,
                                 llvm::Value* optlen);
  /** Emit __listen with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenListen(llvm::Value* fd, llvm::Value* backlog);
  /** Emit __lseek with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenLseek(llvm::Value* fd, llvm::Value* offset,
                            llvm::Value* whence);
  /** Emit __mkdir with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenMkdir(llvm::Value* path, llvm::Value* mode);
  /** Emit __read with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenRead(llvm::Value* fd, llvm::Value* buf, llvm::Value* len);
  /** Emit __recv with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenRecv(llvm::Value* fd, llvm::Value* buf, llvm::Value* len,
                           llvm::Value* flags);
  /** Emit __recvfrom_ipv4 with already evaluated operands using the existing
   * native helper. */
  llvm::Value* codegenRecvFromIPv4(llvm::Value* fd, llvm::Value* buf,
                                   llvm::Value* len, llvm::Value* flags,
                                   llvm::Value* outIp, llvm::Value* outPort);
  /** Emit __rename with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenRename(llvm::Value* oldPath, llvm::Value* newPath);
  /** Emit __rmdir with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenRmdir(llvm::Value* path);
  /** Emit __send with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenSend(llvm::Value* fd, llvm::Value* buf, llvm::Value* len,
                           llvm::Value* flags);
  /** Emit __sendto_ipv4 with already evaluated operands using the existing
   * native helper. */
  llvm::Value* codegenSendToIPv4(llvm::Value* fd, llvm::Value* buf,
                                 llvm::Value* len, llvm::Value* flags,
                                 llvm::Value* ip, llvm::Value* port);
  /** Emit __setsockopt with already evaluated operands using the existing
   * native helper. */
  llvm::Value* codegenSetSockOpt(llvm::Value* fd, llvm::Value* level,
                                 llvm::Value* optname, llvm::Value* optval,
                                 llvm::Value* optlen);
  /** Emit __shutdown with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenShutdown(llvm::Value* fd, llvm::Value* how);
  /** Emit __socket with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenSocket(llvm::Value* domain, llvm::Value* type,
                             llvm::Value* protocol);
  /** Emit __unlink with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenUnlink(llvm::Value* path);
  /** Emit __write with already evaluated operands using the existing native
   * helper. */
  llvm::Value* codegenWrite(llvm::Value* fd, llvm::Value* buf,
                            llvm::Value* len);

  /** Evaluate a validated target name against the compilation target. */
  llvm::Value* codegenTargetIsIntrinsic(const std::string& name);
  /** Emit process signal storage or its native handler without syntax metadata.
   */
  llvm::Value* codegenSignalIntrinsic(bool handler);
  /** Allocate bounded scratch storage from a target-folded constant byte count.
   */
  llvm::Value* codegenStackAlloc(llvm::Value* bytes);
  /** Emit selected vector arithmetic from already evaluated scalar ABI
   * operands. */
  llvm::Value* codegenSimdF32(const std::vector<llvm::Value*>& operands,
                              unsigned lanes, const std::string& operation);
  /** Probe CPU and operating-system support for the isolated vector kernel. */
  llvm::Value* codegenCpuAvx2Fma();
  /** Emit the existing guarded matrix kernel using evaluated scalar ABI
   * operands. */
  llvm::Value* codegenGemmAvx2Fma(const std::vector<llvm::Value*>& operands,
                                  bool block);

  /** Allocates suitably aligned bytes for compiler-owned thread storage. */
  llvm::Value* allocateAlignedBytes(llvm::Value* bytes, uint64_t alignment);

  /** Check a published target or layout assertion before emitting function
   * bodies. */
  void codegenTargetAssertion(
      const sun::semantic_analysis::program::IntrinsicNode& expr);

  /** Decode an integer using published enum tags and resolved result variants.
   */
  llvm::Value* codegenEnumFromIntIntrinsic(
      const sun::semantic_analysis::program::IntrinsicNode& expr);

  /** Return the high product bits of two already evaluated unsigned operands.
   */
  llvm::Value* codegenMulHiU64Intrinsic(llvm::Value* left, llvm::Value* right);
  /** Count zero bits of an evaluated unsigned operand, returning its width for
   * zero. */
  llvm::Value* codegenCountZerosIntrinsic(llvm::Value* value, bool leading);
  /** Reverse bytes of an evaluated unsigned operand at the selected width. */
  llvm::Value* codegenBswapIntrinsic(llvm::Value* value, unsigned bitWidth);

  /**
   * Built-in intrinsics (libc calls; see intrinsics/libc.h). The registry
   * and dispatcher live in src/codegen/intrinsics/builtins.cpp; the codegen
   * methods below live in the per-area files beside it.
   */

  /** Emits code to write a newline to standard output. */
  llvm::Value* codegenPrintNewline();

  /** Start a worker from evaluated operands using the existing context layout.
   * @param signature Selected LLVM callable signature.
   * @param closureType Closure layout, or null for a named function.
   * @param contextType Published thread context's backend layout.
   * @param resultType Storage layout for the worker result.
   * @param arguments Callable value followed by transferred parameter values.
   * @param dropArgument Cleanup for a parameter when no worker starts.
   * @return Allocated context, or null after startup failure cleanup.
   */
  llvm::Value* codegenSpawnIntrinsic(
      llvm::FunctionType* signature, llvm::StructType* closureType,
      llvm::StructType* contextType, llvm::Type* resultType,
      llvm::ArrayRef<llvm::Value*> arguments,
      const std::function<void(size_t, llvm::Value*)>& dropArgument);

  /** Join an evaluated context and transfer or release its result.
   * @param resultType Selected result storage layout.
   * @param contextType Selected context layout.
   * @param context Context pointer being consumed.
   * @param dropResult Whether the caller discards the worker result.
   * @param drop Cleanup for a discarded result.
   * @return Loaded result or the final release operation for a void result.
   */
  llvm::Value* codegenThreadJoinIntrinsic(
      llvm::Type* resultType, llvm::StructType* contextType,
      llvm::Value* context, bool dropResult,
      const std::function<void(llvm::Value*)>& drop);

 private:
  sun::codegen::CodegenState& state_;
  sun::codegen::CodegenVisitor& gen_;

  // Aliases into the shared state, so the emission code below reads the same
  // way the rest of codegen does
  sun::codegen::CodegenContext& ctx;
  llvm::Module* module;
  sun::codegen::LLVMTypeResolver& typeResolver;

  // Thread syscalls and types, used by _spawn and _thread_join
  ThreadUtils threadUtils;

  /**
   * The scope stack, for the intrinsics that drop a value in place
   */
  sun::codegen::scopes::ScopeManager& scopes();
};

}  // namespace sun::codegen::intrinsics
