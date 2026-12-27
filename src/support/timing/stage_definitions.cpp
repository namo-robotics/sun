/** Defines the static compiler timing registry and its report labels. */
#include "support/timing/stage_definitions.h"

#include <array>
#include <cstddef>
#include <span>
#include <string_view>

/** Defines the registered compiler operations and their report metadata. */
namespace sun::support::timing_stages {
/** Keeps construction unavailable to instrumentation call sites. */
namespace detail {
/** Creates the immutable definitions stored in this translation unit. */
class DefinitionFactory {
 public:
  /** Constructs metadata for a registered operation, such as Parse.
   * @param name Stable report label.
   * @param category Accounting role of the operation.
   * @param description Explanation shown in the report.
   * @return A definition for initialization of a process-lifetime object. */
  static constexpr StageDefinition make(std::string_view name,
                                        Category category,
                                        std::string_view description) {
    return StageDefinition(name, category, description);
  }
};
}  // namespace detail

constinit const StageDefinition CompilationJob =
    detail::DefinitionFactory::make(
        "compilation job", Category::Job,
        "Measures one product build, including cache decisions and cleanup.");

constinit const StageDefinition CommandSetup = detail::DefinitionFactory::make(
    "command setup", Category::Compiler,
    "Parses command arguments and prepares the command environment.");

constinit const StageDefinition JobSetup = detail::DefinitionFactory::make(
    "compilation job setup", Category::Compiler,
    "Resolves command options into compilation job settings.");

constinit const StageDefinition BuildContextSetup =
    detail::DefinitionFactory::make(
        "build context setup", Category::Compiler,
        "Reads and applies the context supplied to a custom build compiler.");

constinit const StageDefinition PackageSetup = detail::DefinitionFactory::make(
    "package setup", Category::Compiler,
    "Loads the package graph and configures product compilation.");

constinit const StageDefinition DependencyResolution =
    detail::DefinitionFactory::make(
        "dependency resolution", Category::Compiler,
        "Resolves source and library inputs and prepares generated inputs "
        "before hashing.");

constinit const StageDefinition InputHashing = detail::DefinitionFactory::make(
    "input hashing", Category::Compiler,
    "Prepares and hashes the inputs that determine artifact reuse.");

constinit const StageDefinition CacheLookup = detail::DefinitionFactory::make(
    "artifact cache lookup", Category::Compiler,
    "Reads the existing artifact record and checks whether inputs match.");

constinit const StageDefinition CBindings = detail::DefinitionFactory::make(
    "C binding generation", Category::Compiler,
    "Generates Sun declarations for configured C dependencies.");

constinit const StageDefinition DriverSetup = detail::DefinitionFactory::make(
    "compiler driver setup", Category::Compiler,
    "Creates the compiler driver and its target-specific state.");

constinit const StageDefinition CompileInputs = detail::DefinitionFactory::make(
    "input compilation", Category::Compiler,
    "Compiles the selected source inputs, including nested frontend and "
    "LLVM stages.");

constinit const StageDefinition Parse =
    detail::DefinitionFactory::make("source parsing", Category::Compiler,
                                    "Parses Sun source into a syntax tree.");

constinit const StageDefinition Lowering = detail::DefinitionFactory::make(
    "syntax lowering", Category::Compiler,
    "Lowers parsed syntax into the form used by semantic analysis.");

constinit const StageDefinition MoonImports = detail::DefinitionFactory::make(
    "Moon library import loading", Category::Compiler,
    "Loads declarations and metadata from imported Moon libraries.");

constinit const StageDefinition SemanticAnalysis =
    detail::DefinitionFactory::make(
        "semantic analysis", Category::Compiler,
        "Resolves names and types and checks program semantics.");

constinit const StageDefinition SemanticImportMoonLibraries =
    detail::DefinitionFactory::make("semantic import Moon libraries",
                                    Category::Compiler,
                                    "Registers and completes Moon library "
                                    "declarations on the serial frontend "
                                    "path.");

constinit const StageDefinition SemanticRegisterDeclarations =
    detail::DefinitionFactory::make(
        "semantic register declarations", Category::Compiler,
        "Assigns source identities and names and registers globals, types, and "
        "templates in their scopes.");

constinit const StageDefinition SemanticBindUsingStatements =
    detail::DefinitionFactory::make(
        "semantic bind using statements", Category::Compiler,
        "Binds using statements in registered module scopes "
        "before contract resolution.");

constinit const StageDefinition SemanticMergePartialClasses =
    detail::DefinitionFactory::make("semantic merge partial classes",
                                    Category::Compiler,
                                    "Merges partial-class methods into primary "
                                    "definitions before contract resolution.");

constinit const StageDefinition SemanticCollectDeclarations =
    detail::DefinitionFactory::make("semantic collect declarations",
                                    Category::Compiler,
                                    "Resolves available declaration types and "
                                    "queues pending declarations.");

constinit const StageDefinition SemanticEvaluateConstants =
    detail::DefinitionFactory::make("semantic evaluate constants",
                                    Category::Compiler,
                                    "Completes pending declarations and "
                                    "evaluates their required constants.");

constinit const StageDefinition SemanticAnalyzePrerequisiteBodies =
    detail::DefinitionFactory::make("semantic analyze prerequisite bodies",
                                    Category::Compiler,
                                    "Checks only bodies requested by "
                                    "declaration-time constant evaluation.");

constinit const StageDefinition SemanticAnalyzeBodies =
    detail::DefinitionFactory::make(
        "semantic analyze bodies", Category::Compiler,
        "Checks source bodies and runtime initializers and drains "
        "specialization bodies.");

constinit const StageDefinition SemanticAnalyzeSpecializationBodies =
    detail::DefinitionFactory::make(
        "semantic analyze specialization bodies", Category::Compiler,
        "Drains prepared specialization bodies, including recursively "
        "discovered requests.");

constinit const StageDefinition SemanticEvaluateGlobalInitializers =
    detail::DefinitionFactory::make(
        "semantic evaluate global initializers", Category::Compiler,
        "Classifies global initialization and constructs startup decisions.");

constinit const StageDefinition SemanticCheckLibraryAssertions =
    detail::DefinitionFactory::make("semantic check library assertions",
                                    Category::Compiler,
                                    "Checks Moon library target assertions "
                                    "before publishing semantic output.");

constinit const StageDefinition SemanticPublishProgram =
    detail::DefinitionFactory::make("semantic publish program",
                                    Category::Compiler,
                                    "Finalizes persistent identities and "
                                    "validates and publishes semantic output.");

constinit const StageDefinition BorrowCheck = detail::DefinitionFactory::make(
    "borrow checking", Category::Compiler,
    "Checks ownership, borrowing, and reference lifetimes.");
constinit const StageDefinition BorrowCheckSetup =
    detail::DefinitionFactory::make(
        "borrow checker storage setup", Category::Compiler,
        "Selects global storage, then builds field storage and initializes "
        "globals, captures, and parameters for each checked function or "
        "initializer.");

constinit const StageDefinition IRGeneration = detail::DefinitionFactory::make(
    "LLVM IR generation", Category::Compiler,
    "Generates LLVM intermediate representation from the checked program.");

constinit const StageDefinition MoonLink = detail::DefinitionFactory::make(
    "Moon library linking", Category::Compiler,
    "Links imported Moon library definitions into the LLVM module.");

constinit const StageDefinition PruneUnreachable =
    detail::DefinitionFactory::make(
        "unreachable definition removal", Category::Compiler,
        "Removes definitions unreachable from the executable entry points.");

constinit const StageDefinition PartitionCompilationUnits =
    detail::DefinitionFactory::make(
        "compilation unit partitioning and serialization", Category::Compiler,
        "Assigns definitions, serializes modules, and plans ThinLTO imports.");
constinit const StageDefinition CloneCompilationUnit =
    detail::DefinitionFactory::make("compilation unit cloning",
                                    Category::Compiler,
                                    "Clones the combined module while "
                                    "retaining a unit's owned definitions.");
constinit const StageDefinition SerializeCompilationUnit =
    detail::DefinitionFactory::make(
        "compilation unit bitcode serialization", Category::Compiler,
        "Writes module bitcode for isolation or the cross-unit symbol digest.");
constinit const StageDefinition PlanThinLTOImports =
    detail::DefinitionFactory::make("ThinLTO import planning",
                                    Category::Compiler,
                                    "Reads units, writes summarized bitcode, "
                                    "and selects cross-unit imports.");
constinit const StageDefinition DeserializeCompilationUnit =
    detail::DefinitionFactory::make(
        "compilation unit deserialization", Category::Compiler,
        "Reads bitcode into a worker-owned LLVM context.");
constinit const StageDefinition ImportThinLTOFunctions =
    detail::DefinitionFactory::make("ThinLTO function importing",
                                    Category::Compiler,
                                    "Imports selected bodies into an isolated "
                                    "worker module for optimization.");
constinit const StageDefinition ParallelNativeCompilation =
    detail::DefinitionFactory::make(
        "parallel native compilation", Category::Container,
        "Schedules isolated optimization and object emission workers.");

constinit const StageDefinition CompileNativeUnit =
    detail::DefinitionFactory::make(
        "native compilation unit", Category::Container,
        "Deserializes, optimizes, and emits one independent native unit.");

constinit const StageDefinition Optimize = detail::DefinitionFactory::make(
    "LLVM optimization", Category::Compiler,
    "Runs the configured LLVM optimization pipeline.");

constinit const StageDefinition Verify = detail::DefinitionFactory::make(
    "LLVM module verification", Category::Compiler,
    "Verifies the generated LLVM module.");

constinit const StageDefinition JITCompile = detail::DefinitionFactory::make(
    "just-in-time compilation", Category::Compiler,
    "Prepares the JIT module, resolves code, and performs initialization "
    "within the existing JIT compilation scope.");

constinit const StageDefinition WriteLLVMIR = detail::DefinitionFactory::make(
    "LLVM IR output", Category::Compiler,
    "Writes the complete LLVM module to the requested output file.");

constinit const StageDefinition ObjectEmission =
    detail::DefinitionFactory::make(
        "object file emission", Category::Container,
        "Groups machine-code generation and object-file processing.");

constinit const StageDefinition ExceptionRuntimeStorage =
    detail::DefinitionFactory::make(
        "exception runtime storage setup", Category::Compiler,
        "Defines storage required by the exception runtime in the LLVM "
        "module.");

constinit const StageDefinition TargetMachineSetup =
    detail::DefinitionFactory::make(
        "target machine setup", Category::Compiler,
        "Selects and configures the LLVM target machine and data layout.");

constinit const StageDefinition ExceptionSourcePreparation =
    detail::DefinitionFactory::make(
        "exception source preparation", Category::Compiler,
        "Prepares source-location metadata for native exception diagnostics.");

constinit const StageDefinition ObjectOutputSetup =
    detail::DefinitionFactory::make(
        "object file output setup", Category::Compiler,
        "Opens the object output and configures the machine-code pass "
        "manager.");

constinit const StageDefinition MachineCodeGeneration =
    detail::DefinitionFactory::make(
        "machine code generation", Category::Compiler,
        "Runs the LLVM machine-code pass manager to emit object code.");

constinit const StageDefinition ObjectFlush = detail::DefinitionFactory::make(
    "object file flush", Category::Compiler,
    "Flushes and closes the initial object output stream.");

constinit const StageDefinition ObjectRead = detail::DefinitionFactory::make(
    "object file reading", Category::Compiler,
    "Reads the emitted object for exception-source indexing.");

constinit const StageDefinition ExceptionSourceIndexing =
    detail::DefinitionFactory::make(
        "exception source indexing", Category::Compiler,
        "Builds exception-source indexes using the emitted object and LLVM "
        "module.");

constinit const StageDefinition ObjectRewrite = detail::DefinitionFactory::make(
    "object file rewriting", Category::Compiler,
    "Writes the object containing the completed exception-source indexes.");

constinit const StageDefinition ObjectResourceCleanup =
    detail::DefinitionFactory::make(
        "object resource cleanup", Category::Compiler,
        "Releases backend passes, target state, and object-processing "
        "buffers.");

constinit const StageDefinition NativeLink = detail::DefinitionFactory::make(
    "native executable linking", Category::Container,
    "Groups native linker setup, execution, diagnostics, and runtime "
    "cleanup.");

constinit const StageDefinition LinkSetup = detail::DefinitionFactory::make(
    "native linker setup", Category::Compiler,
    "Selects the linker and constructs its command and runtime inputs.");

constinit const StageDefinition ToolLookup = detail::DefinitionFactory::make(
    "external tool lookup", Category::ChildWait,
    "Waits for the shell to check whether a required tool is available.");

constinit const StageDefinition ExceptionRuntimePreparation =
    detail::DefinitionFactory::make(
        "exception runtime preparation", Category::Compiler,
        "Extracts the runtime archive or fallback source and adds it to the "
        "link command.");

constinit const StageDefinition NativeLinkDriver =
    detail::DefinitionFactory::make(
        "native linker execution", Category::ChildWait,
        "Launches the native driver, collects output, and waits for linking "
        "and "
        "any fallback runtime compilation.");

constinit const StageDefinition LinkDiagnostics =
    detail::DefinitionFactory::make(
        "native linker diagnostics", Category::Compiler,
        "Formats captured native-linker diagnostics.");

constinit const StageDefinition RuntimeCleanup =
    detail::DefinitionFactory::make(
        "temporary runtime file cleanup", Category::Compiler,
        "Removes the temporary runtime input after linking and debug-symbol "
        "collection.");

constinit const StageDefinition DebugSymbolCollection =
    detail::DefinitionFactory::make(
        "debug symbol collection", Category::ChildWait,
        "Waits for the external tool that collects native debug symbols.");

constinit const StageDefinition ObjectCleanup = detail::DefinitionFactory::make(
    "temporary object file cleanup", Category::Compiler,
    "Removes the temporary object after successful executable linking.");

constinit const StageDefinition CompilerCleanup =
    detail::DefinitionFactory::make(
        "compiler cleanup", Category::Compiler,
        "Destroys the compilation driver and releases its state.");

constinit const StageDefinition MoonSerialization =
    detail::DefinitionFactory::make(
        "Moon library serialization", Category::Compiler,
        "Serializes compiled modules, metadata, and native archives into a "
        "Moon "
        "bundle.");

constinit const StageDefinition NativeSymbolPreparation =
    detail::DefinitionFactory::make(
        "native symbol preparation", Category::Compiler,
        "Prepares native archive symbols and renames for a Moon library.");

constinit const StageDefinition CompileLibrary =
    detail::DefinitionFactory::make(
        "Moon library compilation", Category::Compiler,
        "Compiles a Moon library and collects its export metadata.");

constinit const StageDefinition LibraryCleanup =
    detail::DefinitionFactory::make(
        "Moon library cleanup", Category::Compiler,
        "Releases library compiler state, invalidates cached bundles, and "
        "finalizes the build report.");

constinit const StageDefinition MoonDownload = detail::DefinitionFactory::make(
    "Moon dependency download", Category::ChildWait,
    "Waits for the external tool that downloads a Moon dependency.");

constinit const StageDefinition GitDependencyTool =
    detail::DefinitionFactory::make(
        "Git dependency preparation", Category::ChildWait,
        "Waits for Git to prepare a source dependency checkout.");

constinit const StageDefinition SystemDependencyTool =
    detail::DefinitionFactory::make(
        "system dependency check or installation", Category::ChildWait,
        "Waits for an external system-dependency check or installation tool.");

constinit const StageDefinition BuildTool = detail::DefinitionFactory::make(
    "package build tool execution", Category::ChildWait,
    "Waits for a configured package build step.");

constinit const StageDefinition CustomBuildScript =
    detail::DefinitionFactory::make(
        "custom build script", Category::ChildWait,
        "Waits for a custom product build script, including its child compiler "
        "processes.");

constinit const StageDefinition CustomBuildQuery =
    detail::DefinitionFactory::make(
        "custom build library flag query", Category::ChildWait,
        "Queries native library flags while configuring a custom product "
        "build.");

constinit const StageDefinition ArtifactFinalization =
    detail::DefinitionFactory::make(
        "artifact finalization", Category::Compiler,
        "Packages and installs the completed products and their resources.");

std::span<const StageDefinition* const> stageDefinitions() {
  static constexpr std::array definitions{
      &CompilationJob,
      &CommandSetup,
      &JobSetup,
      &BuildContextSetup,
      &PackageSetup,
      &DependencyResolution,
      &InputHashing,
      &CacheLookup,
      &CBindings,
      &DriverSetup,
      &CompileInputs,
      &Parse,
      &Lowering,
      &MoonImports,
      &SemanticAnalysis,
      &SemanticImportMoonLibraries,
      &SemanticRegisterDeclarations,
      &SemanticBindUsingStatements,
      &SemanticMergePartialClasses,
      &SemanticCollectDeclarations,
      &SemanticEvaluateConstants,
      &SemanticAnalyzePrerequisiteBodies,
      &SemanticAnalyzeBodies,
      &SemanticAnalyzeSpecializationBodies,
      &SemanticEvaluateGlobalInitializers,
      &SemanticCheckLibraryAssertions,
      &SemanticPublishProgram,
      &BorrowCheck,
      &BorrowCheckSetup,
      &IRGeneration,
      &MoonLink,
      &PruneUnreachable,
      &PartitionCompilationUnits,
      &CloneCompilationUnit,
      &SerializeCompilationUnit,
      &PlanThinLTOImports,
      &DeserializeCompilationUnit,
      &ImportThinLTOFunctions,
      &ParallelNativeCompilation,
      &CompileNativeUnit,
      &Optimize,
      &Verify,
      &JITCompile,
      &WriteLLVMIR,
      &ObjectEmission,
      &ExceptionRuntimeStorage,
      &TargetMachineSetup,
      &ExceptionSourcePreparation,
      &ObjectOutputSetup,
      &MachineCodeGeneration,
      &ObjectFlush,
      &ObjectRead,
      &ExceptionSourceIndexing,
      &ObjectRewrite,
      &ObjectResourceCleanup,
      &NativeLink,
      &LinkSetup,
      &ToolLookup,
      &ExceptionRuntimePreparation,
      &NativeLinkDriver,
      &LinkDiagnostics,
      &RuntimeCleanup,
      &DebugSymbolCollection,
      &ObjectCleanup,
      &CompilerCleanup,
      &MoonSerialization,
      &NativeSymbolPreparation,
      &CompileLibrary,
      &LibraryCleanup,
      &MoonDownload,
      &GitDependencyTool,
      &SystemDependencyTool,
      &BuildTool,
      &CustomBuildScript,
      &CustomBuildQuery,
      &ArtifactFinalization,
  };
  return definitions;
}

std::string_view categoryName(Category category) {
  static constexpr std::array names{
      std::string_view("compiler"), std::string_view("child_wait"),
      std::string_view("container"), std::string_view("job")};
  return names.at(static_cast<size_t>(category));
}

}  // namespace sun::support::timing_stages
