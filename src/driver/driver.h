#pragma once

#include <llvm/ExecutionEngine/Orc/AbsoluteSymbols.h>
#include <llvm/Support/TargetSelect.h>

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "abi/exception_layout.h"
#include "codegen/codegen.h"
#include "codegen/codegen_visitor.h"
#include "driver/sun_value.h"
#include "moon_bundling/moon_import.h"
#include "moon_bundling/proto_importer.h"
#include "parsing/parser.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/error.h"

/** Coordinates compiler inputs, analysis, code generation, and execution. */
namespace sun::driver {
using sun::ast::BlockExprAST;
using sun::moon_bundling::MoonImport;
using sun::parsing::Parser;
using sun::semantic_analysis::ProgramInterface;
using sun::semantic_analysis::SemanticAnalyzer;

/**
 * Driver orchestrates the compilation pipeline: parse → analyze → codegen →
 * execute. It owns all compilation components and provides static factory
 * methods for easy construction.
 */
class Driver {
 public:
  /** Owns semantic results and library metadata produced during compilation.
   * For example, the moon builder packages these records with generated code.
   */
  struct CompilationOutput {
    /** Immutable semantic result, independent of syntax and the analyzer. */
    std::unique_ptr<const semantic_analysis::program::SemanticUnit>
        semanticUnit;
    /** Export records for a library; empty for an executable compilation. */
    std::vector<sun::moon::ModuleMetadata> libraryMetadata;
    /** Startup priority assigned after imported libraries. */
    uint32_t staticInitOrder = 0;
  };

  /**
   * How a compilation treats test_function declarations. Editor analysis
   * (analyzeFiles/analyzeString) never goes through compileAst, so it
   * always sees tests and needs no mode.
   */
  enum class TestHandling {
    Strip,    // production (default): tests removed before analysis
    Compile,  // test binary: tests kept, test_files loaded, runner synthesized
  };

 private:
  // Loaded runtime outlives the JIT and its generated code.
  std::shared_ptr<void> exceptionRuntime_;
  // Owned components
  std::unique_ptr<sun::codegen::CodegenContext> ctx;
  std::unique_ptr<sun::codegen::CodegenVisitor> codegenVisitor;

  // Base directory for resolving relative imports
  std::string baseDir;

  // Whether to print LLVM IR to stdout (controlled by --emit-ir)
  bool dumpIR = false;

  // If true, dump all reachable functions; if false, only user-defined
  bool dumpReachable = false;

  // Debug mode: generate AST DOT graph and IR dump
  bool debugMode_ = false;
  std::string debugFolder_;

  // See setTestHandling
  TestHandling testHandling_ = TestHandling::Strip;

  // Moon libraries to preload for single-file compilation modes
  std::vector<MoonImport> moonImports_;
  std::vector<std::string> protoFiles_;
  bool dumpProtoSun_ = false;

  // See setOwnBundleHash. Empty for a program build.
  std::string ownBundleHash_;
  // See getStaticInitOrder. Known once the imports have been read.
  uint32_t staticInitOrder_ = 0;
  /** File-list entrypoints retain their historical module-first initialization. */
  bool groupModuleInitializers_ = false;
  // See setExternSymbolRenames. Empty for a program build.
  std::map<std::string, std::string> externRenames_;
  // Link names of the program's own C externs that no rename applied to,
  // i.e. the symbols it expects the final link to provide unprefixed.
  std::vector<std::string> unmappedExternLinkNames_;
  // Whether the last compilation saw any test functions or test_files
  bool hasTests_ = false;

  // Complete executables may discard definitions not reachable from main.
  bool executable_ = false;

  // Static archives the program's own manifest declares under `archives:`,
  // resolved to paths. A bundle build packs them into the .moon; a program
  // build (including a library's test binary) links them directly.
  std::vector<std::string> manifestArchivePaths_;

