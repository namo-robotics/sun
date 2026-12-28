/** Runs borrow checking, code generation, optimization, and JIT execution. */
#include <llvm/Analysis/CGSCCPassManager.h>
#include <llvm/Analysis/LoopAnalysisManager.h>
#include <llvm/ExecutionEngine/Orc/Shared/ExecutorAddress.h>
#include <llvm/ExecutionEngine/Orc/ThreadSafeModule.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DebugInfo.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/PassManager.h>
#include <llvm/IR/Type.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/Casting.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/IPO/GlobalDCE.h>
#include <llvm/Transforms/Utils/Cloning.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ast/block_expr_ast.h"
#include "borrow_checker/borrow_checker.h"
#include "codegen/codegen_visitor.h"
#include "codegen/debug_info_builder.h"
#include "debug/ast_dot_generator.h"
#include "debug/scope_tree_generator.h"
#include "driver/driver.h"
#include "driver/sun_value.h"
#include "jit_runtime.h"
#include "moon_bundling/module_linker.h"
#include "parsing/parser.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/display_path.h"
#include "support/error.h"
#include "support/terminal.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_stage.h"

/** Short name for the centrally defined timing stages. */
namespace TimingStages = sun::support::timing_stages;

using sun::ast::BlockExprAST;
using sun::driver::SunValue;
using sun::driver::VoidValue;
using sun::parsing::Parser;
using sun::semantic_analysis::SemanticAnalyzer;
using sun::support::SunError;
using sun::support::TimingStage;

/** Coordinates compilation, dependency loading, linking, and program execution.
 */
