#pragma once

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {
class CodegenVisitor;
}

/** Provides the generator for class storage and method operations. */
namespace sun::codegen::classes {
class ClassGenerator;
}

/** Provides the registry of generated functions and their metadata. */
namespace sun::codegen::functions {
class FunctionGenerator;
class FunctionRegistry;
}  // namespace sun::codegen::functions

/** Provides the scope manager responsible for variable storage and cleanup. */
namespace sun::codegen::scopes {
class ScopeManager;
}

// variable_generator.h — Variables: creating them, reading them, writing them
//
// Locals, globals and borrows, plus the lvalue machinery every assignment
// needs. Three things here are worth knowing:
//
//   a global that cannot be a constant is zero-initialized and its
//   initializer queued, then run in one static-init function before main
//
//   `ref r = x` stores the referent's ADDRESS, so binding, reading and
//   writing through a reference all go through the address path rather than
//   loading the value
//
//   overwriting a compound variable drops the old value first and moves the
//   new one in, because Sun never copies a compound implicitly

#include <llvm/IR/Constants.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Value.h>
#include <llvm/IR/ValueHandle.h>

#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "codegen/codegen_state.h"

/** Generates storage and access operations for Sun variables. */
namespace sun::codegen::variables {

/**
 * Emits variable creation, reference and assignment, the lvalue addresses
 * assignments write through, and the static initialization of globals.
 */
class VariableGenerator {
 public:
  /** Binds variable generation to the shared expression visitor and state. */
  VariableGenerator(sun::codegen::CodegenState& state,
                    sun::codegen::CodegenVisitor& gen)
      : state_(state),
        gen_(gen),
        ctx(state.ctx),
        module(state.module),
        typeResolver(state.typeResolver),
        debugInfo(state.debugInfo) {}

  /** Binds variable generation to the shared expression visitor and state. */
  VariableGenerator(const VariableGenerator&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  VariableGenerator& operator=(const VariableGenerator&) = delete;

  /** Bind a borrowed aggregate payload directly to its enclosing enum storage.
   * For example, inspect a nested enum without creating another owner.
   * @param binding Published pattern binding declaration.
   * @param storage Address of the selected payload field.
   */
  void bindSemanticPayload(semantic_analysis::program::DeclarationId binding,
                           llvm::Value* storage);

  /** Store a selected payload value into its published pattern binding. */
  void initializeSemanticBinding(
      semantic_analysis::program::DeclarationId binding, llvm::Value* value);

  /** Allocate the active semantic function's locals and initialize parameters.
   * For example, create an entry-block slot and store each incoming argument.
   * @param id Function declaration in the active checked program.
   * @param function LLVM function whose entry block receives the slots.
   */
  void createFunctionStorage(semantic_analysis::program::DeclarationId id,
                             llvm::Function& function);
  /** Resolve the storage selected by a semantic declaration reference. */
  llvm::Value* codegen(const semantic_analysis::program::StorageNode& node);
  /** Project a selected class field from an evaluated storage address. */
  llvm::Value* codegen(const semantic_analysis::program::FieldNode& node);
  /** Load an explicitly resolved storage operand. */
  llvm::Value* codegen(const semantic_analysis::program::LoadNode& node);
  /** Initialize or replace scalar storage using a resolved assignment. */
  llvm::Value* codegen(const semantic_analysis::program::AssignNode& node);

  /**
   * Emits the static initialization function for the globals that could not
   * be constant-initialized. Call after all top-level codegen, before main.
   *
   * `initOrder` places the function among those of other bundles: lower
   * values run first, and a module's value is one more than the highest among
   * its imports. `bundleHash` names the bundle being built and is empty for a
   * program; a bundle's function runs at most once even when its code reaches
   * a program through several imports.
   */
  /** Declare semantic global storage and queue selected startup operations. */
  void declareSemanticGlobals();

  void emitStaticInitFunction(uint32_t initOrder,
                              const std::string& bundleHash);

 private:
  /** Receiver extracted once from the active method's closure argument. */
  llvm::Value* semanticReceiver_ = nullptr;
  /** LLVM addresses for locals of the active semantic function only. */
  std::map<size_t, llvm::Value*> semanticStorage_;
  /** Global storage in the active semantic unit. */
  std::map<size_t, llvm::GlobalVariable*> semanticGlobals_;

  sun::codegen::CodegenState& state_;
  sun::codegen::CodegenVisitor& gen_;

  // Aliases into the shared state, so the emission code reads the same way
  // the rest of codegen does
  sun::codegen::CodegenContext& ctx;
  llvm::Module* module;
  sun::codegen::LLVMTypeResolver& typeResolver;
  sun::codegen::DebugInfoBuilder& debugInfo;

  /** Ordered global initializer operations waiting for emission. */
  std::vector<semantic_analysis::program::SemanticNodeId> staticInits;

  /** Provides the scope manager responsible for variable storage and cleanup.
   */
  sun::codegen::scopes::ScopeManager& scopes();
  /** Provides the registry of generated functions and their metadata. */
  sun::codegen::functions::FunctionRegistry& functions();
  /** Provides the generator for class storage and method operations. */
  sun::codegen::classes::ClassGenerator& classes();
  /** Allocates local storage in the function entry block. */
  llvm::AllocaInst* createEntryBlockAlloca(llvm::Function* func,
                                           llvm::StringRef varName,
                                           llvm::Type* type);
};

}  // namespace sun::codegen::variables
