// src/codegen/intrinsics/network.cpp - Network socket intrinsic codegen
//
// This file contains codegen for network socket intrinsics:
// - __socket, __bind, __listen, __accept, __connect
// - __send, __recv, __shutdown
// - __setsockopt, __getsockopt
//
// All socket operations call libc (see include/codegen/intrinsics/libc.h),
// which keeps the emitted IR target-neutral.

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Value.h>
#include <llvm/Support/Alignment.h>
#include <llvm/Support/Casting.h>
#include <llvm/TargetParser/Triple.h>

#include "codegen/intrinsics/intrinsics_generator.h"
#include "codegen/intrinsics/libc.h"


using namespace llvm;

/** Provides the generator for built-in operations. */
namespace sun::codegen::intrinsics {

// ===================================================================
// Socket helper functions (thin libc forwarders)
// ===================================================================

/**
 * __sun_socket: socket(domain, type, protocol) -> fd
 */
static Function* getOrCreateSocketHelper(llvm::Module* module,
                                         LLVMContext& llvmCtx) {
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  return sun::codegen::intrinsics::forwarder(
      module, "__sun_socket", sun::codegen::intrinsics::socket(module),
      {i32Ty, i32Ty, i32Ty}, i32Ty);
}

/**
 * __sun_bind: bind(fd, addr, addrlen) -> result
 */
static Function* getOrCreateBindHelper(llvm::Module* module,
                                       LLVMContext& llvmCtx) {
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  return sun::codegen::intrinsics::forwarder(
      module, "__sun_bind", sun::codegen::intrinsics::bind(module),
      {i32Ty, ptrTy, i32Ty}, i32Ty);
}

/**
 * __sun_listen: listen(fd, backlog) -> result
 */
static Function* getOrCreateListenHelper(llvm::Module* module,
                                         LLVMContext& llvmCtx) {
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  return sun::codegen::intrinsics::forwarder(
      module, "__sun_listen", sun::codegen::intrinsics::listen(module),
      {i32Ty, i32Ty}, i32Ty);
}

/**
 * __sun_accept: accept(fd, addr, addrlen) -> client_fd
 */
static Function* getOrCreateAcceptHelper(llvm::Module* module,
                                         LLVMContext& llvmCtx) {
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  return sun::codegen::intrinsics::forwarder(
      module, "__sun_accept", sun::codegen::intrinsics::accept(module),
      {i32Ty, ptrTy, ptrTy}, i32Ty);
}

/**
 * __sun_connect: connect(fd, addr, addrlen) -> result
 */
static Function* getOrCreateConnectHelper(llvm::Module* module,
                                          LLVMContext& llvmCtx) {
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  return sun::codegen::intrinsics::forwarder(
      module, "__sun_connect", sun::codegen::intrinsics::connect(module),
      {i32Ty, ptrTy, i32Ty}, i32Ty);
}

/**
 * __sun_send: send(fd, buf, len, flags) -> bytes_sent
 */
static Function* getOrCreateSendHelper(llvm::Module* module,
                                       LLVMContext& llvmCtx) {
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* i64Ty = llvm::Type::getInt64Ty(llvmCtx);
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  return sun::codegen::intrinsics::forwarder(
      module, "__sun_send", sun::codegen::intrinsics::send(module),
      {i32Ty, ptrTy, i64Ty, i32Ty}, i64Ty);
}

/**
 * __sun_recv: recv(fd, buf, len, flags) -> bytes_received
 */
static Function* getOrCreateRecvHelper(llvm::Module* module,
                                       LLVMContext& llvmCtx) {
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* i64Ty = llvm::Type::getInt64Ty(llvmCtx);
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  return sun::codegen::intrinsics::forwarder(
      module, "__sun_recv", sun::codegen::intrinsics::recv(module),
      {i32Ty, ptrTy, i64Ty, i32Ty}, i64Ty);
}

/**
 * __sun_shutdown: shutdown(fd, how) -> result
 */
static Function* getOrCreateShutdownHelper(llvm::Module* module,
                                           LLVMContext& llvmCtx) {
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  return sun::codegen::intrinsics::forwarder(
      module, "__sun_shutdown", sun::codegen::intrinsics::shutdown(module),
      {i32Ty, i32Ty}, i32Ty);
}

/**
 * __sun_setsockopt: setsockopt(fd, level, optname, optval, optlen) -> result
 */
static Function* getOrCreateSetSockOptHelper(llvm::Module* module,
                                             LLVMContext& llvmCtx) {
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  return sun::codegen::intrinsics::forwarder(
      module, "__sun_setsockopt", sun::codegen::intrinsics::setsockopt(module),
      {i32Ty, i32Ty, i32Ty, ptrTy, i32Ty}, i32Ty);
}

/**
 * __sun_getsockopt: getsockopt(fd, level, optname, optval, optlen) -> result
 */
static Function* getOrCreateGetSockOptHelper(llvm::Module* module,
                                             LLVMContext& llvmCtx) {
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  return sun::codegen::intrinsics::forwarder(
      module, "__sun_getsockopt", sun::codegen::intrinsics::getsockopt(module),
      {i32Ty, i32Ty, i32Ty, ptrTy, ptrTy}, i32Ty);
}

Value* IntrinsicsGenerator::codegenSocket(Value* domain, Value* type,
                                          Value* protocol) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!domain->getType()->isIntegerTy(32)) {
    domain =
        ctx.builder->CreateSExtOrTrunc(domain, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!type->getType()->isIntegerTy(32)) {
    type =
        ctx.builder->CreateSExtOrTrunc(type, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!protocol->getType()->isIntegerTy(32)) {
    protocol = ctx.builder->CreateSExtOrTrunc(protocol,
                                              llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateSocketHelper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {domain, type, protocol}, "socket_fd");
}

Value* IntrinsicsGenerator::codegenBind(Value* fd, Value* addr,
                                        Value* addrlen) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!addrlen->getType()->isIntegerTy(32)) {
    addrlen = ctx.builder->CreateSExtOrTrunc(addrlen,
                                             llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateBindHelper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, addr, addrlen}, "bind_result");
}