  // Every static archive this compilation must link: the manifest's own,
  // plus those carried by imported .moon bundles, which are extracted to a
  // temp directory as `<archive set hash>/<name>`.
  std::vector<std::string> nativeArchivePaths_;
  std::filesystem::path archiveTempDir_;

  /**
   * Gather the archives to link: the manifest's own, then those carried by
   * the bundles just linked (put on disk first), so AOT can pass them to the
   * linker and the JIT can load them. Warns when the set looks troublesome:
   * two versions of one library, or a plain extern naming a symbol a bundle
   * carries only under its own prefix.
   */
  void collectNativeArchives(const std::set<std::string>& linkedModules);

  /**
   * Load the gathered archives into the JIT, exactly as the AOT link would
   * link them.
   */
  void registerArchivesWithJIT();

  /**
   * Private constructor - use factory methods
   */
  Driver(std::unique_ptr<sun::codegen::CodegenContext> ctx,
         std::unique_ptr<sun::codegen::CodegenVisitor> codegenVisitor)
      : ctx(std::move(ctx)), codegenVisitor(std::move(codegenVisitor)) {}

  /** Compile parsed syntax into verified LLVM IR without executing it.
   * For example, a native build adapts main to return a process exit status.
   * @param program Parsed syntax consumed by compilation.
   * @param parser Parser supplying source features and precompiled imports.
   * @param forJIT Whether to prepare IR and an entrypoint for JIT execution.
   * @return Owned semantic results and library metadata, or empty output if
   * parsing failed.
   */
  CompilationOutput compileAst(std::unique_ptr<BlockExprAST> program,
                               Parser& parser, bool forJIT);

  /** Write the parsed syntax graph when debug output is enabled.
   * @param blockAst Syntax after test handling and before lowering.
   */
  void writeDebugAst(BlockExprAST& blockAst);

  /** Write the analyzed scope tree when debug output is enabled.
   * @param analyzer Analysis session whose scopes are written.
   */
  void writeDebugScopes(const SemanticAnalyzer& analyzer);

  /** Run borrow checking before code generation or returning library metadata.
   * For example, an invalid borrow stops compilation here.
   * @param program Semantic result to check without taking ownership.
   */
  void runBorrowChecking(
      const semantic_analysis::program::SemanticUnit& program);

  /** Generate LLVM IR, link imported definitions, and collect native archives.
   * For example, executable builds link only reachable imported symbols.
   * @param program Semantic result to compile without taking ownership.
   * @param parser Parser supplying precompiled imports for this compilation.
   */
  void generateAndLinkIR(
      const semantic_analysis::program::SemanticUnit& program, Parser& parser);

  /** Finish exception storage and debug information before LLVM passes.
   * For example, builds without full debug information retain only line tables
   * when exception traces require them.
   */
  void finalizeGeneratedIR();

  /** Prune executable code and run the applicable LLVM optimization passes.
   * For example, native executable builds defer optimization to native
   * emission.
   * @param execute Whether this compilation will execute through the JIT.
   */
  void optimizeGeneratedIR(bool execute);

  /** Write user-defined IR to the debug folder when debug output is enabled. */
  void writeDebugIR();

  /** Adapt main to the native exit-status convention or reject its result type.
   * For example, a void main receives a wrapper that returns zero.
   */
  void prepareNativeMain();

  /** Print reachable or user-defined IR according to the requested dump mode.
   */
  void printRequestedIR();

  /** Load generated code, run static initializers and main, and release it.
   * For example, string results are copied before removing the JIT module.
   * @param argc Number of command-line arguments passed to main.
   * @param argv Command-line argument strings passed to main.
   * @return The result of main, or VoidValue if main is missing or returns
   * void.
   */
  SunValue executeJITModule(int argc, char** argv);

  /**
   * Strip test functions (production builds) or collect them, make them
   * public and splice in the synthesized runner main (test builds). Runs
   * first in compileAst, before any analysis.
   */
  void applyTestHandling(BlockExprAST& blockAst);

