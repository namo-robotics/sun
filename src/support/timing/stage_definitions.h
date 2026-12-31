/** Declares immutable metadata for all compiler timing stages. */
#pragma once

#include <span>
#include <string_view>

/** Defines the registered compiler operations and their report metadata. */
namespace sun::support::timing_stages {
/** Restricts definition construction to this registry's implementation. */
namespace detail {
/** Constructs static definitions without exposing a public constructor. */
class DefinitionFactory;
}  // namespace detail

/** Distinguishes measured work from organizational scopes.
 * For example, ChildWait measures elapsed waiting rather than child CPU time.
 */
enum class Category { Compiler, ChildWait, Container, Job };

/** Immutable metadata shared by all invocations of an operation.
 * For example, Parse describes every parser invocation.
 * Only the central registry can construct definitions; records borrow them
 * for the process lifetime. */
class StageDefinition {
 public:
  const std::string_view name;
  const Category category;
  const std::string_view description;

  /** Definitions cannot be copied into shorter-lived objects. */
  StageDefinition(const StageDefinition&) = delete;
  /** Definitions cannot be reassigned. */
  StageDefinition& operator=(const StageDefinition&) = delete;

 private:
  friend class detail::DefinitionFactory;

  /** Creates metadata for a static registered operation.
   * @param name Stable report label.
   * @param category Accounting role of the operation.
   * @param description Explanation shown in the report. */
  constexpr StageDefinition(std::string_view name, Category category,
                            std::string_view description)
      : name(name), category(category), description(description) {}
};

extern const StageDefinition CompilationJob;
extern const StageDefinition CommandSetup;
extern const StageDefinition JobSetup;
extern const StageDefinition BuildContextSetup;
extern const StageDefinition PackageSetup;
extern const StageDefinition DependencyResolution;
extern const StageDefinition InputHashing;
extern const StageDefinition CacheLookup;
extern const StageDefinition CBindings;
extern const StageDefinition DriverSetup;
extern const StageDefinition CompileInputs;
extern const StageDefinition Parse;
extern const StageDefinition Lowering;
extern const StageDefinition MoonImports;
extern const StageDefinition SemanticAnalysis;
extern const StageDefinition SemanticImportMoonLibraries;
extern const StageDefinition SemanticRegisterDeclarations;
extern const StageDefinition SemanticBindUsingStatements;
extern const StageDefinition SemanticMergePartialClasses;
extern const StageDefinition SemanticCollectDeclarations;
extern const StageDefinition SemanticEvaluateConstants;
extern const StageDefinition SemanticAnalyzePrerequisiteBodies;
extern const StageDefinition SemanticAnalyzeBodies;
extern const StageDefinition SemanticAnalyzeSpecializationBodies;
extern const StageDefinition SemanticEvaluateGlobalInitializers;
extern const StageDefinition SemanticCheckLibraryAssertions;
extern const StageDefinition SemanticFinishAnalysis;
extern const StageDefinition BorrowCheck;
extern const StageDefinition BorrowCheckSetup;
extern const StageDefinition IRGeneration;
extern const StageDefinition MoonLink;
extern const StageDefinition PruneUnreachable;
extern const StageDefinition PartitionCompilationUnits;
extern const StageDefinition CloneCompilationUnit;
extern const StageDefinition SerializeCompilationUnit;
extern const StageDefinition PlanThinLTOImports;
extern const StageDefinition DeserializeCompilationUnit;
extern const StageDefinition ImportThinLTOFunctions;
extern const StageDefinition ParallelNativeCompilation;
extern const StageDefinition CompileNativeUnit;
extern const StageDefinition Optimize;
extern const StageDefinition Verify;
extern const StageDefinition JITCompile;
extern const StageDefinition WriteLLVMIR;
extern const StageDefinition ObjectEmission;
extern const StageDefinition ExceptionRuntimeStorage;
extern const StageDefinition TargetMachineSetup;
extern const StageDefinition ExceptionSourcePreparation;
extern const StageDefinition ObjectOutputSetup;
extern const StageDefinition MachineCodeGeneration;
extern const StageDefinition ObjectFlush;
extern const StageDefinition ObjectRead;
extern const StageDefinition ExceptionSourceIndexing;
extern const StageDefinition ObjectRewrite;
extern const StageDefinition ObjectResourceCleanup;
extern const StageDefinition NativeLink;
extern const StageDefinition LinkSetup;
extern const StageDefinition ToolLookup;
extern const StageDefinition ExceptionRuntimePreparation;
extern const StageDefinition NativeLinkDriver;
extern const StageDefinition LinkDiagnostics;
extern const StageDefinition RuntimeCleanup;
extern const StageDefinition DebugSymbolCollection;
extern const StageDefinition ObjectCleanup;
extern const StageDefinition CompilerCleanup;
extern const StageDefinition MoonSerialization;
extern const StageDefinition NativeSymbolPreparation;
extern const StageDefinition CompileLibrary;
extern const StageDefinition LibraryCleanup;
extern const StageDefinition MoonDownload;
extern const StageDefinition GitDependencyTool;
extern const StageDefinition SystemDependencyTool;
extern const StageDefinition BuildTool;
extern const StageDefinition CustomBuildScript;
extern const StageDefinition CustomBuildQuery;
extern const StageDefinition ArtifactFinalization;

/** Returns pointers to all process-lifetime stage definitions. */
std::span<const StageDefinition* const> stageDefinitions();
/** Returns the stable report label for a stage category. */
std::string_view categoryName(Category category);

}  // namespace sun::support::timing_stages