Value* IntrinsicsGenerator::codegenListen(Value* fd, Value* backlog) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!backlog->getType()->isIntegerTy(32)) {
    backlog = ctx.builder->CreateSExtOrTrunc(backlog,
                                             llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateListenHelper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, backlog}, "listen_result");
}

Value* IntrinsicsGenerator::codegenAccept(Value* fd, Value* addr,
                                          Value* addrlen) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateAcceptHelper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, addr, addrlen}, "accept_fd");
}

Value* IntrinsicsGenerator::codegenConnect(Value* fd, Value* addr,
                                           Value* addrlen) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!addrlen->getType()->isIntegerTy(32)) {
    addrlen = ctx.builder->CreateSExtOrTrunc(addrlen,
                                             llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateConnectHelper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, addr, addrlen}, "connect_result");
}

Value* IntrinsicsGenerator::codegenSend(Value* fd, Value* buf, Value* len,
                                        Value* flags) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!len->getType()->isIntegerTy(64)) {
    len = ctx.builder->CreateSExtOrTrunc(len, llvm::Type::getInt64Ty(llvmCtx));
  }
  if (!flags->getType()->isIntegerTy(32)) {
    flags =
        ctx.builder->CreateSExtOrTrunc(flags, llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateSendHelper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, buf, len, flags}, "send_result");
}

Value* IntrinsicsGenerator::codegenRecv(Value* fd, Value* buf, Value* len,
                                        Value* flags) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!len->getType()->isIntegerTy(64)) {
    len = ctx.builder->CreateSExtOrTrunc(len, llvm::Type::getInt64Ty(llvmCtx));
  }
  if (!flags->getType()->isIntegerTy(32)) {
    flags =
        ctx.builder->CreateSExtOrTrunc(flags, llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateRecvHelper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, buf, len, flags}, "recv_result");
}

Value* IntrinsicsGenerator::codegenShutdown(Value* fd, Value* how) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!how->getType()->isIntegerTy(32)) {
    how = ctx.builder->CreateSExtOrTrunc(how, llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateShutdownHelper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, how}, "shutdown_result");
}