  /** Lower parsed syntax and prepare its imports for semantic analysis.
   * For example, interpolation is rewritten before imported declarations are
   * inserted. The caller retains the tree if preparation throws.
   * @param parsedAst Tree to transform in place and transfer on success.
   * @param parser Parser supplying source feature information.
   * @return The owned lowered tree, without copying its nodes.
   */
  std::unique_ptr<BlockExprAST> prepareProgramForAnalysis(
      std::unique_ptr<BlockExprAST>&& parsedAst, Parser& parser);

  /** Analyze prepared syntax and return an owned semantic unit.
   * For example, a function produces declarations and immutable operations.
   * @param blockAst Prepared syntax for the entire compilation request.
   * @param state Optional working state retained by editor callers; otherwise
   * a new state is created for this analysis.
   * @param partial Optional destination for completed records after an error.
   * @return Owned semantic result, library metadata, and startup priority.
   */
  CompilationOutput runSemanticAnalysis(
      BlockExprAST& blockAst,
      std::shared_ptr<ProgramInterface> programInterface = nullptr,
      std::unique_ptr<const semantic_analysis::program::SemanticSnapshot>*
          partial = nullptr);

  /** Validate a published entrypoint against native or JIT result requirements.
   */
  void prepareMainEntry(const semantic_analysis::program::SemanticUnit& program,
                        bool execute);

  /**
   * Register a source string for error reporting and create its parser
   */
  Parser prepareStringParser(const std::string& source,
                             const std::string& filePath);

  /**
   * Generate configured C binding files, then read and parse manifest
   * sources and protobuf modules. sourceOverrides maps a canonical path to text
   * used instead of the file on disk (an editor's unsaved buffer). Prepared
   * protobuf modules are parsed alongside any schemas named in protoFiles.
   */
  std::unique_ptr<BlockExprAST> parseSourceFiles(
      const std::vector<std::string>& sourceFiles,
      const std::vector<std::string>& protoFiles,
      const std::map<std::string, std::string>& sourceOverrides,
      const std::vector<sun::moon_bundling::SynthesizedProtoModule>&
          protoModules = {});

  /**
   * Initialize LLVM targets once (thread-safe)
   */
  static void ensureLLVMInitialized() {
    static std::once_flag flag;
    std::call_once(flag, []() {
      llvm::InitializeNativeTarget();
      llvm::InitializeNativeTargetAsmPrinter();
      llvm::InitializeNativeTargetAsmParser();
    });
  }

  /**
   * Append prepared protobuf sources as file nodes in the program and register
   * their generated text for diagnostics.
   */
  void parseSynthesizedProtoModules(
      const std::vector<sun::moon_bundling::SynthesizedProtoModule>&
          protoModules,
      BlockExprAST& program);

  /** Writes LLVM IR for user-defined code to the supplied stream. */
  void dumpUserDefinedIR(llvm::raw_ostream& OS);
  /** Saves LLVM IR for user-defined code to a file. */
  void writeUserDefinedIR(const std::string& path);

 public:
  /** Selects how compilation discovers and emits test functions. */
  void setTestHandling(TestHandling handling) { testHandling_ = handling; }

  /**
   * True when the last compilation encountered test functions or the
   * manifest listed test_files. Valid after compileFile/executeFile.
   */
  bool programHasTests() const { return hasTests_; }

  /**
   * Create a JIT driver with independent debug-info and optimization settings.
   */
  static std::unique_ptr<Driver> createForJIT(
      const std::string& moduleName = "sun", bool debugInfo = false,
      bool optimize = true,
      unsigned exceptionTraceDepth = sun::abi::exceptions::defaultTraceDepth);

  /**
   * Create a Driver for AOT compilation (no JIT). A non-empty targetTriple
   * cross-compiles for that target (object/IR emission only — linking and
   * execution stay host-only). debugInfo enables DWARF emission.
   * Optimization is enabled by default, independently of debug info.
   */
  static std::unique_ptr<Driver> createForAOT(
      const std::string& moduleName = "module",
      const std::string& targetTriple = "", bool debugInfo = false,
      bool optimize = true,
      unsigned exceptionTraceDepth = sun::abi::exceptions::defaultTraceDepth);

