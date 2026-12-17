#pragma once

// codegen_visitor.h — The tree walk that emits LLVM IR
//
// Components this class holds rather than is, each with its own header:
//
//   CodegenState        the module, the type registry, the type resolver,
//                       DWARF emission, and the frame being emitted
//   ScopeManager        the scope stack and every drop it has to write
//   FunctionRegistry    calling conventions, provenance, name lookup
//   ClassGenerator      classes, interfaces, generic instantiation
//   EnumGenerator       enum definitions, variants, matches, payload cleanup
//   FunctionGenerator   functions, lambdas, closures, returns
//   VariableGenerator   variables, lvalues, globals
//   LoopGenerator       loops and the jumps out of them
//   ExceptionGenerator      throw, try/catch, calls that may unwind
//   IntrinsicsGenerator compiler intrinsics and libc built-ins
//
// They all share the one CodegenState by reference and reach each other back
// through this class, the way the semantic components share SemanticContext
// and reach back through SemanticAnalyzer.
//
// What is left here is the walk itself: the node dispatch, and the expression
// kinds that belong to no component in particular — literals, operators,
// calls, indexing and match. Its implementation is codegen_visitor.cpp
// (dispatch, literals, operators) plus src/codegen/expressions/.
//
// Rules that need no codegen state live outside the class so other passes can
// reach the same answers: sun::codegen::support (support/scalar_ops.h) and
// sun::codegen::support (support/struct_access.h).

#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Value.h>
#include <llvm/IR/Verifier.h>

#include <map>
#include <set>
#include <type_traits>

#include "codegen/abi/extern_c.h"             // The extern "C" boundary
#include "codegen/classes/class_generator.h"  // Classes, interfaces
#include "codegen/codegen.h"                  // CodegenContext
#include "codegen/codegen_state.h"  // Shared state for one codegen run
#include "codegen/enums/enum_generator.h"
#include "codegen/exceptions/exception_generator.h"  // throw, try/catch, unwinding calls
#include "codegen/functions/function_generator.h"  // Functions, lambdas, closures
#include "codegen/functions/function_registry.h"  // Function lookup and conventions
#include "codegen/intrinsics/intrinsics_generator.h"  // Intrinsics, built-ins
#include "codegen/loops/loop_generator.h"             // Loops and their jumps
#include "codegen/scopes/scope_manager.h"  // Scope stack and drop emission
#include "codegen/variables/variable_generator.h"  // Variables, lvalues and globals
#include "support/error.h"                         // Error handling

/** Translates analyzed Sun programs into LLVM code. */
namespace sun::codegen {

/**
 * Convert a condition value to i1 (non-zero test for numeric conditions)
 */
llvm::Value* coerceCondToBool(CodegenContext& ctx, llvm::Value* condV);

/**
 * Walks immutable semantic nodes using one LLVM context.
 */
class CodegenVisitor {
  // ---------------------------------------------------------------
  // State
  // ---------------------------------------------------------------

  // Everything this run shares: the module, the type registry, the type
  // resolver, DWARF emission, and the frame currently being emitted.
  CodegenState state_;

  // Names this class and its source files reach the shared state by. They
  // alias state_ — the state lives there, not here.
  CodegenContext& ctx;
  llvm::Module* module;
  LLVMTypeResolver& typeResolver;
  sun::codegen::DebugInfoBuilder& debugInfo;
  bool& currentFunctionCanError;
  bool& currentFunctionReturnsRef;

  // ---------------------------------------------------------------
  // Components
  // ---------------------------------------------------------------

  // The scope stack for the function being emitted, and the drop code for
  // everything it owns. Container-shaped: scopes.back(), scopes.size().
  scopes::ScopeManager scopes{state_, *this};

  // Classes, interfaces, and generic instantiation
  classes::ClassGenerator classes{state_, *this};

  // Enum definitions, variants, matches, and payload cleanup
  enums::EnumGenerator enums{state_, *this};

  // Functions, lambdas, closures and returns
  functions::FunctionGenerator functions_{state_, *this};

  // Variables: creation, reference, assignment, lvalues and globals
  variables::VariableGenerator variables{state_, *this};

  // Loops, and the jumps out of them
  loops::LoopGenerator loops{state_, *this};

  // throw, try/catch, and every call that may unwind
  exceptions::ExceptionGenerator exceptions{state_, *this};

  // Compiler intrinsics and libc built-ins; owns the thread helpers they need
  intrinsics::IntrinsicsGenerator intrinsics{state_, *this};

  // Everything specific to the `extern "C"` boundary: symbol renames, C ABI
  // signature lowering, and argument marshalling. See extern_c.h.
  sun::codegen::abi::ExternCEmitter externC;