Value* IntrinsicsGenerator::codegenSetSockOpt(Value* fd, Value* level,
                                              Value* optname, Value* optval,
                                              Value* optlen) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!level->getType()->isIntegerTy(32)) {
    level =
        ctx.builder->CreateSExtOrTrunc(level, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!optname->getType()->isIntegerTy(32)) {
    optname = ctx.builder->CreateSExtOrTrunc(optname,
                                             llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!optlen->getType()->isIntegerTy(32)) {
    optlen =
        ctx.builder->CreateSExtOrTrunc(optlen, llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateSetSockOptHelper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, level, optname, optval, optlen},
                                 "setsockopt_result");
}

Value* IntrinsicsGenerator::codegenGetSockOpt(Value* fd, Value* level,
                                              Value* optname, Value* optval,
                                              Value* optlen) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!level->getType()->isIntegerTy(32)) {
    level =
        ctx.builder->CreateSExtOrTrunc(level, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!optname->getType()->isIntegerTy(32)) {
    optname = ctx.builder->CreateSExtOrTrunc(optname,
                                             llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateGetSockOptHelper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, level, optname, optval, optlen},
                                 "getsockopt_result");
}

// ===================================================================
// High-level IPv4 socket helpers (build sockaddr_in internally)
// ===================================================================

/**
 * Fill a 16-byte stack sockaddr_in: family/port/addr, rest zeroed. Port and
 * addr sit at offsets 2 and 4 everywhere; the first two bytes differ per OS.
 * Linux has a 16-bit sa_family_t at offset 0; Darwin splits them into a
 * one-byte sin_len (the struct size) followed by a one-byte sin_family — a
 * little-endian 16-bit store of AF_INET there would set sin_len=2 and
 * sin_family=0 (AF_UNSPEC), so the bytes are stored individually. Port
 * arrives in host order; sin_port is big-endian, hence the bswap16.
 */
static Value* buildSockaddrIn(IRBuilder<>& builder, LLVMContext& llvmCtx,
                              Value* ip, Value* port, bool isDarwin) {
  auto* i8Ty = llvm::Type::getInt8Ty(llvmCtx);
  auto* i16Ty = llvm::Type::getInt16Ty(llvmCtx);
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);

  Value* sockaddr =
      builder.CreateAlloca(i8Ty, builder.getInt32(16), "sockaddr");
  builder.CreateMemSet(sockaddr, builder.getInt8(0), 16, MaybeAlign(4));

  if (isDarwin) {
    // sin_len = sizeof(sockaddr_in), then sin_family = AF_INET (2)
    builder.CreateStore(builder.getInt8(16), sockaddr);
    Value* familyPtr = builder.CreateGEP(i8Ty, sockaddr, builder.getInt32(1));
    builder.CreateStore(builder.getInt8(2), familyPtr);
  } else {
    // sin_family = AF_INET (2), a 16-bit field at offset 0
    builder.CreateStore(builder.getInt16(2), sockaddr);
  }

  Value* port16 = builder.CreateTrunc(port, i16Ty);
  Value* portHi = builder.CreateLShr(port16, 8);
  Value* portLo = builder.CreateShl(port16, 8);
  Value* portNet = builder.CreateOr(portHi, portLo);  // bswap16
  Value* portPtr = builder.CreateGEP(i8Ty, sockaddr, builder.getInt32(2));
  builder.CreateStore(portNet, portPtr);

  // sin_addr at offset 4 (already network byte order from the caller)
  Value* addrPtr = builder.CreateGEP(i8Ty, sockaddr, builder.getInt32(4));
  builder.CreateStore(builder.CreateTrunc(ip, i32Ty), addrPtr);

  return sockaddr;
}

/**
 * Shared body for __sun_bind_ipv4 / __sun_connect_ipv4: build the sockaddr
 * and forward to the given libc function.
 */
static Function* getOrCreateSockaddrCallHelper(llvm::Module* module,
                                               LLVMContext& llvmCtx,
                                               const char* wrapperName,
                                               llvm::FunctionCallee callee) {
  Function* func = module->getFunction(wrapperName);
  if (func) {
    return func;
  }

  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  llvm::FunctionType* funcTy =
      llvm::FunctionType::get(i32Ty, {i32Ty, i32Ty, i32Ty}, false);
  func =
      Function::Create(funcTy, Function::InternalLinkage, wrapperName, module);

  BasicBlock* entry = BasicBlock::Create(llvmCtx, "entry", func);
  IRBuilder<> builder(entry);

  auto args = func->arg_begin();
  Value* fd = args++;
  Value* ip = args++;
  Value* port = args++;

  Value* sockaddr =
      buildSockaddrIn(builder, llvmCtx, ip, port,
                      llvm::Triple(module->getTargetTriple()).isOSDarwin());
  Value* result = builder.CreateCall(
      callee, {fd, sockaddr, builder.getInt32(16)}, "result");
  builder.CreateRet(result);
  return func;
}