  /**
   * Execute a source string with optional command-line arguments
   * filePath is used for error messages (optional)
   */
  sun::driver::SunValue executeString(const std::string& source, int argc = 0,
                                      char** argv = nullptr,
                                      const std::string& filePath = "");

  /**
   * Execute a file with optional command-line arguments; returns main()'s
   * value (VoidValue for void main)
   */
  sun::driver::SunValue executeFile(const std::string& filename, int argc = 0,
                                    char** argv = nullptr);

  /**
   * Compile a source string to IR without executing
   * filePath is used for error messages (optional)
   * @return Owned semantic results and library metadata.
   */
  CompilationOutput compileString(const std::string& source,
                                  const std::string& filePath = "");

  /**
   * Compile a file to IR without executing
   */
  void compileFile(const std::string& filename);

  /**
   * A program that was parsed and semantically analyzed but not compiled.
   * `ast` is null only when parsing failed. `error` holds the first error
   * raised; semantic output or a partial snapshot retains completed records
   * for editor tooling while a file is mid-edit.
   */
  struct AnalyzedProgram {
    /**
     * Retains the shared program interface for session inspection. Private
     * worker state belongs to the analyzer. Semantic output and editor queries
     * own their records independently of both.
     */
    std::shared_ptr<ProgramInterface> programInterface;
    /** Complete semantic output when analysis succeeds; absent after an error.
     */
    std::unique_ptr<const semantic_analysis::program::SemanticUnit> semantic;
    /** Completed records retained when semantic analysis reports an error. */
    std::unique_ptr<const semantic_analysis::program::SemanticSnapshot> partial;
    std::unique_ptr<BlockExprAST> ast;
    std::optional<sun::support::SunError> error;
  };

  /**
   * Parse and analyze a source string without generating code
   */
  AnalyzedProgram analyzeString(const std::string& source,
                                const std::string& filePath = "");

  /**
   * Parse and analyze a set of retained source files without
   * generating code. sourceOverrides maps a canonical path to in-memory text
   * used instead of the file on disk.
   */
  AnalyzedProgram analyzeFiles(
      const std::vector<std::string>& sourceFiles,
      const std::vector<MoonImport>& moonImports = {},
      const std::vector<std::string>& protoFiles = {},
      const std::map<std::string, std::string>& sourceOverrides = {});

  /**
   * Make a static archive named with -l resolvable by the JIT. Shared
   * libraries are dlopen'd into the process instead; an archive has to go
   * through the JIT's own linker. Throws when the archive cannot be read.
   * No effect on an AOT driver, which passes archives to the system linker.
   */
  void addJITStaticLibrary(const std::string& path);

  /**
   * Set moon libraries to preload for single-file compilation modes
   * (executeString, compileFile, etc.)
   */
  void setMoonImports(std::vector<MoonImport> imports) {
    moonImports_ = std::move(imports);
  }

  /**
   * Set .proto schemas to import natively (see ProtoImporter): each is
   * synthesized into ordinary Sun source and compiled with the program.
   */
  void setProtoFiles(std::vector<std::string> protos) {
    protoFiles_ = std::move(protos);
  }

  /**
   * Print the Sun source synthesized from each imported .proto to stdout
   */
  void setDumpProtoSun(bool dump) { dumpProtoSun_ = dump; }

  /**
   * Compile as the body of a .moon bundle with this hash, which is the
   * bundle's input hash (see input_hash.h): the program's own declarations are
   * analyzed under a `$hash$` module scope, so every symbol and struct type is
   * spelled the way importers of the bundle will spell it. Must be set before
   * compileFiles.
   */
  void setOwnBundleHash(std::string hash) { ownBundleHash_ = std::move(hash); }