namespace sun::driver {

static llvm::ExitOnError ExitOnErr;
using llvm::orc::ThreadSafeModule;

/**
 * Strip library code the program never uses before optimizing an executable.
 * Both optimization and ORC compilation otherwise process unused definitions.
 * Internalize everything except entry points, then GlobalDCE drops anything
 * main cannot reach (references through vtables/globals are preserved).
 */
static void stripUnreachableForExecutable(llvm::Module& module) {
  for (auto& F : module) {
    // Global initializers need no exemption: they are internal already, and
    // llvm.global_ctors (appending linkage, never discarded) keeps them and
    // everything they call alive through GlobalDCE.
    if (!F.isDeclaration() && F.getName() != "main") {
      F.setLinkage(llvm::GlobalValue::InternalLinkage);
    }
  }
  for (auto& G : module.globals()) {
    if (!G.isDeclaration() && !G.getName().starts_with("llvm.")) {
      G.setLinkage(llvm::GlobalValue::InternalLinkage);
    }
  }

  llvm::LoopAnalysisManager lam;
  llvm::FunctionAnalysisManager fam;
  llvm::CGSCCAnalysisManager cgam;
  llvm::ModuleAnalysisManager mam;
  llvm::PassBuilder pb;
  pb.registerModuleAnalyses(mam);
  pb.registerCGSCCAnalyses(cgam);
  pb.registerFunctionAnalyses(fam);
  pb.registerLoopAnalyses(lam);
  pb.crossRegisterProxies(lam, fam, cgam, mam);
  llvm::ModulePassManager mpm;
  mpm.addPass(llvm::GlobalDCEPass());
  mpm.run(module, mam);
}

/**
 * Make a module's global initializers callable under the JIT. They are
 * internal functions registered in llvm.global_ctors — one per linked module,
 * uniquified by the IR linker — and the JIT resolves symbols by name, which
 * cannot reach an internal function. So wrap every ctor entry in a single
 * external runner for the driver to look up and call before main, in the
 * same order the AOT init_array would use. Returns false when the module has
 * no constructors and there is nothing to run.
 */
static bool wrapStaticCtorsForJIT(llvm::Module& module) {
  auto* ctors = module.getGlobalVariable("llvm.global_ctors");
  if (!ctors || !ctors->hasInitializer()) {
    return false;
  }
  auto* entries = llvm::dyn_cast<llvm::ConstantArray>(ctors->getInitializer());
  if (!entries) {
    return false;
  }

  // Each entry is { i32 priority, ptr function, ptr data }. Lower priority
  // runs first; entries with equal priority keep their link order.
  std::vector<std::pair<uint64_t, llvm::Function*>> fns;
  for (auto& op : entries->operands()) {
    auto* entry = llvm::cast<llvm::ConstantStruct>(op.get());
    auto* fn = llvm::dyn_cast<llvm::Function>(
        entry->getOperand(1)->stripPointerCasts());
    if (!fn || fn->isDeclaration()) {
      continue;
    }
    uint64_t priority =
        llvm::cast<llvm::ConstantInt>(entry->getOperand(0))->getZExtValue();
    fns.push_back({priority, fn});
  }
  if (fns.empty()) {
    return false;
  }
  std::stable_sort(fns.begin(), fns.end(), [](const auto& a, const auto& b) {
    return a.first < b.first;
  });

  auto* runnerType = llvm::FunctionType::get(
      llvm::Type::getVoidTy(module.getContext()), false);
  auto* runner =
      llvm::Function::Create(runnerType, llvm::GlobalValue::ExternalLinkage,
                             "__sun_run_static_ctors", module);
  auto* entry = llvm::BasicBlock::Create(module.getContext(), "entry", runner);
  llvm::IRBuilder<> builder(entry);
  for (const auto& [priority, fn] : fns) {
    builder.CreateCall(fn);
  }
  builder.CreateRetVoid();
  return true;
}

/** Reject invalid generated IR before emitting or executing it.
 * For example, an invalid instruction produces a compilation error.
 * @param module Generated module to verify without modifying it.
 */
static void verifyGeneratedModule(const llvm::Module& module) {
  TimingStage verifyTiming(TimingStages::Verify);
  if (llvm::verifyModule(module, &llvm::errs())) {
    throw SunError(SunError::Kind::Compile, "Module verification failed");
  }
}

/** Reject main results that the JIT cannot convert to a SunValue.
 * For example, a floating-point result is supported, but an arbitrary struct
 * produces an error before execution.
 * @param returnType LLVM result type of the generated main function.
 */
static void validateJITReturnType(llvm::Type& returnType) {
  auto* returnStruct = llvm::dyn_cast<llvm::StructType>(&returnType);
  const bool stringReturn = returnStruct &&
                            returnStruct->getNumElements() == 2 &&
                            returnStruct->getElementType(0)->isPointerTy() &&
                            returnStruct->getElementType(1)->isIntegerTy(64);
  if (!returnType.isVoidTy() && !returnType.isPointerTy() &&
      !returnType.isFloatTy() && !returnType.isDoubleTy() &&
      !(returnType.isIntegerTy() && returnType.getIntegerBitWidth() <= 64) &&
      !stringReturn) {
    sun::support::logAndThrowError("Unsupported JIT return type for 'main'");
  }
}

/** Invoke a JIT entrypoint and copy its result into driver-owned storage.
 * For example, a returned string is copied before the JIT module is removed.
 * @param address Resolved address of the generated main function.
 * @param returnType Validated LLVM result type of main.
 * @param mainHasArgs Whether main accepts argc and argv.
 * @param argc Number of command-line arguments.
 * @param argv Command-line argument strings.
 * @return The converted result, or VoidValue for a void entrypoint.
 */
static SunValue invokeJITMain(llvm::orc::ExecutorAddr address,
                              llvm::Type* returnType, bool mainHasArgs,
                              int argc, char** argv) {
  SunValue result = VoidValue{};
  // Handle all primitive return types
  if (returnType->isVoidTy()) {
    if (mainHasArgs) {
      void (*FP)(int, char**) = address.toPtr<void (*)(int, char**)>();
      FP(argc, argv);
    } else {
      void (*FP)() = address.toPtr<void (*)()>();
      FP();
    }
    result = VoidValue{};
  } else if (returnType->isIntegerTy()) {
    unsigned bitWidth = returnType->getIntegerBitWidth();
    if (bitWidth == 1) {
      // bool (i1)
      bool boolResult;
      if (mainHasArgs) {
        bool (*FP)(int, char**) = address.toPtr<bool (*)(int, char**)>();
        boolResult = FP(argc, argv);
      } else {
        bool (*FP)() = address.toPtr<bool (*)()>();
        boolResult = FP();
      }
      result = boolResult;
    } else if (bitWidth == 8) {
      int8_t intResult;
      if (mainHasArgs) {
        int8_t (*FP)(int, char**) = address.toPtr<int8_t (*)(int, char**)>();
        intResult = FP(argc, argv);
      } else {
        int8_t (*FP)() = address.toPtr<int8_t (*)()>();
        intResult = FP();
      }
      result = intResult;
    } else if (bitWidth == 16) {
      int16_t intResult;
      if (mainHasArgs) {
        int16_t (*FP)(int, char**) = address.toPtr<int16_t (*)(int, char**)>();
        intResult = FP(argc, argv);
      } else {
        int16_t (*FP)() = address.toPtr<int16_t (*)()>();
        intResult = FP();
      }
      result = intResult;
    } else if (bitWidth <= 32) {
      int32_t intResult;
      if (mainHasArgs) {
        int32_t (*FP)(int, char**) = address.toPtr<int32_t (*)(int, char**)>();
        intResult = FP(argc, argv);
      } else {
        int32_t (*FP)() = address.toPtr<int32_t (*)()>();
        intResult = FP();
      }
      result = intResult;
    } else {
      int64_t intResult;
      if (mainHasArgs) {
        int64_t (*FP)(int, char**) = address.toPtr<int64_t (*)(int, char**)>();
        intResult = FP(argc, argv);
      } else {
        int64_t (*FP)() = address.toPtr<int64_t (*)()>();
        intResult = FP();
      }
      result = intResult;
    }
  } else if (returnType->isFloatTy()) {
    float floatResult;
    if (mainHasArgs) {
      float (*FP)(int, char**) = address.toPtr<float (*)(int, char**)>();
      floatResult = FP(argc, argv);
    } else {
      float (*FP)() = address.toPtr<float (*)()>();
      floatResult = FP();
    }
    result = floatResult;
  } else if (returnType->isDoubleTy()) {
    double doubleResult;
    if (mainHasArgs) {
      double (*FP)(int, char**) = address.toPtr<double (*)(int, char**)>();
      doubleResult = FP(argc, argv);
    } else {
      double (*FP)() = address.toPtr<double (*)()>();
      doubleResult = FP();
    }
    result = doubleResult;
  } else if (returnType->isPointerTy()) {
    // Assume string (i8*) for pointer types
    const char* strResult;
    if (mainHasArgs) {
      const char* (*FP)(int, char**) =
          address.toPtr<const char* (*)(int, char**)>();
      strResult = FP(argc, argv);
    } else {
      const char* (*FP)() = address.toPtr<const char* (*)()>();
      strResult = FP();
    }
    result = std::string(strResult ? strResult : "");
  } else if (returnType->isStructTy()) {
    // static_ptr<u8> is struct { ptr, i64 } - extract the pointer as a string
    auto* structType = llvm::cast<llvm::StructType>(returnType);
    if (structType->getNumElements() == 2 &&
        structType->getElementType(0)->isPointerTy() &&
        structType->getElementType(1)->isIntegerTy(64)) {
      /** The pointer-and-length result returned by a JIT-compiled entrypoint.
       */
      struct StaticPtr {
        const char* data;
        int64_t len;
      };

      StaticPtr spResult;
      if (mainHasArgs) {
        StaticPtr (*FP)(int, char**) =
            address.toPtr<StaticPtr (*)(int, char**)>();
        spResult = FP(argc, argv);
      } else {
        StaticPtr (*FP)() = address.toPtr<StaticPtr (*)()>();
        spResult = FP();
      }
      result =
          std::string(spResult.data ? spResult.data : "",
                      spResult.data ? static_cast<size_t>(spResult.len) : 0);
    }
  }

  return result;
}

Driver::CompilationOutput Driver::compileAst(
    std::unique_ptr<BlockExprAST> program, Parser& parser, bool forJIT) {
  if (!program) {
    sun::support::messageStream("error") << "Failed to parse program.\n";
    return {};
  }

  applyTestHandling(*program);
  writeDebugAst(*program);
  auto loweredAst = prepareProgramForAnalysis(std::move(program), parser);
  auto output = runSemanticAnalysis(*loweredAst);
  prepareMainEntry(*output.semanticUnit, forJIT);
  runBorrowChecking(*output.semanticUnit);

  generateAndLinkIR(*output.semanticUnit, parser);
  finalizeGeneratedIR();
  optimizeGeneratedIR(forJIT);
  writeDebugIR();

  if (!forJIT) {
    prepareNativeMain();
  }
  verifyGeneratedModule(*ctx->mainModule);
  return output;
}

void Driver::writeDebugAst(BlockExprAST& blockAst) {
  // Debug mode: generate AST DOT graph (pre-lowering, lossless parse tree)
  if (debugMode_ && !debugFolder_.empty()) {
    sun::debug::AstDotGenerator dotGen;
    std::string dot = dotGen.generate(&blockAst);
    std::string dotPath = debugFolder_ + "/ast.dot";
    std::ofstream dotFile(dotPath);
    if (dotFile) {
      dotFile << dot;
      sun::support::logPathMessage("debug", "  Generated: ", dotPath);
    } else {
      sun::support::messageStream("warning")
          << "Could not write " << sun::support::displayPath(dotPath) << "\n";
    }
  }
}

void Driver::writeDebugScopes(const SemanticAnalyzer& analyzer) {
  // Debug mode: generate scope tree HTML after semantic analysis
  if (debugMode_ && !debugFolder_.empty()) {
    sun::debug::ScopeTreeGenerator scopeGen;
    std::string html = scopeGen.generateHtml(analyzer.getRootScope(),
                                             analyzer.context().state());
    std::string scopePath = debugFolder_ + "/scope_tree.html";
    std::ofstream scopeFile(scopePath);
    if (scopeFile) {
      scopeFile << html;
      sun::support::logPathMessage("debug", "  Generated: ", scopePath);
    } else {
      sun::support::messageStream("warning")
          << "Could not write " << sun::support::displayPath(scopePath) << "\n";
    }
  }
}

void Driver::runBorrowChecking(
    const semantic_analysis::program::SemanticUnit& program) {
  TimingStage borrowCheckTiming(TimingStages::BorrowCheck);
  sun::borrow_checker::BorrowChecker().check(program);
}

void Driver::generateAndLinkIR(
    const semantic_analysis::program::SemanticUnit& program, Parser& parser) {
  // Register precompiled modules for lazy linking
  // This builds the symbol-to-module map without loading bitcode yet
  const auto& precompiledImports = parser.getPrecompiledImports();

  sun::moon_bundling::ModuleLinker linker(*ctx->mainModule);
  bool hasMoonImports = !precompiledImports.empty() || !moonImports_.empty();

  if (!precompiledImports.empty()) {
    linker.registerAvailableModules(precompiledImports);
  }
  for (const auto& moonImport : moonImports_) {
    linker.registerAvailableBundle(moonImport);
  }
  if (hasMoonImports) {
    // Create forward declarations for all functions from bitcode so codegen
    // can reference them before actual linking
    linker.declareAvailableFunctions();
  }

  // Snapshot precompiled function declarations before codegen starts
  // This lets codegen distinguish bitcode declarations from forward decls
  codegenVisitor->snapshotPrecompiledFunctions();

  // Generate code into single module
  {
    TimingStage irGenerationTiming(TimingStages::IRGeneration);
    ctx->mainModule->addModuleFlag(llvm::Module::Error,
                                   "sun.exceptions.trace_depth",
                                   ctx->exceptionTraceDepth);
    codegenVisitor->codegen(program, staticInitOrder_, ownBundleHash_);
  }

  // Bundles retain complete dependencies for future generic specialization.
  // Executables only need implementations reachable from their own code.
  if (hasMoonImports) {
    TimingStage moonLinkTiming(TimingStages::MoonLink);
    const bool linked = ownBundleHash_.empty()
                            ? linker.linkOnlyUsedSymbols(true)
                            : linker.linkModules(precompiledImports);
    if (!linked) {
      throw SunError(SunError::Kind::Semantic,
                     "Failed to link precompiled module: " + linker.getError());
    }
    // Strip imported debug info when the current build does not request it.
    if (!ctx->debugInfoEnabled() && ctx->exceptionTraceDepth == 0) {
      sun::codegen::DebugInfoBuilder::stripFromModule(*ctx->mainModule);
    }
  }
  // The archives to link: the manifest's own `archives:` plus those carried
  // by the bundles just linked (a bundle binding a C library carries that
  // library's static archives; they go on disk so the link, or the JIT, can
  // use them).
  collectNativeArchives(hasMoonImports ? linker.getLinkedModules()
                                       : std::set<std::string>{});
}

void Driver::finalizeGeneratedIR() {
  codegenVisitor->exceptionGenerator().omitInfallibleDestructorStorage();

  // All codegen is done (including static init); emit the DI finalization
  // before any module verification.
  codegenVisitor->finalizeDebugInfo();
  if (!ctx->debugInfoEnabled() && ctx->exceptionTraceDepth > 0) {
    llvm::stripNonLineTableDebugInfo(*ctx->mainModule);
  }

  if (!ctx->debugInfoEnabled()) {
    const std::filesystem::path entrypoint(
        ctx->mainModule->getSourceFileName());
    const auto sourceDirectory =
        entrypoint.is_absolute() ? entrypoint.parent_path().string() : baseDir;
    sun::codegen::DebugInfoBuilder::relativizeSourcePaths(*ctx->mainModule,
                                                          sourceDirectory);
  }
}

void Driver::optimizeGeneratedIR(bool execute) {
  // Discard unused library definitions before running expensive LLVM passes.
  // Library and object compilation must retain their externally visible API.
  if ((execute || executable_) && ctx->mainModule->getFunction("main")) {
    TimingStage pruneUnreachableTiming(TimingStages::PruneUnreachable);
    stripUnreachableForExecutable(*ctx->mainModule);
  }

  // Optimize only after codegen has finished using instruction pointers.
  const bool deferredNativeOptimization = !execute && executable_;
  if (ctx->optimizationEnabled() && !deferredNativeOptimization) {
    TimingStage optimizeTiming(TimingStages::Optimize);
    // Run the standard pipeline after linking so it can optimize library calls.
    ctx->mpm->run(*ctx->mainModule, *ctx->mam);
  }
}

void Driver::writeDebugIR() {
  // Debug mode: dump only user-defined IR after codegen (filters out stdlib /
  // moon imports)
  if (debugMode_ && !debugFolder_.empty()) {
    std::string irPath = debugFolder_ + "/ir.ll";
    writeUserDefinedIR(irPath);
    sun::support::logPathMessage("debug", "  Generated: ", irPath);
  }
}

void Driver::prepareNativeMain() {
  // Handle main function return type for compiled programs
  if (auto* mainFunc = ctx->mainModule->getFunction("main")) {
    llvm::Type* retType = mainFunc->getReturnType();
    if (retType->isVoidTy()) {
      // Wrap void main() to return i32 0
      mainFunc->setName("__sun_main_void");
      // The user-defined set is keyed by name, so the program's own body
      // would drop out of an IR dump under its new name — leaving the dump
      // showing only the wrapper, calling a function that isn't there.
      codegenVisitor->noteUserDefinedFunction("__sun_main_void");
      llvm::FunctionType* wrapperType = llvm::FunctionType::get(
          llvm::Type::getInt32Ty(ctx->mainModule->getContext()),
          mainFunc->getFunctionType()->params(), false);
      llvm::Function* wrapper =
          llvm::Function::Create(wrapperType, llvm::Function::ExternalLinkage,
                                 "main", ctx->mainModule.get());
      llvm::BasicBlock* bb = llvm::BasicBlock::Create(
          ctx->mainModule->getContext(), "entry", wrapper);
      llvm::IRBuilder<> builder(bb);
      std::vector<llvm::Value*> args;
      for (auto& arg : wrapper->args()) {
        args.push_back(&arg);
      }
      builder.CreateCall(mainFunc, args);
      builder.CreateRet(llvm::ConstantInt::get(
          llvm::Type::getInt32Ty(ctx->mainModule->getContext()), 0));
    } else if (!retType->isIntegerTy(32)) {
      std::string typeName;
      if (retType->isIntegerTy()) {
        typeName = "i" + std::to_string(retType->getIntegerBitWidth());
      } else if (retType->isFloatTy()) {
        typeName = "f32";
      } else if (retType->isDoubleTy()) {
        typeName = "f64";
      } else if (retType->isPointerTy()) {
        typeName = "pointer (string)";
      } else {
        typeName = "unknown";
      }
      throw SunError(SunError::Kind::Type,
                     "For compiled programs, 'main' must return i32 or void, "
                     "but found return type '" +
                         typeName + "'");
    }
  }
}

void Driver::printRequestedIR() {
  // JIT execution mode - print IR if requested
  if (dumpIR) {
    if (dumpReachable) {
      printReachableIR();
    } else {
      printUserDefinedIR();
    }
  }
}

SunValue Driver::executeJITModule(int argc, char** argv) {
  printRequestedIR();
  llvm::Function* func = ctx->mainModule->getFunction("main");
  if (!func) {
    sun::support::messageStream("error")
        << "Could not find 'main' function in module.\n";
    return VoidValue{};
  }

  // Get the return type and argument count before we clone the module
  llvm::Type* returnType = func->getReturnType();
  size_t mainArgCount = func->arg_size();

  validateJITReturnType(*returnType);

  // Create a NEW context for the JIT module
  auto jitCompileTiming =
      std::make_unique<TimingStage>(TimingStages::JITCompile);
  auto anonContext = std::make_unique<llvm::LLVMContext>();

  // Clone the module into the new context
  auto moduleClone = llvm::CloneModule(*ctx->mainModule);
  bool hasStaticCtors = wrapStaticCtorsForJIT(*moduleClone);

  // Add the cloned module to JIT with its own context
  // Archives carried by imported bundles resolve like linked libraries, and
  // the exit handlers their code registers run when this run ends
  registerArchivesWithJIT();
  JITExitScope exitHandlers;

  auto RT = ctx->jit->getMainJITDylib().createResourceTracker();
  ExitOnErr(ctx->jit->addModule(
      ThreadSafeModule(std::move(moduleClone), std::move(anonContext)), RT));

  // Run global initializers (the program's and every linked bundle's) before
  // main, the way the AOT init_array would
  if (hasStaticCtors) {
    auto initSym = ExitOnErr(ctx->jit->lookup("__sun_run_static_ctors"));
    void (*initFP)() = initSym.getAddress().toPtr<void (*)()>();
    initFP();
  }

  // Lookup and execute with appropriate type
  auto ExprSymbol = ExitOnErr(ctx->jit->lookup("main"));

  jitCompileTiming.reset();

  SunValue result = invokeJITMain(ExprSymbol.getAddress(), returnType,
                                  mainArgCount == 2, argc, argv);

  // Remove the anonymous module after copying its result.
  ExitOnErr(RT->remove());
  return result;
}

}  // namespace sun::driver