/**
 * __sun_bind_ipv4(fd: i32, ip: i32, port: i32) -> i32
 */
static Function* getOrCreateBindIPv4Helper(llvm::Module* module,
                                           LLVMContext& llvmCtx) {
  return getOrCreateSockaddrCallHelper(module, llvmCtx, "__sun_bind_ipv4",
                                       sun::codegen::intrinsics::bind(module));
}

/**
 * __sun_connect_ipv4(fd: i32, ip: i32, port: i32) -> i32
 */
static Function* getOrCreateConnectIPv4Helper(llvm::Module* module,
                                              LLVMContext& llvmCtx) {
  return getOrCreateSockaddrCallHelper(
      module, llvmCtx, "__sun_connect_ipv4",
      sun::codegen::intrinsics::connect(module));
}

/**
 * __sun_accept_fd(fd: i32) -> i32 — accept with NULL addr/addrlen
 */
static Function* getOrCreateAcceptFdHelper(llvm::Module* module,
                                           LLVMContext& llvmCtx) {
  Function* func = module->getFunction("__sun_accept_fd");
  if (func) {
    return func;
  }

  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  llvm::FunctionType* funcTy = llvm::FunctionType::get(i32Ty, {i32Ty}, false);
  func = Function::Create(funcTy, Function::InternalLinkage, "__sun_accept_fd",
                          module);

  BasicBlock* entry = BasicBlock::Create(llvmCtx, "entry", func);
  IRBuilder<> builder(entry);

  Value* fd = func->arg_begin();
  Value* nullPtr = ConstantPointerNull::get(cast<PointerType>(ptrTy));
  Value* result = builder.CreateCall(sun::codegen::intrinsics::accept(module),
                                     {fd, nullPtr, nullPtr}, "client_fd");
  builder.CreateRet(result);
  return func;
}

Value* IntrinsicsGenerator::codegenBindIPv4(Value* fd, Value* ip, Value* port) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!ip->getType()->isIntegerTy(32)) {
    ip = ctx.builder->CreateSExtOrTrunc(ip, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!port->getType()->isIntegerTy(32)) {
    port =
        ctx.builder->CreateSExtOrTrunc(port, llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateBindIPv4Helper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, ip, port}, "bind_ipv4_result");
}

Value* IntrinsicsGenerator::codegenConnectIPv4(Value* fd, Value* ip,
                                               Value* port) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!ip->getType()->isIntegerTy(32)) {
    ip = ctx.builder->CreateSExtOrTrunc(ip, llvm::Type::getInt32Ty(llvmCtx));
  }
  if (!port->getType()->isIntegerTy(32)) {
    port =
        ctx.builder->CreateSExtOrTrunc(port, llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateConnectIPv4Helper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, ip, port}, "connect_ipv4_result");
}

Value* IntrinsicsGenerator::codegenAcceptFd(Value* fd) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateAcceptFdHelper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd}, "accept_fd_result");
}

/**
 * Load sin_addr (offset 4, left in network order) and sin_port (offset 2,
 * swapped to host order and widened to i32) out of a sockaddr_in, storing
 * them through the two out-pointers.
 */
static void extractSockaddrInParts(IRBuilder<>& builder, LLVMContext& llvmCtx,
                                   Value* sockaddr, Value* outIp,
                                   Value* outPort) {
  auto* i8Ty = llvm::Type::getInt8Ty(llvmCtx);
  auto* i16Ty = llvm::Type::getInt16Ty(llvmCtx);
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);

  Value* addrPtr = builder.CreateGEP(i8Ty, sockaddr, builder.getInt32(4));
  Value* ip = builder.CreateLoad(i32Ty, addrPtr, "peer_ip");
  builder.CreateStore(ip, outIp);

  Value* portPtr = builder.CreateGEP(i8Ty, sockaddr, builder.getInt32(2));
  Value* portNet = builder.CreateLoad(i16Ty, portPtr, "peer_port_net");
  Value* portHi = builder.CreateLShr(portNet, 8);
  Value* portLo = builder.CreateShl(portNet, 8);
  Value* port16 = builder.CreateOr(portHi, portLo);  // bswap16
  Value* port = builder.CreateZExt(port16, i32Ty, "peer_port");
  builder.CreateStore(port, outPort);
}

