/** @file Emits resolved functions through the existing function generator. */
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Type.h>

#include <vector>

#include "abi/lowering_descriptors.h"
#include "codegen/abi/c_abi.h"
#include "codegen/codegen_visitor.h"
#include "codegen/functions/function_generator.h"
#include "codegen/storage_access.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declarations/definition_kind.h"
#include "semantic_analysis/declarations/records/callable_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/return_node.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"
#include "support/error.h"

/** Emits functions, closures and returns using shared backend state. */
namespace sun::codegen::functions {
using namespace semantic_analysis::program;
using sun::semantic_analysis::CallableDeclarationRecord;
using sun::semantic_analysis::ClassDeclarationRecord;
using sun::semantic_analysis::DeclarationKind;
using sun::semantic_analysis::DefinitionKind;
using sun::semantic_analysis::EnumDeclarationRecord;

void FunctionGenerator::forwardDeclareFunction(
    semantic_analysis::program::DeclarationId id) {
  const auto& program = state_.semanticUnit();
  const auto& declaration =
      program.declarations().getDefinedRecord<CallableDeclarationRecord>(id);
  const auto& symbol = declaration.externalSymbol;
  if (declaration.definition == DefinitionKind::Foreign) {
    const auto& signature = program.types().getTypeRecord(declaration.type);
    abi::SignednessInfo signs;
    /** Use the integer representation when a C parameter or result is an enum.
     */
    const auto signedInteger = [&](TypeId id) {
      const auto* type = &program.types().getTypeRecord(id);
      if (type->kind == TypeKind::Nominal &&
          program.declarations()
                  .getDefinedRecord(type->declaration)
                  .getKind() == DeclarationKind::Enum) {
        type = &program.types().getTypeRecord(
            program.declarations()
                .getDefinedRecord<EnumDeclarationRecord>(type->declaration)
                .underlyingType);
      }
      return type->kind == TypeKind::Integer && type->isSigned;
    };
    signs.retSigned = signedInteger(signature.result);
    std::vector<llvm::Type*> parameters;
    for (auto id : signature.parameters) {
      signs.paramSigned.push_back(signedInteger(id));
      parameters.push_back(state_.typeResolver.resolve(program, id));
    }
    auto* function = externC().declare(
        symbol,
        "declaration '" + declaration.name + "' at " +
            state_.position(declaration.origins.front()).toString(),
        state_.typeResolver.resolve(program, signature.result), parameters,
        signs, signature.isCVariadic);
    functions().registerFunction(id, function);
    return;
  }
  if (auto* existing = module->getFunction(symbol)) {
    auto* signature = state_.typeResolver.resolveDirectFunctionSignature(
        program, declaration.type);
    if (existing->getFunctionType() != signature) {
      if (!existing->isDeclaration() || !existing->use_empty() ||
          sun::abi::machineTypeName(existing->getFunctionType()) !=
              sun::abi::machineTypeName(signature)) {
        sun::support::logAndThrowError(
            "Imported function signature differs from its specialization: " +
            declaration.name);
      }
      // Linked bundles may erase aggregate names. Use the selected program's
      // identical machine layout before any calls refer to this declaration.
      existing->eraseFromParent();
      existing = llvm::Function::Create(
          signature, llvm::GlobalValue::ExternalLinkage, symbol, *module);
    }
    functions().registerFunction(id, existing);
    if (declaration.definition != DefinitionKind::Imported) {
      functions().noteUserDefined(symbol);
    }
    return;
  }
  if (symbol.empty() || module->getNamedValue(symbol)) {
    sun::support::logAndThrowError(
        "Missing or duplicate semantic function symbol: " + declaration.name +
        " (" + symbol + ")");
  }
  auto* function = llvm::Function::Create(
      state_.typeResolver.resolveDirectFunctionSignature(program,
                                                         declaration.type),
      llvm::GlobalValue::ExternalLinkage, symbol, *module);
  functions().registerFunction(id, function);
  if (declaration.definition != DefinitionKind::Imported) {
    functions().noteUserDefined(symbol);
  }
}

llvm::Function* FunctionGenerator::semanticMethodThunk(
    semantic_analysis::program::DeclarationId method,
    semantic_analysis::program::TypeId type) {
  const auto& program = state_.semanticUnit();
  auto* target = functions().lookupFunctionById(method);
  const auto name = target->getName().str() + ".bound";
  if (auto* existing = module->getFunction(name)) {
    return existing;
  }
  auto* thunk = llvm::Function::Create(
      state_.typeResolver.resolveDirectFunctionSignature(program, type),
      llvm::GlobalValue::InternalLinkage, name, *module);
  llvm::IRBuilder<> builder(
      llvm::BasicBlock::Create(ctx.getContext(), "entry", thunk));
  std::vector<llvm::Value*> arguments{thunk->getArg(0)};
  for (auto& argument : thunk->args()) {
    if (argument.getArgNo()) {
      arguments.push_back(&argument);
    }
  }
  auto* result = builder.CreateCall(target, arguments);
  if (thunk->getReturnType()->isVoidTy()) {
    builder.CreateRetVoid();
  } else {
    builder.CreateRet(result);
  }
  functions().noteUserDefined(name);
  return thunk;
}

void FunctionGenerator::codegenFunc(
    semantic_analysis::program::DeclarationId id) {
  const auto& program = state_.semanticUnit();
  const auto& declaration =
      program.declarations().getDefinedRecord<CallableDeclarationRecord>(id);
  auto* function = functions().lookupFunctionById(id);
  CodegenState::ReturnGuard restoreReturn(state_);
  state_.frame.canError =
      program.types().getTypeRecord(declaration.type).canThrow;
  state_.frame.returnsRef =
      program.types()
          .getTypeRecord(program.types().getTypeRecord(declaration.type).result)
          .kind == TypeKind::Reference;
  ctx.builder->SetInsertPoint(
      llvm::BasicBlock::Create(ctx.getContext(), "entry", function));
  state_.debugInfo.enterFunction(*ctx.builder, function, declaration.name,
                                 state_.position(declaration.origins.front()));
  scopes().push().isFunctionBoundary = true;
  /** Restore the existing scope stack on success or an emission error. */
  auto restoreScope = llvm::make_scope_exit([&] { scopes().pop(); });
  gen_.variableGenerator().createFunctionStorage(id, *function);
  gen_.codegen(program.getCallableBody(id));
  if (!ctx.builder->GetInsertBlock()->getTerminator()) {
    state_.debugInfo.attachExpressionLocation(
        *ctx.builder, state_.position(declaration.origins.front()));
    scopes().emitScopeCleanup();
    ctx.builder->CreateRetVoid();
  }
  if (declaration.owner &&
      program.declarations().getDefinedRecord(declaration.owner).getKind() ==
          DeclarationKind::Class &&
      program.declarations()
              .getDefinedRecord<ClassDeclarationRecord>(declaration.owner)
              .destructor == id) {
    gen_.exceptionGenerator().protectDestructor(function);
  }
  state_.debugInfo.exitFunction(function);
}

llvm::Value* FunctionGenerator::codegen(const ReturnNode& node) {
  if (!node.value) {
    scopes().emitScopeCleanup();
    return ctx.builder->CreateRetVoid();
  }
  auto* value = gen_.codegen(node.value);
  const auto& program = state_.semanticUnit();
  const auto type = program.tree().node(node.value).type;
  const auto& result = program.types().getTypeRecord(type);
  if (result.kind == TypeKind::Reference &&
      isInterfaceValue(program, result.element)) {
    value = loadStorage(*ctx.builder,
                        state_.typeResolver.resolveStorage(program, type),
                        value, "interface.return");
  }
  if (isAggregateValue(program, type)) {
    if (!state_.semanticUnit().transfersOwnership(node.value)) {
      sun::support::logAndThrowError(
          "Array return requires a semantic transfer");
    }
    scopes().markSemanticMoved(value, type);
    value =
        loadStorage(*ctx.builder, state_.typeResolver.resolve(program, type),
                    value, "array.return");
  }
  scopes().emitScopeCleanup();
  return ctx.builder->CreateRet(value);
}
}  // namespace sun::codegen::functions
