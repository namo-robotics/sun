/** Lowers source exceptions to bounded storage and table-based native
 * unwinding. */
#include <llvm/ADT/ArrayRef.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/Twine.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/Constant.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Metadata.h>
#include <llvm/Support/Alignment.h>
#include <llvm/Support/Casting.h>

#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

#include "abi/exception_layout.h"
#include "abi/lowering_descriptors.h"
#include "codegen/codegen_visitor.h"
#include "codegen/exceptions/exception_generator.h"
#include "codegen/exceptions/storage_types.h"
#include "codegen/llvm_value_layouts.h"
#include "intrinsics/intrinsic.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/TargetParser/Triple.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/intrinsic_node.h"
#include "semantic_analysis/program/nodes/throw_node.h"
#include "semantic_analysis/program/nodes/try_node.h"
#include "support/error.h"
#include "support/source_location.h"

/** Generates exception descriptors, transfer operations, and handler tables. */
namespace sun::codegen::exceptions {
using namespace llvm;
using sun::support::logAndThrowError;
/** Names the target-independent layout contract shared with the native runtime.
 */
namespace layout = sun::abi::exceptions;

/** Records the source spelling of a throw for the compiler's address index. */
static void recordThrowSource(Module& module,
                              const sun::support::SourceLocation& location,
                              const std::string& typeName) {
  auto& context = module.getContext();
  auto* line = ConstantInt::get(Type::getInt32Ty(context), location.line);
  auto* site = MDNode::get(
      context, {MDString::get(context, location.filePath.value_or("")),
                ConstantAsMetadata::get(line),
                MDString::get(context, "throw " + typeName + "()")});
  module.getOrInsertNamedMetadata("sun.trace.throws")->addOperand(site);
}

void ExceptionGenerator::emitExceptionTermination(Value* exception) {
  auto& builder = *ctx.builder;
  auto* call = builder.CreateCall(
      module->getOrInsertFunction("sun_eh_terminate_exception",
                                  builder.getVoidTy(), builder.getPtrTy()),
      {exception});
  call->setDoesNotReturn();
  call->setDoesNotThrow();
  builder.CreateUnreachable();
}

AllocaInst* ExceptionGenerator::exceptionStorage(Type* type,
                                                 const Twine& name) {
  auto* function = ctx.builder->GetInsertBlock()->getParent();
  auto* storage = gen_.createEntryBlockAlloca(function, name.str(), type);
  storage->setAlignment(Align(layout::alignment));
  return storage;
}

Constant* ExceptionGenerator::exceptionDescriptor(
    sun::semantic_analysis::program::TypeId type) {
  using namespace sun::semantic_analysis::program;
  using sun::semantic_analysis::ClassDeclarationRecord;
  const auto& program = state_.semanticUnit();
  const auto& nominal = program.types().getTypeRecord(type);
  const auto& declaration =
      program.declarations().getDefinedRecord<ClassDeclarationRecord>(
          nominal.declaration);
  const Triple target(Triple::normalize(module->getTargetTriple()));
  if ((target.getArch() != Triple::x86_64 &&
       target.getArch() != Triple::aarch64) ||
      (!target.isOSDarwin() && !target.isOSLinux())) {
    logAndThrowError(
        "Native exceptions require a supported 64-bit Linux or Darwin target");
  }
  auto* payload = state_.typeResolver.resolve(program, type);
  const auto& data = module->getDataLayout();
  const auto size = data.getTypeAllocSize(payload).getFixedValue();
  const auto alignment = data.getABITypeAlign(payload).value();
  if (!declaration.isException || size > layout::payloadCapacity ||
      alignment > layout::alignment) {
    logAndThrowError("Exception '" + declaration.name +
                     "' exceeds the bounded payload layout");
  }
  auto identity = program.artifactIdentity(nominal.declaration);
  identity += ":sun-exception-v2:" + std::to_string(size) + ":" +
              std::to_string(alignment);
  identity += declaration.exceptionFieldSignature;
  const auto name = "sun.exception." + identity;
  if (auto* existing = module->getNamedGlobal(name)) {
    return existing;
  }
  auto& builder = *ctx.builder;
  auto* pointer = builder.getPtrTy();
  auto* descriptorType = StructType::get(pointer, pointer, builder.getInt32Ty(),
                                         builder.getInt32Ty(), pointer);
  Constant* parent = declaration.exceptionParent
                         ? exceptionDescriptor(declaration.exceptionParent)
                         : ConstantPointerNull::get(pointer);
  return new GlobalVariable(
      *module, descriptorType, true, GlobalValue::PrivateLinkage,
      ConstantStruct::get(
          descriptorType,
          {builder.CreateGlobalString(identity, "exception.identity"), parent,
           builder.getInt32(size), builder.getInt32(alignment),
           builder.CreateGlobalString(declaration.name, "exception.name")}),
      name);
}

void ExceptionGenerator::emitNativeCleanup(std::size_t depth) {
  scopes().emitCleanupToDepth(depth, true);
}

void ExceptionGenerator::protectDestructor(Function* function) {
  function->addFnAttr("sun.destructor");
  IRBuilderBase::InsertPointGuard guard(*ctx.builder);
  auto& builder = *ctx.builder;
  builder.SetInsertPoint(&function->getEntryBlock(),
                         function->getEntryBlock().begin());
  auto* nested = builder.CreateAlloca(
      storageTypes(*module, ctx.exceptionTraceDepth).record, nullptr,
      "destructor.exception");
  nested->setAlignment(Align(layout::alignment));
  auto push = module->getOrInsertFunction("sun_eh_push", builder.getPtrTy(),
                                          builder.getPtrTy());
  auto pop = module->getOrInsertFunction("sun_eh_pop", builder.getVoidTy(),
                                         builder.getPtrTy());
  auto* previous = builder.CreateCall(push, {nested});
  // Return instructions follow generated cleanup, including cleanup for early
  // returns.
  for (auto& block : *function) {
    if (auto* result = dyn_cast_or_null<ReturnInst>(block.getTerminator())) {
      builder.SetInsertPoint(result);
      builder.SetCurrentDebugLocation(result->getDebugLoc());
      builder.CreateCall(pop, {previous});
    }
  }
}

void ExceptionGenerator::omitInfallibleDestructorStorage() {
  std::unordered_set<const Function*> initiating;
  bool changed;
  do {
    changed = false;
    for (const auto& function : *module) {
      if (initiating.contains(&function)) {
        continue;
      }
      bool mayInitiate = function.isDeclaration();
      for (const auto& block : function) {
        for (const auto& instruction : block) {
          const auto* call = dyn_cast<CallBase>(&instruction);
          if (!call) {
            continue;
          }
          const auto* callee = call->getCalledFunction();
          if (callee && (callee->isIntrinsic() ||
                         (callee->isDeclaration() &&
                          (callee->getName() == "sun_eh_push" ||
                           callee->getName() == "sun_eh_pop" ||
                           callee->getName() == "sun_eh_take" ||
                           callee->getName() == "sun_eh_report" ||
                           callee->getName() == "sun_eh_initialize" ||
                           callee->getName() == "sun_eh_print_trace" ||
                           callee->getName() == "sun_eh_terminate_exception" ||
                           callee->getName() == "sun_eh_terminate")))) {
            continue;
          }
          if (!callee || callee->isDeclaration() ||
              initiating.contains(callee)) {
            mayInitiate = true;
          }
        }
      }
      if (mayInitiate) {
        changed |= initiating.insert(&function).second;
      }
    }
  } while (changed);
  for (auto& function : *module) {
    if (!function.hasFnAttribute("sun.destructor") ||
        initiating.contains(&function)) {
      continue;
    }
    SmallVector<CallInst*> pushes;
    for (auto& block : function) {
      for (auto& instruction : block) {
        auto* call = dyn_cast<CallInst>(&instruction);
        if (!call || !call->getCalledFunction()) {
          continue;
        }
        if (call->getCalledFunction()->getName() == "sun_eh_push") {
          pushes.push_back(call);
        }
      }
    }
    // Imported optimized bodies can contain several inlined destructor records.
    // Remove each selection only with the restorations that use its saved
    // target.
    for (auto* push : pushes) {
      SmallVector<CallInst*> pops;
      bool paired = true;
      for (auto* user : push->users()) {
        auto* pop = dyn_cast<CallInst>(user);
        if (!pop || !pop->getCalledFunction() ||
            pop->getCalledFunction()->getName() != "sun_eh_pop" ||
            pop->arg_size() != 1 || pop->getArgOperand(0) != push) {
          paired = false;
          break;
        }
        pops.push_back(pop);
      }
      if (!paired) {
        continue;
      }
      auto* storage = dyn_cast<AllocaInst>(push->getArgOperand(0));
      for (auto* pop : pops) {
        pop->eraseFromParent();
      }
      push->eraseFromParent();
      if (storage && storage->use_empty()) {
        storage->eraseFromParent();
      }
    }
  }
}

Value* ExceptionGenerator::emitTraceOperation(
    const sun::semantic_analysis::program::IntrinsicNode& operation) {
  using sun::intrinsics::Intrinsic;
  auto& builder = *ctx.builder;
  const auto location = state_.position(operation.origin);
  state_.debugInfo.attachExpressionLocation(builder, location);
  if (operation.operation == Intrinsic::ReportStackTrace) {
    auto* report = builder.CreateCall(module->getOrInsertFunction(
        "sun_report_stack_trace", builder.getVoidTy()));
    report->setDoesNotThrow();
    report->setTailCallKind(CallInst::TCK_NoTail);
    return report;
  }
  if (operation.operation == Intrinsic::ReportException ||
      operation.operation == Intrinsic::ReportUnhandledException) {
    return reportCurrentException(
        location, operation.operation == Intrinsic::ReportUnhandledException);
  }
  Value* retained = nullptr;
  auto* function = builder.GetInsertBlock()->getParent();
  for (auto active = nativeCatches_.rbegin(); active != nativeCatches_.rend();
       ++active) {
    if (active->function == function &&
        active->semanticBinding == operation.exceptionBinding) {
      retained = active->record;
      break;
    }
  }
  if (!retained) {
    logAndThrowError(
        "Exception trace extraction requires a direct active catch binding",
        location);
  }
  if (operation.operation == Intrinsic::ExceptionTraceStatus) {
    auto* address = builder.CreateConstGEP1_64(builder.getInt8Ty(), retained,
                                               layout::traceStatusOffset);
    return builder.CreateLoad(builder.getInt32Ty(), address);
  }
  auto* frames = builder.CreateConstGEP1_64(builder.getInt8Ty(), retained,
                                            layout::traceFramesOffset);
  auto* dimensions = builder.CreateConstGEP1_64(builder.getInt8Ty(), retained,
                                                layout::traceOffset);
  Value* array =
      UndefValue::get(LLVMValueLayouts::getArrayViewType(ctx.getContext()));
  array = builder.CreateInsertValue(array, frames, 0);
  array = builder.CreateInsertValue(array, builder.getInt32(1), 1);
  return builder.CreateInsertValue(array, dimensions, 2);
}

Value* ExceptionGenerator::reportCurrentException(
    const sun::support::SourceLocation& location, bool unhandled) {
  auto& builder = *ctx.builder;
  auto* function = builder.GetInsertBlock()->getParent();
  for (auto active = nativeCatches_.rbegin(); active != nativeCatches_.rend();
       ++active) {
    if (active->function == function) {
      return builder.CreateCall(
          module->getOrInsertFunction("sun_eh_report", builder.getVoidTy(),
                                      builder.getPtrTy(), builder.getInt32Ty()),
          {active->record, builder.getInt32(unhandled)});
    }
  }
  logAndThrowError("_report_exception requires an active catch handler",
                   location);
}

Value* ExceptionGenerator::emitNativeCall(FunctionType* type, Value* callee,
                                          ArrayRef<Value*> args,
                                          const Twine& name) {
  auto& builder = *ctx.builder;
  auto* function = builder.GetInsertBlock()->getParent();
  std::vector<NativeHandler> handlers;
  for (auto handler = nativeHandlers_.rbegin();
       handler != nativeHandlers_.rend(); ++handler) {
    if (handler->function != function) {
      continue;
    }
    handlers.push_back(*handler);
    // An inner catch-all handles every exception before outer handlers can
    // match.
    if (handler->type->isNullValue()) {
      break;
    }
  }
  const auto depth = scopes().functionBoundaryDepth();
  const bool canEscape = state_.frame.canError;
  const auto callName = type->getReturnType()->isVoidTy() ? Twine("") : name;
  const auto abi = sun::abi::CallDescriptor::forCall(type, callee);
  if (handlers.empty() && !scopes().hasLiveOwners(depth) && canEscape) {
    auto* call = builder.CreateCall(type, callee, args, callName);
    abi.apply(*call);
    return call;
  }
  ensurePersonality(function);
  auto* continuation =
      BasicBlock::Create(ctx.getContext(), "invoke.cont", function);
  auto* unwind =
      BasicBlock::Create(ctx.getContext(), "exception.pad", function);
  auto* invoke =
      builder.CreateInvoke(type, callee, continuation, unwind, args, callName);
  abi.apply(*invoke);
  builder.SetInsertPoint(unwind);
  auto* resultType = StructType::get(builder.getPtrTy(), builder.getInt32Ty());
  auto* pad = builder.CreateLandingPad(resultType, handlers.size() + 1);
  pad->setCleanup(true);
  for (const auto& handler : handlers) {
    pad->addClause(handler.type);
  }
  if (!canEscape) {
    pad->addClause(ConstantPointerNull::get(builder.getPtrTy()));
  }
  auto* exception = builder.CreateExtractValue(pad, 0);
  auto* selector = builder.CreateExtractValue(pad, 1);
  for (const auto& handler : handlers) {
    auto* selected =
        BasicBlock::Create(ctx.getContext(), "catch.cleanup", function);
    auto* next = BasicBlock::Create(ctx.getContext(), "catch.next", function);
    auto* id = builder.CreateCall(
        Intrinsic::getOrInsertDeclaration(module, Intrinsic::eh_typeid_for,
                                          {builder.getPtrTy()}),
        {handler.type});
    builder.CreateCondBr(builder.CreateICmpEQ(selector, id), selected, next);
    builder.SetInsertPoint(selected);
    emitNativeCleanup(handler.depth);
    handler.exception->addIncoming(exception, builder.GetInsertBlock());
    builder.CreateBr(handler.block);
    builder.SetInsertPoint(next);
  }
  if (canEscape) {
    emitNativeCleanup(depth);
    builder.CreateResume(pad);
  } else {
    emitExceptionTermination(exception);
  }
  builder.SetInsertPoint(continuation);
  return invoke;
}

Value* ExceptionGenerator::codegen(
    const sun::semantic_analysis::program::ThrowNode& statement) {
  auto& builder = *ctx.builder;
  auto* function = builder.GetInsertBlock()->getParent();
  Value* record = nullptr;
  for (auto active = nativeCatches_.rbegin(); active != nativeCatches_.rend();
       ++active) {
    if (active->function == function &&
        (!statement.value ||
         (statement.rethrowBinding &&
          statement.rethrowBinding == active->semanticBinding))) {
      record = active->record;
      break;
    }
  }
  if (record) {
    auto raise = module->getOrInsertFunction(
        "sun_eh_raise", builder.getVoidTy(), builder.getPtrTy());
    emitPossiblyThrowingCall(raise, {record}, true, "");
  } else {
    if (!statement.value) {
      logAndThrowError("No active exception to rethrow",
                       state_.position(statement.origin));
    }
    const auto& program = state_.semanticUnit();
    const auto type = program.tree().node(statement.value).type;
    auto* descriptor = exceptionDescriptor(type);
    auto* source = gen_.codegen(statement.value);
    const auto location = state_.position(statement.origin);
    state_.debugInfo.attachExpressionLocation(builder, location);
    recordThrowSource(
        *module, location,
        program.declarations()
            .getDefinedRecord(program.types().getTypeRecord(type).declaration)
            .name);
    auto raise =
        module->getOrInsertFunction("sun_eh_throw", builder.getVoidTy(),
                                    builder.getPtrTy(), builder.getPtrTy());
    auto* call =
        emitPossiblyThrowingCall(raise, {descriptor, source}, true, "");
    if (auto* direct = dyn_cast<CallInst>(call)) {
      direct->setTailCallKind(CallInst::TCK_NoTail);
    }
  }
  builder.CreateUnreachable();
  return nullptr;
}

Value* ExceptionGenerator::codegen(
    const sun::semantic_analysis::program::TryNode& statement) {
  const auto& program = state_.semanticUnit();
  auto& builder = *ctx.builder;
  auto* function = builder.GetInsertBlock()->getParent();
  auto* continuation =
      BasicBlock::Create(ctx.getContext(), "try.end", function);
  std::vector<NativeHandler> handlers;
  for (const auto& source : statement.handlers) {
    Constant* type =
        source.binding
            ? exceptionDescriptor(program.declarations()
                                      .getDefinedRecord(source.binding)
                                      .getType())
            : ConstantPointerNull::get(builder.getPtrTy());
    auto* block = BasicBlock::Create(ctx.getContext(), "catch.body", function);
    auto* exception =
        PHINode::Create(builder.getPtrTy(), 0, "caught.record", block);
    handlers.push_back({function, type, block, exception, scopes().size()});
  }
  const auto saved = nativeHandlers_.size();
  for (auto handler = handlers.rbegin(); handler != handlers.rend();
       ++handler) {
    nativeHandlers_.push_back(*handler);
  }
  gen_.codegen(statement.body);
  if (!builder.GetInsertBlock()->getTerminator()) {
    builder.CreateBr(continuation);
  }
  nativeHandlers_.resize(saved);
  for (size_t i = 0; i < handlers.size(); ++i) {
    const auto& source = statement.handlers[i];
    builder.SetInsertPoint(handlers[i].block);
    auto* caught =
        exceptionStorage(storageTypes(*module, ctx.exceptionTraceDepth).value,
                         "caught.exception");
    auto take =
        module->getOrInsertFunction("sun_eh_take", builder.getVoidTy(),
                                    builder.getPtrTy(), builder.getPtrTy());
    builder.CreateCall(take, {handlers[i].exception, caught});
    if (source.binding) {
      gen_.variableGenerator().bindSemanticPayload(
          source.binding,
          builder.CreateConstGEP1_64(builder.getInt8Ty(), caught,
                                     layout::payloadOffset));
    }
    nativeCatches_.push_back({function, caught, source.binding});
    gen_.codegen(source.body);
    nativeCatches_.pop_back();
    if (!builder.GetInsertBlock()->getTerminator()) {
      builder.CreateBr(continuation);
    }
  }
  builder.SetInsertPoint(continuation);
  if (pred_empty(continuation)) {
    builder.CreateUnreachable();
  }
  return nullptr;
}

Function* ExceptionGenerator::wrapMain(
    Function* target, const sun::support::SourceLocation& location) {
  target->setName("__sun_main_result_body");
  auto* wrapper = Function::Create(
      target->getFunctionType(), GlobalValue::ExternalLinkage, "main", *module);
  auto& builder = *ctx.builder;
  CodegenState::ReturnGuard restoreReturn(state_);
  state_.frame.canError = false;
  builder.SetInsertPoint(
      BasicBlock::Create(ctx.getContext(), "entry", wrapper));
  state_.debugInfo.enterFunction(builder, wrapper, "sun_main_exception_entry",
                                 location);
  state_.debugInfo.attachExpressionLocation(builder, location);
  scopes().push().isFunctionBoundary = true;
  auto* handler =
      BasicBlock::Create(ctx.getContext(), "main.exception", wrapper);
  auto* exception =
      PHINode::Create(builder.getPtrTy(), 0, "caught.record", handler);
  nativeHandlers_.push_back({wrapper,
                             ConstantPointerNull::get(builder.getPtrTy()),
                             handler, exception, scopes().size()});
  std::vector<Value*> arguments;
  for (auto& argument : wrapper->args()) {
    arguments.push_back(&argument);
  }
  auto* result = emitPossiblyThrowingCall(target->getFunctionType(), target,
                                          arguments, true, "");
  nativeHandlers_.pop_back();
  if (target->getReturnType()->isVoidTy()) {
    builder.CreateRetVoid();
  } else {
    builder.CreateRet(result);
  }
  builder.SetInsertPoint(handler);
  auto* caught = exceptionStorage(
      storageTypes(*module, ctx.exceptionTraceDepth).value, "main.caught");
  auto take =
      module->getOrInsertFunction("sun_eh_take", builder.getVoidTy(),
                                  builder.getPtrTy(), builder.getPtrTy());
  builder.CreateCall(take, {exception, caught});
  nativeCatches_.push_back({wrapper, caught, {}});
  reportCurrentException(location, true);
  nativeCatches_.pop_back();
  builder.CreateCall(module->getOrInsertFunction("exit", builder.getVoidTy(),
                                                 builder.getInt32Ty()),
                     {builder.getInt32(1)});
  builder.CreateUnreachable();
  scopes().pop();
  state_.debugInfo.exitFunction(wrapper);
  gen_.noteUserDefinedFunction(target->getName().str());
  gen_.noteUserDefinedFunction("main");
  return wrapper;
}

}  // namespace sun::codegen::exceptions