/**
 * __sun_sendto_ipv4(fd, buf, len, flags, ip, port) -> i64 — build the
 * destination sockaddr and forward to sendto.
 */
static Function* getOrCreateSendToIPv4Helper(llvm::Module* module,
                                             LLVMContext& llvmCtx) {
  Function* func = module->getFunction("__sun_sendto_ipv4");
  if (func) {
    return func;
  }

  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* i64Ty = llvm::Type::getInt64Ty(llvmCtx);
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  llvm::FunctionType* funcTy = llvm::FunctionType::get(
      i64Ty, {i32Ty, ptrTy, i64Ty, i32Ty, i32Ty, i32Ty}, false);
  func = Function::Create(funcTy, Function::InternalLinkage,
                          "__sun_sendto_ipv4", module);

  BasicBlock* entry = BasicBlock::Create(llvmCtx, "entry", func);
  IRBuilder<> builder(entry);

  auto args = func->arg_begin();
  Value* fd = args++;
  Value* buf = args++;
  Value* len = args++;
  Value* flags = args++;
  Value* ip = args++;
  Value* port = args++;

  Value* sockaddr =
      buildSockaddrIn(builder, llvmCtx, ip, port,
                      llvm::Triple(module->getTargetTriple()).isOSDarwin());
  Value* result = builder.CreateCall(
      sun::codegen::intrinsics::sendto(module),
      {fd, buf, len, flags, sockaddr, builder.getInt32(16)}, "result");
  builder.CreateRet(result);
  return func;
}

/**
 * __sun_recvfrom_ipv4(fd, buf, len, flags, out_ip, out_port) -> i64 — receive
 * with a scratch sockaddr and report the sender through the out slots.
 */
static Function* getOrCreateRecvFromIPv4Helper(llvm::Module* module,
                                               LLVMContext& llvmCtx) {
  Function* func = module->getFunction("__sun_recvfrom_ipv4");
  if (func) {
    return func;
  }

  auto* i8Ty = llvm::Type::getInt8Ty(llvmCtx);
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* i64Ty = llvm::Type::getInt64Ty(llvmCtx);
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  llvm::FunctionType* funcTy = llvm::FunctionType::get(
      i64Ty, {i32Ty, ptrTy, i64Ty, i32Ty, ptrTy, ptrTy}, false);
  func = Function::Create(funcTy, Function::InternalLinkage,
                          "__sun_recvfrom_ipv4", module);

  BasicBlock* entry = BasicBlock::Create(llvmCtx, "entry", func);
  IRBuilder<> builder(entry);

  auto args = func->arg_begin();
  Value* fd = args++;
  Value* buf = args++;
  Value* len = args++;
  Value* flags = args++;
  Value* outIp = args++;
  Value* outPort = args++;

  Value* sockaddr =
      builder.CreateAlloca(i8Ty, builder.getInt32(16), "sockaddr");
  builder.CreateMemSet(sockaddr, builder.getInt8(0), 16, MaybeAlign(4));
  Value* addrLen = builder.CreateAlloca(i32Ty, nullptr, "addrlen");
  builder.CreateStore(builder.getInt32(16), addrLen);

  Value* result =
      builder.CreateCall(sun::codegen::intrinsics::recvfrom(module),
                         {fd, buf, len, flags, sockaddr, addrLen}, "result");
  // On failure the sockaddr is still the zeroed scratch, so the out slots get
  // harmless zeros; a wrapper throws before reading them.
  extractSockaddrInParts(builder, llvmCtx, sockaddr, outIp, outPort);
  builder.CreateRet(result);
  return func;
}

/**
 * __sun_getsockname_ipv4(fd, out_ip, out_port) -> i32 — report the socket's
 * own bound address through the out slots.
 */