  /**
   * Where the startup function of the code being compiled runs relative to
   * those of its imports: zero when it imports nothing, otherwise one more
   * than the highest value among the imported bundles. A bundle records it so
   * its own importers can order themselves after it. Valid once analysis has
   * finished, which includes the metadata callback.
   */
  uint32_t getStaticInitOrder() const { return staticInitOrder_; }

  /**
   * C symbols the bundle being built carries in its archives, mapped to
   * their prefixed spelling (`SSL_new` -> `$sethash$_SSL_new`). The
   * program's own `extern "C"` declarations naming a key are emitted, and
   * recorded in the bundle's metadata, under the value, so the bundle and
   * its importers bind to the carried copy. Must be set before compileFiles.
   */
  void setExternSymbolRenames(std::map<std::string, std::string> renames) {
    externRenames_ = std::move(renames);
  }

  /**
   * Compile multiple source files with optional precompiled moon libraries
   * Each file retains its syntax and module fragments in the program AST.
   * Semantic analysis shares logical module identities across those fragments.
   * @param sourceFiles List of .sun source files to compile
   * @param moonImports Precompiled .moon libraries with optional aliasing
   * @param protoFiles .proto schemas to synthesize into Sun modules
   * @param sourceOverrides Editor buffers keyed by normalized source paths
   * @param protoModules Already synthesized modules, avoiding schema
   * regeneration; omit their schemas from protoFiles
   * @return Owned semantic results, library metadata, and startup priority
   * after compilation succeeds.
   */
  CompilationOutput compileFiles(
      const std::vector<std::string>& sourceFiles,
      const std::vector<MoonImport>& moonImports = {},
      const std::vector<std::string>& protoFiles = {},
      const std::map<std::string, std::string>& sourceOverrides = {},
      const std::vector<sun::moon_bundling::SynthesizedProtoModule>&
          protoModules = {});

  /**
   * Execute multiple source files with optional precompiled moon libraries
   * @param sourceFiles List of .sun source files to compile and execute
   * @param moonImports Precompiled .moon libraries with optional aliasing
   * @param argc Argument count for main()
   * @param argv Argument vector for main()
   * @param protoFiles Protobuf schemas to synthesize into Sun modules
   */
  sun::driver::SunValue executeFiles(
      const std::vector<std::string>& sourceFiles,
      const std::vector<MoonImport>& moonImports = {}, int argc = 0,
      char** argv = nullptr, const std::vector<std::string>& protoFiles = {});

  /** Allows pruning unreachable definitions when producing a complete
   * executable. Leave disabled for object files and reusable libraries that
   * export symbols.
   */
  void setExecutable(bool executable) { executable_ = executable; }

  /** Bind a native symbol for this JIT instance before executing source. */
  void defineJITSymbol(const std::string& name, void* address);

  /**
   * Access the underlying module (for emitting object code after compilation)
   */
  llvm::Module& getModule() { return *ctx->mainModule; }

  /**
   * Static archives this compilation must link, as paths on disk: those the
   * program's manifest declares plus those carried by the .moon bundles it
   * linked against. Empty when there are none.
   */
  const std::vector<std::string>& getNativeArchivePaths() const {
    return nativeArchivePaths_;
  }

  /**
   * Enable/disable LLVM IR dumping to stdout
   */
  void setDumpIR(bool dump) { dumpIR = dump; }

  /**
   * Enable dumping all reachable functions (includes stdlib)
   */
  void setDumpReachable(bool dump) { dumpReachable = dump; }

  /**
   * Enable debug mode and set the debug output folder
   * Creates &lt;basename&gt;_debug/ folder with ast.dot and ir.ll
   */
  void setDebugMode(bool enable, const std::string& inputFile = "");

  /** Returns the directory used for compiler inspection artifacts. */
  const std::string& getDebugFolder() const { return debugFolder_; }

  /**
   * Print only user-defined IR (filters out imports and linked libraries)
   */
  void printUserDefinedIR();

  /**
   * Print IR for all functions reachable from main() (includes stdlib)
   */
  void printReachableIR();
};

}  // namespace sun::driver
