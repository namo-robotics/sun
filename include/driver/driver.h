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
#include "semantic_analysis/semantic_analysis_state.h"
#include "semantic_analysis/program/semantic_program.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/error.h"

/** Coordinates compiler inputs, analysis, code generation, and execution. */
namespace sun::driver {
using sun::ast::BlockExprAST;
using sun::moon_bundling::MoonImport;
using sun::parsing::Parser;
using sun::semantic_analysis::SemanticAnalysisState;
using sun::semantic_analysis::SemanticAnalyzer;

/**
 * Driver orchestrates the compilation pipeline: parse → analyze → codegen →
 * execute. It owns all compilation components and provides static factory
 * methods for easy construction.
 */
class Driver {
 public:
  /** Receive syntax and checked semantic metadata before library code
   * generation. */
  void setSemanticMetadataCallback(
      std::function<void(const semantic_analysis::program::SemanticProgram&,
                         const std::vector<sun::moon::ModuleMetadata>&)>
          callback) {
    semanticMetadataCallback_ = std::move(callback);
  }

  /**
   * How a compilation treats test_function declarations. Editor analysis
   * (analyzeFiles/analyzeString) never goes through runPipeline, so it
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
  std::shared_ptr<SemanticAnalysisState> analysisState;
  // The tree the pipeline analyzed. Declaration records in `analysisState`
  // point at its nodes, so it is kept for as long as they are.
  std::unique_ptr<BlockExprAST> analyzedTree_;
  /** Complete output of the selected semantic producer, awaiting checking. */
  std::unique_ptr<const sun::semantic_analysis::program::SemanticProgram>
      semanticProgram_;
  std::unique_ptr<sun::codegen::CodegenVisitor> codegenVisitor;
  std::unique_ptr<SemanticAnalyzer> analyzer;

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
  // See setExternSymbolRenames. Empty for a program build.
  std::map<std::string, std::string> externRenames_;
  // Link names of the program's own C externs that no rename applied to,
  // i.e. the symbols it expects the final link to provide unprefixed.
  std::vector<std::string> unmappedExternLinkNames_;
  /** Export consumers receive independent outputs after successful borrow
   * checking. */
  std::function<void(const semantic_analysis::program::SemanticProgram&,
                     const std::vector<sun::moon::ModuleMetadata>&)>
      semanticMetadataCallback_;
  /** Retained syntax and declaration metadata prepared in the library's scopes.
   */
  std::vector<sun::moon::ModuleMetadata> libraryMetadata_;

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
         std::shared_ptr<SemanticAnalysisState> analysisState,
         std::unique_ptr<sun::codegen::CodegenVisitor> codegenVisitor,
         std::unique_ptr<SemanticAnalyzer> analyzer)
      : ctx(std::move(ctx)),
        analysisState(std::move(analysisState)),
        codegenVisitor(std::move(codegenVisitor)),
        analyzer(std::move(analyzer)) {}

  /**
   * Internal helper: run full pipeline on parsed AST
   */
  sun::driver::SunValue runPipeline(std::unique_ptr<BlockExprAST> program,
                                    Parser& parser, bool execute, int argc = 0,
                                    char** argv = nullptr);

  /**
   * Strip test functions (production builds) or collect them, make them
   * public and splice in the synthesized runner main (test builds). Runs
   * first in runPipeline, before any analysis.
   */
  void applyTestHandling(BlockExprAST& blockAst);

  /** Start independent declaration and type storage for editor analysis. */
  void startAnalysisSession();

  /** Lower syntax and check shared prerequisites before choosing an analyzer.
   * For example, interpolation must have the standard library available.
   * @param blockAst Parsed syntax to prepare in place.
   * @param parser Parser supplying source feature information.
   */
  void prepareProgramForAnalysis(BlockExprAST& blockAst, Parser& parser);

  /** Analyze prepared syntax and publish an owned semantic program.
   * For example, a function produces declarations and immutable operations.
   * @param blockAst Prepared syntax for the entire compilation request.
   * @param partial Optional destination for completed records after an error.
   */
  void analyzePreparedProgram(
      BlockExprAST& blockAst,
      std::unique_ptr<const semantic_analysis::program::SemanticSnapshot>*
          partial = nullptr);

  /** Validate a published entrypoint against native or JIT result requirements.
   */
  void prepareMainEntry(
      const semantic_analysis::program::SemanticProgram& program, bool execute);

  /**
   * Register a source string for error reporting and create its parser
   */
  Parser prepareStringParser(const std::string& source,
                             const std::string& filePath);

  /**
   * Generate configured C binding files, then read, parse and merge manifest
   * sources and protobuf modules. sourceOverrides maps a canonical path to text
   * used instead of the file on disk (an editor's unsaved buffer). Prepared
   * protobuf modules are parsed alongside any schemas named in protoFiles.
   */
  std::unique_ptr<BlockExprAST> parseAndMergeFiles(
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
   * Parse prepared protobuf Sun modules into parsedFiles/canonicalPaths
   * and register their generated text for diagnostics.
   */
  void parseSynthesizedProtoModules(
      const std::vector<sun::moon_bundling::SynthesizedProtoModule>&
          protoModules,
      std::vector<std::unique_ptr<BlockExprAST>>& parsedFiles,
      std::vector<std::string>& canonicalPaths);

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
   */
  void compileString(const std::string& source,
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
     * Retains frontend working data for callers inspecting the analysis session.
     * Semantic output and editor queries do not depend on this state.
     */
    std::shared_ptr<SemanticAnalysisState> state;
    /** Complete semantic output when analysis succeeds; absent after an error.
     */
    std::unique_ptr<const semantic_analysis::program::SemanticProgram> semantic;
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
   * Parse and analyze a set of files (merged like compileFiles) without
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
   * This is the merged-AST compilation model: all files are parsed and merged
   * into a single AST before semantic analysis and codegen.
   * @param sourceFiles List of .sun source files to compile
   * @param moonImports Precompiled .moon libraries with optional aliasing
   * @param protoFiles .proto schemas to synthesize into Sun modules
   * @param sourceOverrides Editor buffers keyed by normalized source paths
   * @param protoModules Already synthesized modules, avoiding schema
   * regeneration; omit their schemas from protoFiles
   */
  void compileFiles(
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