static Function* getOrCreateGetSockNameIPv4Helper(llvm::Module* module,
                                                  LLVMContext& llvmCtx) {
  Function* func = module->getFunction("__sun_getsockname_ipv4");
  if (func) {
    return func;
  }

  auto* i8Ty = llvm::Type::getInt8Ty(llvmCtx);
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* ptrTy = PointerType::getUnqual(llvmCtx);
  llvm::FunctionType* funcTy =
      llvm::FunctionType::get(i32Ty, {i32Ty, ptrTy, ptrTy}, false);
  func = Function::Create(funcTy, Function::InternalLinkage,
                          "__sun_getsockname_ipv4", module);

  BasicBlock* entry = BasicBlock::Create(llvmCtx, "entry", func);
  IRBuilder<> builder(entry);

  auto args = func->arg_begin();
  Value* fd = args++;
  Value* outIp = args++;
  Value* outPort = args++;

  Value* sockaddr =
      builder.CreateAlloca(i8Ty, builder.getInt32(16), "sockaddr");
  builder.CreateMemSet(sockaddr, builder.getInt8(0), 16, MaybeAlign(4));
  Value* addrLen = builder.CreateAlloca(i32Ty, nullptr, "addrlen");
  builder.CreateStore(builder.getInt32(16), addrLen);

  Value* result =
      builder.CreateCall(sun::codegen::intrinsics::getsockname(module),
                         {fd, sockaddr, addrLen}, "result");
  extractSockaddrInParts(builder, llvmCtx, sockaddr, outIp, outPort);
  builder.CreateRet(result);
  return func;
}

Value* IntrinsicsGenerator::codegenSendToIPv4(Value* fd, Value* buf, Value* len,
                                              Value* flags, Value* ip,
                                              Value* port) {
  LLVMContext& llvmCtx = ctx.getContext();
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* i64Ty = llvm::Type::getInt64Ty(llvmCtx);

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, i32Ty);
  }
  if (!len->getType()->isIntegerTy(64)) {
    len = ctx.builder->CreateSExtOrTrunc(len, i64Ty);
  }
  if (!flags->getType()->isIntegerTy(32)) {
    flags = ctx.builder->CreateSExtOrTrunc(flags, i32Ty);
  }
  if (!ip->getType()->isIntegerTy(32)) {
    ip = ctx.builder->CreateSExtOrTrunc(ip, i32Ty);
  }
  if (!port->getType()->isIntegerTy(32)) {
    port = ctx.builder->CreateSExtOrTrunc(port, i32Ty);
  }

  Function* helper = getOrCreateSendToIPv4Helper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, buf, len, flags, ip, port},
                                 "sendto_ipv4_result");
}

Value* IntrinsicsGenerator::codegenRecvFromIPv4(Value* fd, Value* buf,
                                                Value* len, Value* flags,
                                                Value* outIp, Value* outPort) {
  LLVMContext& llvmCtx = ctx.getContext();
  auto* i32Ty = llvm::Type::getInt32Ty(llvmCtx);
  auto* i64Ty = llvm::Type::getInt64Ty(llvmCtx);

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, i32Ty);
  }
  if (!len->getType()->isIntegerTy(64)) {
    len = ctx.builder->CreateSExtOrTrunc(len, i64Ty);
  }
  if (!flags->getType()->isIntegerTy(32)) {
    flags = ctx.builder->CreateSExtOrTrunc(flags, i32Ty);
  }

  Function* helper = getOrCreateRecvFromIPv4Helper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, buf, len, flags, outIp, outPort},
                                 "recvfrom_ipv4_result");
}

Value* IntrinsicsGenerator::codegenGetSockNameIPv4(Value* fd, Value* outIp,
                                                   Value* outPort) {
  LLVMContext& llvmCtx = ctx.getContext();

  if (!fd->getType()->isIntegerTy(32)) {
    fd = ctx.builder->CreateSExtOrTrunc(fd, llvm::Type::getInt32Ty(llvmCtx));
  }

  Function* helper = getOrCreateGetSockNameIPv4Helper(module, llvmCtx);
  return ctx.builder->CreateCall(helper, {fd, outIp, outPort},
                                 "getsockname_ipv4_result");
}

}  // namespace sun::codegen::intrinsics