  /** Hash semantic operation identities for scoped evaluated values. */
  struct SemanticValueHash {
    /** Hash the local index; equality also checks the owning program. */
    size_t operator()(
        sun::semantic_analysis::program::SemanticNodeId id) const {
      return std::hash<size_t>{}(id.index());
    }
  };

  /** Full IDs isolate saved match values and assignment addresses across
   * programs. Bindings last only while emitting the enclosing operation.
   */
  std::unordered_map<sun::semantic_analysis::program::SemanticNodeId,
                     llvm::Value*, SemanticValueHash>
      semanticValues_;

  // Calling conventions, where each function came from, and name lookup.
  // Declared after externC because it resolves renamed externs through it.
  functions::FunctionRegistry functions{state_};

 public:
  /** Creates the visitor and cooperating generators over one LLVM context.
   */
  explicit CodegenVisitor(CodegenContext& ctx)
      : state_(ctx),
        ctx(state_.ctx),
        module(state_.module),
        typeResolver(state_.typeResolver),
        debugInfo(state_.debugInfo),
        currentFunctionCanError(state_.frame.canError),
        currentFunctionReturnsRef(state_.frame.returnsRef),
        externC(ctx, ctx.mainModule.get()) {}

  // ---------------------------------------------------------------
  // What the driver calls
  // ---------------------------------------------------------------

  /** Emit an immutable semantic program through the existing generator
   * components. For example, declare all function signatures before walking
   * their bodies.
   * @param program Immutable semantic operations and their ownership effects.
   * @param initOrder Startup priority after imported libraries.
   * @param bundleHash Identity used to guard a bundle's initialization.
   */
  void codegen(const semantic_analysis::program::SemanticProgram& program,
               uint32_t initOrder = 0, const std::string& bundleHash = {});

  /** Walk one resolved operation in the active semantic program.
   * For example, a call recursively emits its ordered argument operands.
   * @param id Operation belonging to the current semantic program.
   * @return Emitted value, or null for a block with no result value.
   */
  llvm::Value* codegen(semantic_analysis::program::SemanticNodeId id);

  /** Emit an operation while reusing an already evaluated operand.
   * For example, a compound update reads its destination without repeating the
   * index.
   * @param operation Semantic value to emit.
   * @param binding Operation whose LLVM value is already available.
   * @param value Previously evaluated value or storage address.
   * @return The emitted value, restoring any enclosing binding on exit.
   */
  llvm::Value* codegenWithBinding(
      semantic_analysis::program::SemanticNodeId operation,
      semantic_analysis::program::SemanticNodeId binding, llvm::Value* value);

  /** Emit exact scalar bits selected by the existing constant evaluator.
   * For example, an image initializer uses the same bits as a literal node.
   * @param value Published constant with its resolved type and representation.
   * @return LLVM constant belonging to this code-generation context.
   */
  llvm::Constant* codegenConstant(
      const semantic_analysis::program::ConstantEvalResult& value);

  /** Emit a checked structured conditional using the existing LLVM builder.
   * For example, value arms join through a phi; returning arms do not join.
   * @param branch Resolved branch in the active semantic program.
   * @return Joined value for a value branch, otherwise null.
   */
  llvm::Value* codegen(const semantic_analysis::program::BranchNode& branch);

  /**
   * Emit static initialization for globals that need it. Call after all
   * top-level codegen but before main runs. See
   * VariableGenerator::emitStaticInitFunction for the parameters.
   */
  void emitStaticInitFunction(uint32_t initOrder,
                              const std::string& bundleHash) {
    variables.emitStaticInitFunction(initOrder, bundleHash);
  }

  /**
   * Run DIBuilder finalization; call after all codegen, before verifyModule.
   */
  void finalizeDebugInfo() { debugInfo.finalize(); }

  /**
   * Snapshot the module's current function declarations.
   * Call after declareAvailableFunctions() but before codegen().
   */
  void snapshotPrecompiledFunctions() {
    functions.snapshotPrecompiled(*module);
  }

  /**
   * Get the set of user-defined function names (for IR filtering)
   */
  const std::set<std::string>& getUserDefinedFunctions() const {
    return functions.userDefined();
  }

  /**
   * Record a function as user-written, so an IR dump keeps it. The set is
   * keyed by name, so a pass that renames a function has to say so.
   */
  void noteUserDefinedFunction(const std::string& name) {
    functions.noteUserDefined(name);
  }

  // ---------------------------------------------------------------
  // The components, for each other
  // ---------------------------------------------------------------

  /**
   * The state every codegen component shares
   */
  CodegenState& state() { return state_; }

  /** Provides the manager of generated lexical scopes and cleanup. */
  scopes::ScopeManager& scopeManager() { return scopes; }

