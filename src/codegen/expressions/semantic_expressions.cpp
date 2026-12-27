/** @file Walks resolved operations through the existing code generator. */
#include <llvm/ADT/ArrayRef.h>
#include <llvm/IR/Constant.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstrTypes.h>
#include <llvm/IR/Type.h>
#include <llvm/Support/Casting.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "abi/lowering_descriptors.h"
#include "codegen/abi/extern_c.h"
#include "codegen/codegen_visitor.h"
#include "codegen/llvm_value_layouts.h"
#include "codegen/storage_access.h"
#include "codegen/support/panic.h"
#include "codegen/support/scalar_ops.h"
#include "intrinsics/intrinsic.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declarations/definition_kind.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/declarations/records/function_declaration_record.h"
#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/nodes/array_query_node.h"
#include "semantic_analysis/program/nodes/assign_node.h"
#include "semantic_analysis/program/nodes/branch_node.h"
#include "semantic_analysis/program/nodes/call_node.h"
#include "semantic_analysis/program/nodes/capture_mode.h"
#include "semantic_analysis/program/nodes/closure_node.h"
#include "semantic_analysis/program/nodes/compare_node.h"
#include "semantic_analysis/program/nodes/constant_node.h"
#include "semantic_analysis/program/nodes/construct_node.h"
#include "semantic_analysis/program/nodes/conversion_kind.h"
#include "semantic_analysis/program/nodes/convert_node.h"
#include "semantic_analysis/program/nodes/evaluate_node.h"
#include "semantic_analysis/program/nodes/field_node.h"
#include "semantic_analysis/program/nodes/floating_node.h"
#include "semantic_analysis/program/nodes/index_node.h"
#include "semantic_analysis/program/nodes/integer_binary_node.h"
#include "semantic_analysis/program/nodes/intrinsic_node.h"
#include "semantic_analysis/program/nodes/load_node.h"
#include "semantic_analysis/program/nodes/loop_exit_node.h"
#include "semantic_analysis/program/nodes/loop_node.h"
#include "semantic_analysis/program/nodes/match_node.h"
#include "semantic_analysis/program/nodes/raw_memory_node.h"
#include "semantic_analysis/program/nodes/return_node.h"
#include "semantic_analysis/program/nodes/semantic_node_kind.h"
#include "semantic_analysis/program/nodes/static_pointer_query_node.h"
#include "semantic_analysis/program/nodes/storage_node.h"
#include "semantic_analysis/program/nodes/throw_node.h"
#include "semantic_analysis/program/nodes/try_node.h"
#include "semantic_analysis/program/nodes/type_query_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"
#include "support/error.h"

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {
using namespace semantic_analysis::program;
using sun::semantic_analysis::ClassDeclarationRecord;
using sun::semantic_analysis::DeclarationKind;
using sun::semantic_analysis::DefinitionKind;
using sun::semantic_analysis::FunctionDeclarationRecord;

void CodegenVisitor::codegen(
    const semantic_analysis::program::SemanticUnit& program, uint32_t initOrder,
    const std::string& bundleHash) {
  if (state_.activeProgram) {
    sun::support::logAndThrowError("Cannot nest semantic unit emission");
  }
  state_.activeProgram = &program;
  /** Release the borrowed program even when generation fails. */
  auto restoreProgram =
      llvm::make_scope_exit([&] { state_.activeProgram = nullptr; });
  for (auto assertion : program.targetAssertions()) {
    intrinsics.codegenTargetAssertion(
        static_cast<const IntrinsicNode&>(program.tree().node(assertion)));
  }
  const auto declarations = program.declarations().ids();
  for (auto id : declarations) {
    const auto& declaration = program.declarations().getDefinedRecord(id);
    if (declaration.getKind() == DeclarationKind::Class &&
        declaration.getType()) {
      sun::abi::recordClassLayout(
          *module, program.artifactIdentity(id),
          llvm::cast<llvm::StructType>(
              typeResolver.resolve(program, declaration.getType())));
    }
  }
  const bool usesExceptions =
      std::any_of(declarations.begin(), declarations.end(), [&](auto id) {
        const auto& declaration = program.declarations().getDefinedRecord(id);
        if (declaration.getKind() == DeclarationKind::Class) {
          return program.declarations()
              .getDefinedRecord<ClassDeclarationRecord>(id)
              .isException;
        }
        if (declaration.getKind() == DeclarationKind::Function &&
            program.declarations()
                .getDefinedRecord<FunctionDeclarationRecord>(id)
                .templateCanThrow) {
          return true;
        }
        return (declaration.getKind() == DeclarationKind::Function ||
                declaration.getKind() == DeclarationKind::Lambda) &&
               declaration.getType() &&
               program.types().getTypeRecord(declaration.getType()).canThrow;
      });
  if (usesExceptions) {
    module->addModuleFlag(llvm::Module::Max, "sun.exceptions.bounded", 1);
  }
  for (auto id : program.declarations().ids()) {
    if ((program.declarations().getDefinedRecord(id).getKind() ==
             DeclarationKind::Function ||
         program.declarations().getDefinedRecord(id).getKind() ==
             DeclarationKind::Lambda) &&
        program.declarations().getDefinedRecord(id).definition !=
            DefinitionKind::Template &&
        program.declarations().getDefinedRecord(id).definition !=
            DefinitionKind::Contract) {
      functions_.forwardDeclareFunction(id);
    }
  }
  variables.declareSemanticGlobals();
  for (auto id : program.declarations().ids()) {
    if ((program.declarations().getDefinedRecord(id).getKind() ==
             DeclarationKind::Function ||
         program.declarations().getDefinedRecord(id).getKind() ==
             DeclarationKind::Lambda)) {
      if (program.declarations().getDefinedRecord(id).definition ==
          DefinitionKind::Executable) {
        functions_.codegenFunc(id);
      }
    }
  }
  for (auto id : program.declarations().ids()) {
    const auto& declaration = program.declarations().getDefinedRecord(id);
    if (declaration.getKind() == DeclarationKind::Function &&
        declaration.getExternalSymbol() == "main" &&
        program.types().getTypeRecord(declaration.getType()).canThrow) {
      exceptions.wrapMain(functions.lookupFunctionById(id),
                          state_.position(declaration.origins.front()));
    }
  }
  variables.emitStaticInitFunction(initOrder, bundleHash);
  externC.finalizeDeclarations();
}

llvm::Constant* CodegenVisitor::codegenConstant(
    const ConstantEvalResult& value) {
  const auto& program = state_.semanticUnit();
  if (value.kind == ConstantEvalResultKind::Array) {
    std::vector<llvm::Constant*> elements;
    for (const auto& element : value.elements) {
      elements.push_back(codegenConstant(element));
    }
    return llvm::ConstantArray::get(
        llvm::cast<llvm::ArrayType>(typeResolver.resolve(program, value.type)),
        elements);
  }
  if (value.kind == ConstantEvalResultKind::NullPointer ||
      value.kind == ConstantEvalResultKind::Zero) {
    return llvm::Constant::getNullValue(
        typeResolver.resolve(program, value.type));
  }
  if (value.kind == ConstantEvalResultKind::String) {
    auto* bytes = ctx.builder->CreateGlobalString(value.text, "str", 0, module);
    auto* length = llvm::ConstantInt::get(
        llvm::Type::getInt64Ty(ctx.getContext()), value.text.size());
    return llvm::ConstantStruct::get(typeResolver.getStaticPtrType(),
                                     {bytes, length});
  }
  if (value.kind == ConstantEvalResultKind::Float) {
    const auto width = program.types().getTypeRecord(value.type).bitWidth;
    return llvm::ConstantFP::get(
        ctx.getContext(),
        llvm::APFloat(width == 32 ? llvm::APFloat::IEEEsingle()
                                  : llvm::APFloat::IEEEdouble(),
                      llvm::APInt(width, value.bits)));
  }
  return llvm::cast<llvm::Constant>(llvm::ConstantInt::get(
      typeResolver.resolve(program, value.type), value.bits));
}

llvm::Value* CodegenVisitor::codegenWithBinding(SemanticNodeId operation,
                                                SemanticNodeId binding,
                                                llvm::Value* value) {
  state_.semanticUnit().tree().node(binding);
  const auto previous = semanticValues_.find(binding);
  auto* saved = previous == semanticValues_.end() ? nullptr : previous->second;
  semanticValues_[binding] = value;
  /** Restore the enclosing expression's binding after this operand. */
  auto restore = llvm::make_scope_exit([&] {
    if (saved) {
      semanticValues_[binding] = saved;
    } else {
      semanticValues_.erase(binding);
    }
  });
  return codegen(operation);
}

llvm::Value* CodegenVisitor::codegen(SemanticNodeId id) {
  const auto& program = state_.semanticUnit();
  const auto& node = program.tree().node(id);
  if (const auto found = semanticValues_.find(id);
      found != semanticValues_.end()) {
    return found->second;
  }
  const auto previousLocation = ctx.builder->getCurrentDebugLocation();
  debugInfo.attachExpressionLocation(*ctx.builder,
                                     state_.position(node.origin));
  /** Restore the parent's location after an operand is emitted. */
  auto restoreLocation = llvm::make_scope_exit(
      [&] { ctx.builder->SetCurrentDebugLocation(previousLocation); });
  switch (node.kind()) {
    case SemanticNodeKind::Constant: {
      const auto& constant = static_cast<const ConstantNode&>(node);
      auto* value = codegenConstant(*constant.constantEvalResult);
      if (isAggregateValue(program, node.type)) {
        auto* storage =
            createEntryBlockAlloca(ctx.builder->GetInsertBlock()->getParent(),
                                   "zero.value", value->getType());
        storeStorage(*ctx.builder, value, storage);
        scopes.trackSemanticAllocation(storage, "zero.value", node.type);
        return storage;
      }
      return value;
    }
    case SemanticNodeKind::RawMemory: {
      const auto& access = static_cast<const RawMemoryNode&>(node);
      auto* pointer = codegen(access.pointer);
      auto* index = codegen(access.index);
      auto* stored = access.storedValue ? codegen(access.storedValue) : nullptr;
      auto* element = typeResolver.resolve(program, access.elementType);
      auto* address =
          ctx.builder->CreateGEP(element, pointer, index, "elem.ptr");
      if (access.destroysValue) {
        scopes.emitSemanticDrop(access.elementType, address, "raw.value");
        return nullptr;
      }
      if (stored) {
        if (isAggregateValue(program, access.elementType)) {
          auto* source = stored;
          stored = loadStorage(*ctx.builder, element, source, "raw.aggregate");
          if (state_.semanticUnit().transfersOwnership(access.storedValue)) {
            scopes.markSemanticMoved(source, access.elementType);
            if (hasEnumPayload(program, access.elementType)) {
              storeStorage(*ctx.builder,
                           llvm::ConstantInt::get(
                               llvm::Type::getInt32Ty(ctx.getContext()), -1),
                           ctx.builder->CreateStructGEP(element, source, 0));
            } else {
              storeStorage(*ctx.builder, llvm::Constant::getNullValue(element),
                           source);
            }
          }
        }
        storeStorage(*ctx.builder, stored, address);
        return nullptr;
      }
      return isAggregateValue(program, access.elementType)
                 ? address
                 : loadStorage(*ctx.builder, element, address, "elem.val");
    }
    case SemanticNodeKind::StaticPointerQuery: {
      const auto& query = static_cast<const StaticPointerQueryNode&>(node);
      return ctx.builder->CreateExtractValue(codegen(query.pointer),
                                             query.raw ? 0 : 1);
    }
    case SemanticNodeKind::Intrinsic: {
      const auto& intrinsic = static_cast<const IntrinsicNode&>(node);
      if (sun::intrinsics::isExceptionIntrinsic(intrinsic.operation)) {
        return exceptions.emitTraceOperation(intrinsic);
      }
      if (intrinsic.operation == sun::intrinsics::Intrinsic::Panic) {
        auto* message = codegen(intrinsic.operands.front());
        support::emitPanic(*ctx.builder, module,
                           ctx.builder->CreateExtractValue(message, 0),
                           ctx.builder->CreateExtractValue(message, 1));
        return nullptr;
      }
      if (intrinsic.operation == sun::intrinsics::Intrinsic::EnumFromInt) {
        return intrinsics.codegenEnumFromIntIntrinsic(intrinsic);
      }
      if (intrinsic.operation == sun::intrinsics::Intrinsic::CreateInterface) {
        std::vector<llvm::Value*> arguments;
        for (auto operand : intrinsic.operands) {
          arguments.push_back(codegen(operand));
        }
        auto* table = classes.getOrCreateInterfaceVtable(
            program.types()
                .getTypeRecord(program.tree().node(intrinsic.operands[1]).type)
                .element,
            node.type);
        llvm::Value* owner = llvm::UndefValue::get(
            LLVMValueLayouts::getOwnedInterfaceType(ctx.getContext()));
        owner = ctx.builder->CreateInsertValue(owner, arguments[0], 0);
        owner = ctx.builder->CreateInsertValue(owner, arguments[1], 1);
        owner = ctx.builder->CreateInsertValue(owner, table, 2);
        owner = ctx.builder->CreateInsertValue(owner, arguments[2], 3);
        auto* result = materializeStructReturn(owner);
        scopes.trackSemanticAllocation(result, "interface.owner", node.type);
        return result;
      }
      if (intrinsic.operation == sun::intrinsics::Intrinsic::Spawn ||
          intrinsic.operation == sun::intrinsics::Intrinsic::ThreadJoin ||
          intrinsic.operation == sun::intrinsics::Intrinsic::ThreadJoinDrop) {
        const bool spawn =
            intrinsic.operation == sun::intrinsics::Intrinsic::Spawn;
        const auto contextPointer =
            spawn ? node.type
                  : program.tree().node(intrinsic.operands.front()).type;
        auto* contextType =
            llvm::dyn_cast<llvm::StructType>(typeResolver.resolve(
                program,
                program.types().getTypeRecord(contextPointer).element));
        if (!contextType || contextType->getNumElements() != 5) {
          sun::support::logAndThrowError(
              "Thread context must retain its five runtime fields");
        }
        if (spawn) {
          const auto& signature =
              program.types().getTypeRecord(intrinsic.typeArgument);
          std::vector<llvm::Value*> arguments;
          std::vector<std::pair<llvm::Value*, TypeId>> pending;
          for (auto operand : intrinsic.operands) {
            auto* value = codegen(operand);
            const auto type = program.tree().node(operand).type;
            if (isAggregateValue(program, type)) {
              if (!state_.semanticUnit().transfersOwnership(operand)) {
                sun::support::logAndThrowError(
                    "Spawn argument requires a semantic transfer");
              }
              pending.emplace_back(value, type);
              value = loadStorage(*ctx.builder,
                                  typeResolver.resolve(program, type), value);
            }
            arguments.push_back(value);
          }
          for (const auto& [address, type] : pending) {
            scopes.markSemanticMoved(address, type);
          }
          auto* callableType = typeResolver.resolveDirectFunctionSignature(
              program, intrinsic.typeArgument);
          return intrinsics.codegenSpawnIntrinsic(
              callableType,
              signature.kind == TypeKind::Lambda ? typeResolver.getClosureType()
                                                 : nullptr,
              contextType, callableType->getReturnType(), arguments,
              [&](size_t index, llvm::Value* storage) {
                scopes.emitSemanticDropInPlace(signature.parameters[index],
                                               storage,
                                               "spawn.failed.argument");
              });
        }
        auto* context = codegen(intrinsic.operands.front());
        const bool drop =
            intrinsic.operation == sun::intrinsics::Intrinsic::ThreadJoinDrop;
        const auto type = intrinsic.typeArgument;
        auto* resultType = typeResolver.resolveStorage(program, type);
        auto* result = intrinsics.codegenThreadJoinIntrinsic(
            resultType, contextType, context, drop, [&](llvm::Value* storage) {
              scopes.emitSemanticDropInPlace(type, storage, "join.result");
            });
        if (drop ||
            program.types().getTypeRecord(type).kind == TypeKind::Void) {
          return result;
        }
        const auto& output = program.types().getTypeRecord(type);
        auto* value = output.kind == TypeKind::Lambda ||
                              output.kind == TypeKind::StaticPointer
                          ? result
                          : materializeStructReturn(result);
        scopes.trackSemanticAllocation(value, "thread.result", type);
        return value;
      }
      if (intrinsic.operation == sun::intrinsics::Intrinsic::TargetIs) {
        const auto& literal = static_cast<const ConstantNode&>(
            program.tree().node(intrinsic.operands[0]));
        return intrinsics.codegenTargetIsIntrinsic(
            literal.constantEvalResult->text);
      }
      std::vector<llvm::Value*> operands;
      for (auto operand : intrinsic.operands) {
        operands.push_back(codegen(operand));
      }
      using sun::intrinsics::Intrinsic;
      if (auto atomic = sun::intrinsics::atomicIntrinsic(intrinsic.operation)) {
        using sun::intrinsics::AtomicOperation;
        switch (atomic->operation) {
          case AtomicOperation::Load:
            return intrinsics.codegenAtomicLoadIntrinsic(operands[0],
                                                         atomic->bitWidth);
          case AtomicOperation::Store:
            intrinsics.codegenAtomicStoreIntrinsic(operands[0], operands[1],
                                                   atomic->bitWidth,
                                                   atomic->signedValues);
            return nullptr;
          case AtomicOperation::CompareExchange:
            return intrinsics.codegenAtomicCmpxchgIntrinsic(
                operands[0], operands[1], operands[2], atomic->bitWidth,
                atomic->signedValues);
          case AtomicOperation::Add:
          case AtomicOperation::Subtract:
            return intrinsics.codegenAtomicFetchOpIntrinsic(
                operands[0], operands[1], atomic->bitWidth,
                atomic->signedValues,
                atomic->operation == AtomicOperation::Subtract);
          case AtomicOperation::AcquireFence:
          case AtomicOperation::ReleaseFence:
            intrinsics.codegenAtomicFenceIntrinsic(
                atomic->operation == AtomicOperation::AcquireFence);
            return nullptr;
          case AtomicOperation::Wait:
            intrinsics.codegenFutexWaitIntrinsic(operands[0], operands[1]);
            return nullptr;
          case AtomicOperation::Wake:
            intrinsics.codegenFutexWakeIntrinsic(operands[0]);
            return nullptr;
        }
      }
      switch (intrinsic.operation) {
        case Intrinsic::PrintI32:
          intrinsics.codegenPrintI32(operands[0]);
          return nullptr;
        case Intrinsic::PrintI64:
          intrinsics.codegenPrintI64(operands[0]);
          return nullptr;
        case Intrinsic::PrintU64:
          intrinsics.codegenPrintU64(operands[0]);
          return nullptr;
        case Intrinsic::PrintF64:
          intrinsics.codegenPrintF64(operands[0]);
          return nullptr;
        case Intrinsic::PrintChar:
          intrinsics.codegenPrintChar(operands[0]);
          return nullptr;
        case Intrinsic::PrintBytes:
          intrinsics.codegenPrintBytes(operands[0], operands[1]);
          return nullptr;
        case Intrinsic::PrintlnStr:
          intrinsics.codegenPrintString(operands[0]);
          intrinsics.codegenPrintNewline();
          return nullptr;
        case Intrinsic::PrintNewline:
          intrinsics.codegenPrintNewline();
          return nullptr;
        case Intrinsic::Accept:
          return intrinsics.codegenAccept(operands[0], operands[1],
                                          operands[2]);
        case Intrinsic::AcceptFd:
          return intrinsics.codegenAcceptFd(operands[0]);
        case Intrinsic::Bind:
          return intrinsics.codegenBind(operands[0], operands[1], operands[2]);
        case Intrinsic::BindIPv4:
          return intrinsics.codegenBindIPv4(operands[0], operands[1],
                                            operands[2]);
        case Intrinsic::Connect:
          return intrinsics.codegenConnect(operands[0], operands[1],
                                           operands[2]);
        case Intrinsic::ConnectIPv4:
          return intrinsics.codegenConnectIPv4(operands[0], operands[1],
                                               operands[2]);
        case Intrinsic::FileClose:
          return intrinsics.codegenFileClose(operands[0]);
        case Intrinsic::FileOpen:
          return intrinsics.codegenFileOpen(operands[0], operands[1]);
        case Intrinsic::FileRead:
          return intrinsics.codegenFileRead(operands[0], operands[1]);
        case Intrinsic::FileWrite:
          return intrinsics.codegenFileWrite(operands[0], operands[1]);
        case Intrinsic::Fstat:
          return intrinsics.codegenFstat(operands[0], operands[1]);
        case Intrinsic::Fsync:
          return intrinsics.codegenFsync(operands[0]);
        case Intrinsic::Ftruncate:
          return intrinsics.codegenFtruncate(operands[0], operands[1]);
        case Intrinsic::GetSockNameIPv4:
          return intrinsics.codegenGetSockNameIPv4(operands[0], operands[1],
                                                   operands[2]);
        case Intrinsic::GetSockOpt:
          return intrinsics.codegenGetSockOpt(
              operands[0], operands[1], operands[2], operands[3], operands[4]);
        case Intrinsic::Listen:
          return intrinsics.codegenListen(operands[0], operands[1]);
        case Intrinsic::Lseek:
          return intrinsics.codegenLseek(operands[0], operands[1], operands[2]);
        case Intrinsic::Mkdir:
          return intrinsics.codegenMkdir(operands[0], operands[1]);
        case Intrinsic::Read:
          return intrinsics.codegenRead(operands[0], operands[1], operands[2]);
        case Intrinsic::Recv:
          return intrinsics.codegenRecv(operands[0], operands[1], operands[2],
                                        operands[3]);
        case Intrinsic::RecvFromIPv4:
          return intrinsics.codegenRecvFromIPv4(operands[0], operands[1],
                                                operands[2], operands[3],
                                                operands[4], operands[5]);
        case Intrinsic::Rename:
          return intrinsics.codegenRename(operands[0], operands[1]);
        case Intrinsic::Rmdir:
          return intrinsics.codegenRmdir(operands[0]);
        case Intrinsic::Send:
          return intrinsics.codegenSend(operands[0], operands[1], operands[2],
                                        operands[3]);
        case Intrinsic::SendToIPv4:
          return intrinsics.codegenSendToIPv4(operands[0], operands[1],
                                              operands[2], operands[3],
                                              operands[4], operands[5]);
        case Intrinsic::SetSockOpt:
          return intrinsics.codegenSetSockOpt(
              operands[0], operands[1], operands[2], operands[3], operands[4]);
        case Intrinsic::Shutdown:
          return intrinsics.codegenShutdown(operands[0], operands[1]);
        case Intrinsic::Socket:
          return intrinsics.codegenSocket(operands[0], operands[1],
                                          operands[2]);
        case Intrinsic::Unlink:
          return intrinsics.codegenUnlink(operands[0]);
        case Intrinsic::Write:
          return intrinsics.codegenWrite(operands[0], operands[1], operands[2]);
        case Intrinsic::SignalState:
        case Intrinsic::SignalHandler:
          return intrinsics.codegenSignalIntrinsic(intrinsic.operation ==
                                                   Intrinsic::SignalHandler);
        case Intrinsic::CpuAvx2Fma:
          return intrinsics.codegenCpuAvx2Fma();
        case Intrinsic::StackAlloc:
          return intrinsics.codegenStackAlloc(operands[0]);
        case Intrinsic::GemmTileAvx2Fma:
        case Intrinsic::GemmBlockAvx2Fma:
          intrinsics.codegenGemmAvx2Fma(
              operands, intrinsic.operation == Intrinsic::GemmBlockAvx2Fma);
          return nullptr;
        case Intrinsic::SimdF32x4Copy:
          intrinsics.codegenSimdF32(operands, 4, "copy");
          return nullptr;
        case Intrinsic::SimdF32x4Splat:
          intrinsics.codegenSimdF32(operands, 4, "splat");
          return nullptr;
        case Intrinsic::SimdF32x4Add:
          intrinsics.codegenSimdF32(operands, 4, "add");
          return nullptr;
        case Intrinsic::SimdF32x4Sub:
          intrinsics.codegenSimdF32(operands, 4, "sub");
          return nullptr;
        case Intrinsic::SimdF32x4Mul:
          intrinsics.codegenSimdF32(operands, 4, "mul");
          return nullptr;
        case Intrinsic::SimdF32x4Fma:
          intrinsics.codegenSimdF32(operands, 4, "fma");
          return nullptr;
        case Intrinsic::SimdF32x4MulAdd:
          intrinsics.codegenSimdF32(operands, 4, "mul_add");
          return nullptr;
        case Intrinsic::SimdF32x8Copy:
          intrinsics.codegenSimdF32(operands, 8, "copy");
          return nullptr;
        case Intrinsic::SimdF32x8Splat:
          intrinsics.codegenSimdF32(operands, 8, "splat");
          return nullptr;
        case Intrinsic::SimdF32x8Add:
          intrinsics.codegenSimdF32(operands, 8, "add");
          return nullptr;
        case Intrinsic::SimdF32x8Sub:
          intrinsics.codegenSimdF32(operands, 8, "sub");
          return nullptr;
        case Intrinsic::SimdF32x8Mul:
          intrinsics.codegenSimdF32(operands, 8, "mul");
          return nullptr;
        case Intrinsic::SimdF32x8Fma:
          intrinsics.codegenSimdF32(operands, 8, "fma");
          return nullptr;
        case Intrinsic::SimdF32x8MulAdd:
          intrinsics.codegenSimdF32(operands, 8, "mul_add");
          return nullptr;
        case Intrinsic::Malloc:
          return intrinsics.codegenMallocIntrinsic(operands[0]);
        case Intrinsic::Free:
          intrinsics.codegenFreeIntrinsic(operands[0]);
          return nullptr;
        case Intrinsic::Memcpy:
          intrinsics.codegenMemcpyIntrinsic(operands[0], operands[1],
                                            operands[2]);
          return nullptr;
        case Intrinsic::Memmove:
          intrinsics.codegenMemmoveIntrinsic(operands[0], operands[1],
                                             operands[2]);
          return nullptr;
        case Intrinsic::Memset:
          intrinsics.codegenMemsetIntrinsic(operands[0], operands[1],
                                            operands[2]);
          return nullptr;
        case Intrinsic::PtrOffset:
          return intrinsics.codegenPtrOffsetIntrinsic(operands[0], operands[1]);
        case Intrinsic::LoadI64:
          return intrinsics.codegenLoadI64Intrinsic(operands[0], operands[1]);
        case Intrinsic::StoreI64:
          intrinsics.codegenStoreI64Intrinsic(operands[0], operands[1],
                                              operands[2]);
          return nullptr;
        case Intrinsic::AlignedAlloc:
          return intrinsics.codegenAlignedAllocIntrinsic(operands[0],
                                                         operands[1]);
        case Intrinsic::AlignmentPadding:
          return intrinsics.codegenAlignmentPaddingIntrinsic(operands[0],
                                                             operands[1]);
        case Intrinsic::MulHiU64:
          return intrinsics.codegenMulHiU64Intrinsic(operands[0], operands[1]);
        case Intrinsic::CtlzU64:
        case Intrinsic::CttzU64:
          return intrinsics.codegenCountZerosIntrinsic(
              operands[0], intrinsic.operation == Intrinsic::CtlzU64);
        case Intrinsic::BswapU16:
        case Intrinsic::BswapU32:
        case Intrinsic::BswapU64:
          return intrinsics.codegenBswapIntrinsic(
              operands[0], program.types().getTypeRecord(node.type).bitWidth);
        default:
          sun::support::logAndThrowError(
              "Unsupported checked compiler operation");
      }
    }
    case SemanticNodeKind::TypeTest:
      return llvm::ConstantInt::get(
          typeResolver.resolve(program, node.type),
          static_cast<const TypeTestNode&>(node).matches);
    case SemanticNodeKind::TypeQuery: {
      const auto& query = static_cast<const TypeQueryNode&>(node);
      auto* storage = typeResolver.resolve(program, query.queriedType);
      const auto& layout = module->getDataLayout();
      const auto value = query.alignment
                             ? layout.getABITypeAlign(storage).value()
                             : layout.getTypeAllocSize(storage).getFixedValue();
      return llvm::ConstantInt::get(typeResolver.resolve(program, node.type),
                                    value);
    }
    case SemanticNodeKind::Compare: {
      const auto& comparison = static_cast<const CompareNode&>(node);
      auto* left = codegen(comparison.left);
      auto* right = codegen(comparison.right);
      llvm::CmpInst::Predicate predicate;
      switch (comparison.operation) {
        case ComparisonOperation::FloatEqual:
          return ctx.builder->CreateFCmpOEQ(left, right);
        case ComparisonOperation::FloatNotEqual:
          return ctx.builder->CreateFCmpONE(left, right);
        case ComparisonOperation::FloatLess:
          return ctx.builder->CreateFCmpULT(left, right);
        case ComparisonOperation::FloatLessEqual:
          return ctx.builder->CreateFCmpULE(left, right);
        case ComparisonOperation::FloatGreater:
          return ctx.builder->CreateFCmpUGT(left, right);
        case ComparisonOperation::FloatGreaterEqual:
          return ctx.builder->CreateFCmpUGE(left, right);
        case ComparisonOperation::Equal:
          predicate = llvm::CmpInst::ICMP_EQ;
          break;
        case ComparisonOperation::NotEqual:
          predicate = llvm::CmpInst::ICMP_NE;
          break;
        case ComparisonOperation::Less:
          predicate = comparison.isUnsigned ? llvm::CmpInst::ICMP_ULT
                                            : llvm::CmpInst::ICMP_SLT;
          break;
        case ComparisonOperation::LessEqual:
          predicate = comparison.isUnsigned ? llvm::CmpInst::ICMP_ULE
                                            : llvm::CmpInst::ICMP_SLE;
          break;
        case ComparisonOperation::Greater:
          predicate = comparison.isUnsigned ? llvm::CmpInst::ICMP_UGT
                                            : llvm::CmpInst::ICMP_SGT;
          break;
        case ComparisonOperation::GreaterEqual:
          predicate = comparison.isUnsigned ? llvm::CmpInst::ICMP_UGE
                                            : llvm::CmpInst::ICMP_SGE;
          break;
        default:
          sun::support::logAndThrowError("Unsupported checked comparison");
      }
      return ctx.builder->CreateICmp(predicate, left, right);
    }
    case SemanticNodeKind::Floating: {
      const auto& operation = static_cast<const FloatingNode&>(node);
      auto* left = codegen(operation.left);
      auto* right = operation.right ? codegen(operation.right) : nullptr;
      switch (operation.operation) {
        case FloatingOperation::Add:
          return ctx.builder->CreateFAdd(left, right);
        case FloatingOperation::Subtract:
          return ctx.builder->CreateFSub(left, right);
        case FloatingOperation::Multiply:
          return ctx.builder->CreateFMul(left, right);
        case FloatingOperation::Divide:
          return ctx.builder->CreateFDiv(left, right);
        case FloatingOperation::Negate:
          return ctx.builder->CreateFNeg(left);
      }
      sun::support::logAndThrowError(
          "Unsupported checked floating-point operation");
    }
    case SemanticNodeKind::IntegerBinary: {
      const auto& binary = static_cast<const IntegerBinaryNode&>(node);
      auto* left = codegen(binary.left);
      auto* right = codegen(binary.right);
      switch (binary.operation) {
        case IntegerBinaryOperation::Add:
          return ctx.builder->CreateAdd(left, right);
        case IntegerBinaryOperation::Subtract:
          return ctx.builder->CreateSub(left, right);
        case IntegerBinaryOperation::Multiply:
          return ctx.builder->CreateMul(left, right);
        case IntegerBinaryOperation::SignedDivide:
        case IntegerBinaryOperation::UnsignedDivide:
        case IntegerBinaryOperation::SignedRemainder:
        case IntegerBinaryOperation::UnsignedRemainder:
          return createIntDivRem(
              left, right,
              binary.operation == IntegerBinaryOperation::SignedRemainder ||
                  binary.operation == IntegerBinaryOperation::UnsignedRemainder,
              binary.operation == IntegerBinaryOperation::UnsignedDivide ||
                  binary.operation ==
                      IntegerBinaryOperation::UnsignedRemainder);
        case IntegerBinaryOperation::And:
          return ctx.builder->CreateAnd(left, right);
        case IntegerBinaryOperation::Or:
          return ctx.builder->CreateOr(left, right);
        case IntegerBinaryOperation::Xor:
          return ctx.builder->CreateXor(left, right);
        case IntegerBinaryOperation::ShiftLeft:
        case IntegerBinaryOperation::ShiftRight:
        case IntegerBinaryOperation::LogicalShiftRight:
          return support::createIntShift(
              *ctx.builder, left, right,
              binary.operation != IntegerBinaryOperation::ShiftLeft,
              binary.operation == IntegerBinaryOperation::LogicalShiftRight);
      }
      sun::support::logAndThrowError("Unsupported checked integer operation");
    }
    case SemanticNodeKind::Convert: {
      const auto& conversion = static_cast<const ConvertNode&>(node);
      if (conversion.conversionKind == ConversionKind::UpcastInterface) {
        auto source = program.tree().node(conversion.value).type;
        auto* address = codegen(conversion.value);
        if (!state_.semanticUnit().transfersOwnership(conversion.value)) {
          sun::support::logAndThrowError(
              "Interface upcast requires a semantic transfer");
        }
        auto* layout =
            LLVMValueLayouts::getOwnedInterfaceType(ctx.getContext());
        llvm::Value* owner = loadStorage(*ctx.builder, layout, address);
        scopes.markSemanticMoved(address, source);
        while (source != node.type) {
          const auto& contract = program.types().getTypeRecord(source);
          auto* table = ctx.builder->CreateExtractValue(owner, 2);
          auto* pointer = llvm::PointerType::getUnqual(ctx.getContext());
          auto* slot = ctx.builder->CreateGEP(
              pointer, table, ctx.builder->getInt64(contract.members.size()));
          owner = ctx.builder->CreateInsertValue(
              owner, ctx.builder->CreateLoad(pointer, slot), 2);
          source = contract.interfaces.front();
        }
        auto* result = materializeStructReturn(owner);
        scopes.trackSemanticAllocation(result, "interface.upcast", node.type);
        return result;
      }
      if (conversion.conversionKind == ConversionKind::PassValue ||
          conversion.conversionKind == ConversionKind::MethodResultView) {
        return codegen(conversion.value);
      }
      if (conversion.conversionKind == ConversionKind::DereferenceRawPointer) {
        return loadStorage(*ctx.builder,
                           typeResolver.resolve(program, node.type),
                           codegen(conversion.value));
      }
      if (conversion.conversionKind == ConversionKind::AddressOf ||
          conversion.conversionKind == ConversionKind::RawPointerAsReference) {
        auto* address = codegen(conversion.value);
        if (conversion.conversionKind ==
                ConversionKind::RawPointerAsReference &&
            isInterfaceReference(program, node.type)) {
          // Raw storage contains the complete owner. A borrowed view starts at
          // its receiver and dispatch table, after the allocation pointer.
          return ctx.builder->CreateStructGEP(
              LLVMValueLayouts::getOwnedInterfaceType(ctx.getContext()),
              address, 1);
        }
        return address;
      }
      if (conversion.conversionKind == ConversionKind::StaticToRawPointer) {
        return ctx.builder->CreateExtractValue(codegen(conversion.value), 0);
      }
      if (conversion.conversionKind == ConversionKind::NullToPointer) {
        return codegen(conversion.value);
      }
      if (conversion.conversionKind == ConversionKind::BorrowInterface ||
          ((conversion.conversionKind == ConversionKind::Borrow ||
            conversion.conversionKind == ConversionKind::BorrowMutable) &&
           isInterfaceReference(program, node.type))) {
        const auto& source = program.tree().node(conversion.value);
        auto* address = codegen(conversion.value);
        const auto* storage = &source;
        while (storage->kind() == SemanticNodeKind::Block ||
               storage->kind() == SemanticNodeKind::Unsafe) {
          const auto result =
              storage->kind() == SemanticNodeKind::Block
                  ? static_cast<const BlockNode&>(*storage).operations.back()
                  : static_cast<const UnsafeNode&>(*storage).body;
          storage = &program.tree().node(result);
        }
        if (isInterfaceValue(program, source.type) &&
            storage->kind() != SemanticNodeKind::Dereference) {
          address = ctx.builder->CreateStructGEP(
              LLVMValueLayouts::getOwnedInterfaceType(ctx.getContext()),
              address, 1);
        }
        if (source.type == program.types().getTypeRecord(node.type).element) {
          return address;
        }
        return classes.createSemanticInterfaceView(
            address, source.type,
            program.types().getTypeRecord(node.type).element);
      }
      if (conversion.conversionKind == ConversionKind::ArrayToView) {
        const auto& array = program.types().getTypeRecord(
            program.tree().node(conversion.value).type);
        return emitArrayView(codegen(conversion.value),
                             std::vector<size_t>(array.dimensions.begin(),
                                                 array.dimensions.end()));
      }
      if (conversion.conversionKind == ConversionKind::EnumToInteger ||
          conversion.conversionKind == ConversionKind::Borrow ||
          conversion.conversionKind == ConversionKind::BorrowMutable) {
        return codegen(conversion.value);
      }
      auto* value = codegen(conversion.value);
      auto* target = typeResolver.resolve(program, node.type);
      if (conversion.conversionKind == ConversionKind::Bitcast) {
        return ctx.builder->CreateBitCast(value, target);
      }
      if (conversion.floatingConversion) {
        switch (*conversion.floatingConversion) {
          case FloatingConversion::Extend:
            return ctx.builder->CreateFPExt(value, target);
          case FloatingConversion::Truncate:
            return ctx.builder->CreateFPTrunc(value, target);
          case FloatingConversion::FromSigned:
            return ctx.builder->CreateSIToFP(value, target);
          case FloatingConversion::FromUnsigned:
            return ctx.builder->CreateUIToFP(value, target);
          case FloatingConversion::ToSigned:
            return ctx.builder->CreateFPToSI(value, target);
          case FloatingConversion::ToUnsigned:
            return ctx.builder->CreateFPToUI(value, target);
        }
      }
      switch (*conversion.integerConversion) {
        case IntegerConversion::PreserveBits:
          return value;
        case IntegerConversion::SignExtend:
          return ctx.builder->CreateSExt(value, target);
        case IntegerConversion::ZeroExtend:
          return ctx.builder->CreateZExt(value, target);
        case IntegerConversion::Truncate:
          return ctx.builder->CreateTrunc(value, target);
      }
      sun::support::logAndThrowError("Unsupported checked integer conversion");
    }
    case SemanticNodeKind::Construct:
      return codegen(static_cast<const ConstructNode&>(node));
    case SemanticNodeKind::Index:
      return codegen(static_cast<const IndexNode&>(node));
    case SemanticNodeKind::ArrayQuery:
      return codegen(static_cast<const ArrayQueryNode&>(node));
    case SemanticNodeKind::Storage:
      return variables.codegen(static_cast<const StorageNode&>(node));
    case SemanticNodeKind::Field:
      return variables.codegen(static_cast<const FieldNode&>(node));
    case SemanticNodeKind::Materialize: {
      auto* value = codegen(static_cast<const MaterializeNode&>(node).value);
      if (isAggregateValue(program, node.type)) {
        return value;
      }
      auto* slot = createEntryBlockAlloca(
          ctx.builder->GetInsertBlock()->getParent(), "argument.temporary",
          typeResolver.resolve(program, node.type));
      storeStorage(*ctx.builder, value, slot);
      return slot;
    }
    case SemanticNodeKind::Dereference:
      return codegen(static_cast<const DereferenceNode&>(node).reference);
    case SemanticNodeKind::Load:
      return variables.codegen(static_cast<const LoadNode&>(node));
    case SemanticNodeKind::Assign:
      return variables.codegen(static_cast<const AssignNode&>(node));
    case SemanticNodeKind::Evaluate: {
      const auto& evaluation = static_cast<const EvaluateNode&>(node);
      std::vector<std::pair<SemanticNodeId, llvm::Value*>> previous;
      /** Restore enclosing operand bindings after the selected operation. */
      auto restore = llvm::make_scope_exit([&] {
        for (const auto& [binding, value] : previous) {
          if (value) {
            semanticValues_[binding] = value;
          } else {
            semanticValues_.erase(binding);
          }
        }
      });
      for (auto binding : evaluation.bindings) {
        auto existing = semanticValues_.find(binding);
        previous.emplace_back(binding, existing == semanticValues_.end()
                                           ? nullptr
                                           : existing->second);
        auto* value = codegen(binding);
        if (ctx.builder->GetInsertBlock()->getTerminator()) {
          return nullptr;
        }
        semanticValues_[binding] = value;
      }
      if (evaluation.operation) {
        codegen(evaluation.operation);
      }
      if (ctx.builder->GetInsertBlock()->getTerminator()) {
        return nullptr;
      }
      return codegen(evaluation.result);
    }
    case SemanticNodeKind::Closure: {
      const auto& closure = static_cast<const ClosureNode&>(node);
      auto* layout = typeResolver.resolve(program, node.type);
      llvm::Value* value = llvm::Constant::getNullValue(layout);
      if (closure.boundMethod) {
        value = ctx.builder->CreateInsertValue(
            value, functions_.semanticMethodThunk(closure.function, node.type),
            0);
        return ctx.builder->CreateInsertValue(
            value, codegen(closure.captures.front().value), 1);
      }
      value = ctx.builder->CreateInsertValue(
          value, functions.lookupFunctionById(closure.function), 0);
      if (!closure.captures.empty()) {
        std::vector<llvm::Type*> fields;
        std::vector<llvm::Value*> values;
        for (const auto& capture : closure.captures) {
          auto* captured = codegen(capture.value);
          const auto type = program.tree().node(capture.value).type;
          if (capture.mode == CaptureMode::Move &&
              isAggregateValue(program, type)) {
            if (!state_.semanticUnit().transfersOwnership(capture.value)) {
              sun::support::logAndThrowError(
                  "Owned capture requires a semantic transfer");
            }
            scopes.markSemanticMoved(captured, type);
            captured = loadStorage(
                *ctx.builder, typeResolver.resolve(program, type), captured);
          }
          values.push_back(captured);
          fields.push_back(captured->getType());
        }
        for (const auto& capture : closure.captures) {
          if (capture.mode == CaptureMode::Move &&
              needsDrop(program, program.tree().node(capture.value).type)) {
            fields.push_back(llvm::PointerType::getUnqual(ctx.getContext()));
          }
        }
        auto* environmentType = llvm::StructType::get(ctx.getContext(), fields);
        auto* environment =
            createEntryBlockAlloca(ctx.builder->GetInsertBlock()->getParent(),
                                   "lambda.environment", environmentType);
        size_t flagIndex = values.size();
        for (size_t i = 0; i < values.size(); ++i) {
          auto* slot =
              ctx.builder->CreateStructGEP(environmentType, environment, i);
          storeStorage(*ctx.builder, values[i], slot);
          const auto& capture = closure.captures[i];
          const auto type = program.tree().node(capture.value).type;
          if (capture.mode == CaptureMode::Move && needsDrop(program, type)) {
            auto* flags =
                scopes.trackSemanticCapture(slot, "lambda.capture", type);
            storeStorage(*ctx.builder, flags,
                         ctx.builder->CreateStructGEP(
                             environmentType, environment, flagIndex++));
          }
        }
        value = ctx.builder->CreateInsertValue(value, environment, 1);
      }
      return value;
    }
    case SemanticNodeKind::FunctionValue: {
      const auto selected =
          static_cast<const FunctionValueNode&>(node).function;
      auto* target = functions.lookupFunctionById(selected);
      if (program.declarations().getDefinedRecord(selected).definition !=
          DefinitionKind::Foreign) {
        return target;
      }
      const auto& signature = program.types().getTypeRecord(node.type);
      if (signature.isCVariadic) {
        if (externC.needsMarshalling(target)) {
          sun::support::logAndThrowError(
              "A variadic C callable with a rewritten ABI requires a direct "
              "call");
        }
        return target;
      }
      const auto name = target->getName().str() + ".sun.callable." +
                        std::to_string(selected.index());
      if (auto* existing = module->getFunction(name)) {
        return existing;
      }
      auto* thunk = llvm::Function::Create(
          typeResolver.resolveDirectFunctionSignature(program, node.type),
          llvm::GlobalValue::InternalLinkage, name, *module);
      llvm::IRBuilderBase::InsertPointGuard restoreInsertion(*ctx.builder);
      ctx.builder->SetInsertPoint(
          llvm::BasicBlock::Create(ctx.getContext(), "entry", thunk));
      ctx.builder->SetCurrentDebugLocation(llvm::DebugLoc());
      std::vector<abi::PreparedArg> arguments;
      for (auto& argument : thunk->args()) {
        arguments.push_back({&argument});
      }
      /** Preserve C argument attributes and aggregate marshalling behind a Sun
       * callable. */
      auto* result = externC.emitCall(
          target, arguments,
          [&](llvm::FunctionType* type, llvm::Value* callee,
              llvm::ArrayRef<llvm::Value*> values) -> llvm::Value* {
            return ctx.builder->CreateCall(type, callee, values);
          });
      if (thunk->getReturnType()->isVoidTy()) {
        ctx.builder->CreateRetVoid();
      } else {
        if (thunk->getReturnType()->isStructTy()) {
          result = loadStorage(*ctx.builder, thunk->getReturnType(), result);
        }
        ctx.builder->CreateRet(result);
      }
      functions.noteUserDefined(name);
      return thunk;
    }
    case SemanticNodeKind::Call: {
      const auto& call = static_cast<const CallNode&>(node);
      auto* callable = call.callable ? codegen(call.callable) : nullptr;
      std::vector<llvm::Value*> arguments;
      std::vector<std::pair<llvm::Value*, TypeId>> pendingOwners;
      for (auto argument : call.arguments) {
        auto* value = codegen(argument);
        const auto type = program.tree().node(argument).type;
        if (isAggregateValue(program, type)) {
          if (!state_.semanticUnit().transfersOwnership(argument)) {
            sun::support::logAndThrowError(
                "Array argument requires a semantic transfer");
          }
          pendingOwners.emplace_back(value, type);
          value = loadStorage(*ctx.builder, typeResolver.resolve(program, type),
                              value, "array.argument");
        }
        arguments.push_back(value);
      }
      for (const auto& [storage, type] : pendingOwners) {
        scopes.markSemanticMoved(storage, type);
      }
      if (callable) {
        if (program.types().getTypeRecord(call.signature).kind ==
            TypeKind::Lambda) {
          auto* closure =
              createEntryBlockAlloca(ctx.builder->GetInsertBlock()->getParent(),
                                     "call.closure", callable->getType());
          storeStorage(*ctx.builder, callable, closure);
          arguments.insert(arguments.begin(), closure);
          callable = ctx.builder->CreateExtractValue(callable, 0);
        }
        auto* result = exceptions.emitPossiblyThrowingCall(
            typeResolver.resolveDirectFunctionSignature(program,
                                                        call.signature),
            callable, arguments,
            program.types().getTypeRecord(call.signature).canThrow, "");
        auto* value =
            (program.types().getTypeRecord(node.type).kind ==
                 TypeKind::StaticPointer ||
             program.types().getTypeRecord(node.type).kind == TypeKind::Lambda)
                ? result
                : materializeStructReturn(result);
        scopes.trackSemanticAllocation(value, "call.result", node.type);
        return value;
      }
      if (call.interfaceSlot) {
        auto* view = loadStorage(
            *ctx.builder,
            LLVMValueLayouts::getBorrowedInterfaceType(ctx.getContext()),
            arguments.front());
        auto* table = ctx.builder->CreateExtractValue(view, 1);
        auto* pointer = llvm::PointerType::getUnqual(ctx.getContext());
        auto* slot = ctx.builder->CreateGEP(
            pointer, table, ctx.builder->getInt64(*call.interfaceSlot));
        auto* target = loadStorage(*ctx.builder, pointer, slot);
        arguments.front() = materializeMethodClosure(
            target, ctx.builder->CreateExtractValue(view, 0),
            "interface.closure");
        auto* result = exceptions.emitPossiblyThrowingCall(
            typeResolver.resolveDirectFunctionSignature(program,
                                                        call.signature),
            target, arguments,
            program.types().getTypeRecord(call.signature).canThrow, "");
        auto* value =
            (program.types().getTypeRecord(node.type).kind ==
                 TypeKind::StaticPointer ||
             program.types().getTypeRecord(node.type).kind == TypeKind::Lambda)
                ? result
                : materializeStructReturn(result);
        scopes.trackSemanticAllocation(value, "interface.result", node.type);
        return value;
      }
      auto* target = functions.lookupFunctionById(call.callee);
      if (state_.semanticUnit()
              .declarations()
              .getDefinedRecord(call.callee)
              .definition == DefinitionKind::Foreign) {
        std::vector<abi::PreparedArg> prepared;
        for (auto* argument : arguments) {
          prepared.push_back({argument});
        }
        /** Emit the call using the existing C ABI's selected attributes. */
        auto* result = externC.emitCall(
            target, prepared,
            [&](llvm::FunctionType* signature, llvm::Value* callee,
                llvm::ArrayRef<llvm::Value*> values) -> llvm::Value* {
              return ctx.builder->CreateCall(signature, callee, values);
            });
        const auto& output = program.types().getTypeRecord(node.type);
        if (output.kind == TypeKind::Reference &&
            program.types().getTypeRecord(output.element).kind ==
                TypeKind::Array &&
            program.types().getTypeRecord(output.element).dimensions.empty()) {
          return loadStorage(*ctx.builder,
                             typeResolver.resolve(program, node.type), result);
        }
        scopes.trackSemanticAllocation(result, "foreign.result", node.type);
        return result;
      }
      auto* receiver = arguments.empty() ? nullptr : arguments.front();
      const auto owner =
          program.declarations().getDefinedRecord(call.callee).owner;
      if (owner && (program.declarations().getDefinedRecord(owner).getKind() ==
                        DeclarationKind::Class ||
                    program.declarations().getDefinedRecord(owner).getKind() ==
                        DeclarationKind::Interface)) {
        arguments.front() =
            materializeMethodClosure(target, receiver, "method.closure");
      }
      auto* result = exceptions.emitPossiblyThrowingCall(
          target->getFunctionType(), target, arguments,
          program.types().getTypeRecord(call.signature).canThrow, "");
      if (state_.semanticUnit().suppressesCleanup(id)) {
        scopes.markSemanticMoved(
            receiver,
            program.types()
                .getTypeRecord(
                    program.types().getTypeRecord(call.signature).receiver)
                .element);
      }
      auto* value =
          (program.types().getTypeRecord(node.type).kind ==
               TypeKind::StaticPointer ||
           program.types().getTypeRecord(node.type).kind == TypeKind::Lambda)
              ? result
              : materializeStructReturn(result);
      scopes.trackSemanticAllocation(value, "call.result", node.type);
      return value;
    }
    case SemanticNodeKind::Throw:
      return exceptions.codegen(static_cast<const ThrowNode&>(node));
    case SemanticNodeKind::Try:
      return exceptions.codegen(static_cast<const TryNode&>(node));
    case SemanticNodeKind::Return:
      return functions_.codegen(static_cast<const ReturnNode&>(node));
    case SemanticNodeKind::Loop:
      return loops.codegen(static_cast<const LoopNode&>(node));
    case SemanticNodeKind::LoopExit:
      return loops.codegen(static_cast<const LoopExitNode&>(node));
    case SemanticNodeKind::Match:
      return codegen(static_cast<const MatchNode&>(node));
    case SemanticNodeKind::Branch:
      return codegen(static_cast<const BranchNode&>(node));
    case SemanticNodeKind::Unsafe:
      return codegen(static_cast<const UnsafeNode&>(node).body);
    case SemanticNodeKind::Block: {
      scopes.push(state_.position(node.origin));
      /** Close the lexical scope before returning to the enclosing operation.
       */
      auto restoreScope = llvm::make_scope_exit([&] { scopes.pop(); });
      llvm::Value* value = nullptr;
      for (auto operation : static_cast<const BlockNode&>(node).operations) {
        if (ctx.builder->GetInsertBlock()->getTerminator()) {
          break;
        }
        value = codegen(operation);
      }
      if (value && node.category == ValueCategory::Value &&
          needsDrop(program, node.type) &&
          !ctx.builder->GetInsertBlock()->getTerminator()) {
        auto* layout = typeResolver.resolve(program, node.type);
        auto* result = createEntryBlockAlloca(
            ctx.builder->GetInsertBlock()->getParent(), "block.result", layout);
        storeStorage(*ctx.builder, loadStorage(*ctx.builder, layout, value),
                     result);
        scopes.markSemanticMoved(value, node.type);
        restoreScope.release();
        scopes.pop();
        scopes.trackSemanticAllocation(result, "block.result", node.type);
        return result;
      }
      return node.category == ValueCategory::Statement ? nullptr : value;
    }
    default:
      sun::support::logAndThrowError("Unsupported checked semantic operation");
  }
}

}  // namespace sun::codegen