  /** Provides the generator for class layouts and member operations. */
  classes::ClassGenerator& classGenerator() { return classes; }

  /** Provides the generator for variable storage and access. */
  variables::VariableGenerator& variableGenerator() { return variables; }

  /** Provides the generator for throwing and catching exceptions. */
  exceptions::ExceptionGenerator& exceptionGenerator() { return exceptions; }

  /** Provides the generator for built-in operations. */
  intrinsics::IntrinsicsGenerator& intrinsicsGenerator() { return intrinsics; }

  /** Provides the registry of generated functions and signatures. */
  functions::FunctionRegistry& functionRegistry() { return functions; }

  /** Provides the emitter for calls that use the C calling convention. */
  sun::codegen::abi::ExternCEmitter& externCEmitter() { return externC; }

  /**
   * Materializes a struct or array return value to the caller's stack.
   * Functions return classes and sized arrays as LLVM aggregate values; using
   * the result (reaching a field, indexing) needs an addressable location.
   * Keeps non-owning internal structures, such as array views, as values.
   */
  llvm::Value* materializeStructReturn(llvm::Value* callResult);

  /**
   * Method closure ABI: methods take a ptr to { ptr func, ptr env } as their
   * hidden first argument; env holds the receiver ('this'). Returns a ptr to
   * an entry-block alloca holding { fnPtr, receiverPtr } (stores emitted at
   * the current insert point, so loops don't grow the stack).
   */
  llvm::Value* materializeMethodClosure(
      llvm::Value* fnPtr, llvm::Value* receiverPtr,
      llvm::StringRef name = "method.closure");

  /**
   * Closure struct VALUE { fnPtr, receiverPtr } via insertvalue (for method
   * references in value position).
   */
  llvm::Value* materializeMethodClosureValue(llvm::Value* fnPtr,
                                             llvm::Value* receiverPtr);

  /**
   * Emits integer division or remainder, aborting with a diagnostic on failure.
   */
  llvm::Value* createIntDivRem(llvm::Value* L, llvm::Value* R, bool isModulo,
                               bool isUnsigned);

  /**
   * Views: the { ptr data, i32 ndims, ptr dims } value a sized array decays
   * to at a `ref array<T>` site. The dims table is a private constant global.
   */
  llvm::Constant* arrayDimsTable(const std::vector<size_t>& dims);
  /** Builds an array view from storage and its dimension sizes. */
  llvm::Value* emitArrayView(llvm::Value* storagePtr,
                             const std::vector<size_t>& dims);
  /**
   * The view value from however an unsized-array expression arrived: the
   * value itself, or a pointer to where it is stored
   */
  llvm::Value* loadArrayView(llvm::Value* value);

  /**
   * An alloca in the function's entry block, so loops don't grow the stack
   */
  AllocaInst* createEntryBlockAlloca(Function* func, StringRef varName,
                                     llvm::Type* type = nullptr) {
    /** Provides the LLVM instruction builder used by the active generator. */
    IRBuilder<> builder(&func->getEntryBlock(), func->getEntryBlock().begin());
    if (!type) {
      type = llvm::Type::getDoubleTy(ctx.getContext());
    }
    return builder.CreateAlloca(type, nullptr, varName);
  }

  /**
   * Check if a function was declared from precompiled bitcode
   */
  bool isPrecompiledFunction(const std::string& name) const {
    return functions.isPrecompiled(name);
  }

 private:
  /** Emit ordered, resolved match tests, evaluating the discriminant once. */
  llvm::Value* codegen(const sun::semantic_analysis::program::MatchNode& match);

  /** Emits LLVM instructions for this syntax node and returns its generated
   * value. */
  /** Emit initialized inline storage for a checked scalar array.
   * For example, a nested literal allocates storage and transfers each row.
   * @param node Checked array construction with ordered element operands.
   * @return Address of the initialized array storage.
   */
  llvm::Value* codegen(const semantic_analysis::program::ConstructNode& node);
  /** Project a checked array element using its selected index operation.
   * For example, a row projection supplies storage for the next dimension.
   * @param node Checked base storage and selected integer index.
   * @return Address of the selected element or nested array.
   */
  llvm::Value* codegen(const semantic_analysis::program::IndexNode& node);
  /** Emit a resolved rank or dimension query through the existing array
   * helpers. */
  llvm::Value* codegen(const semantic_analysis::program::ArrayQueryNode& node);
  /** Calculate the element address from a view and ordered runtime coordinates.
   */
  llvm::Value* emitArrayViewIndex(llvm::Value* base, llvm::Type* element,
                                  const std::vector<llvm::Value*>& indices);
};

}  // namespace sun::codegen
