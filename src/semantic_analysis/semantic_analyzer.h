/**
 * Owns a semantic analysis session and its cooperating analyzers.
 * The analyzer coordinates declaration preparation and body analysis. The
 * single node entry point establishes source context and dispatches to
 * declaration, statement, or expression checking; specialized analyzers own the
 * rules.
 */

#pragma once

/** Provides shared diagnostics, source tracking, and compiler utilities. */
namespace sun::support {
struct SourceLocation;
}

#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#include "ast/type_annotation.h"
#include "semantic_analysis/access_checker.h"
#include "semantic_analysis/analysis_context.h"
#include "semantic_analysis/body_analyzer.h"
#include "semantic_analysis/call_analysis/call_analyzer.h"
#include "semantic_analysis/class_analysis/class_analyzer.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_analyzer.h"
#include "semantic_analysis/enum_analyzer.h"
#include "semantic_analysis/expression_analysis/expression_analyzer.h"
#include "semantic_analysis/inference_result.h"
#include "semantic_analysis/interface_analyzer.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/library_analysis_output.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/specialization/generic_specializer.h"
#include "semantic_analysis/type_analysis/type_resolver.h"
#include "semantic_analysis/type_registry.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
using sun::ast::ClassDefinitionAST;
using sun::ast::ExprAST;
using sun::ast::FunctionAST;
using sun::ast::LambdaAST;
using sun::ast::PrototypeAST;

/**
 * Alias for use in this header and semantic analyzer implementations
 */
using QualifiedName = sun::semantic_analysis::QualifiedName;

/** Coordinate whole-program analysis and on-demand semantic checks. */
class SemanticAnalyzer {
  AnalysisContext state_;
  /** Own construction independently of the checking helpers. */
  std::unique_ptr<program::SemanticUnitBuilder> builder_ =
      std::make_unique<program::SemanticUnitBuilder>(state_);
  // Recursively checks statements and manages function scopes.
  BodyAnalyzer bodyAnalyzer_{state_, *this};
  // Builds and caches every specialization the program asks for.
  GenericSpecializer &genericSpecializer_ = state_.specializer();
  // Resolve written types and scoped substitutions, requesting specializations
  // as needed.
  type_analysis::TypeResolver typeResolver_{state_, genericSpecializer_, *this};
  // Checks enum definitions, variant construction, and match patterns.
  EnumAnalyzer enumAnalyzer_{state_, *this, genericSpecializer_, typeResolver_};
  // Resolves interface contracts and checks their implementations.
  InterfaceAnalyzer interfaceAnalyzer_{state_, *this, genericSpecializer_,
                                       typeResolver_};
  DeclarationAnalyzer declarationAnalyzer_{state_, *this};
  ClassAnalyzer classAnalyzer_{state_, *this};
  ExpressionAnalyzer expressionAnalyzer_{state_, *this};
  // Resolves and checks every form of call.
  CallAnalyzer callAnalyzer_{state_, *this, genericSpecializer_, typeResolver_};
  /** Source retained through module checking and program publication. */
  ast::BlockExprAST *preparedProgram_ = nullptr;
  /** Artifact identity retained with the prepared source, never recomputed. */
  std::string preparedArtifactHash_;
  /** Source tasks completed by this serial analyzer's shared builder. */
  std::set<DeclarationId> analyzedSourceModules_;

 public:
  /** Create private checking state with fresh or caller-retained session
   * storage. Passing no storage starts a new program whose interface is
   * constructed by prepareProgramInterface().
   */
  explicit SemanticAnalyzer(
      std::shared_ptr<sun::semantic_analysis::ProgramInterface>
          programInterface = nullptr)
      : state_(programInterface ? std::move(programInterface)
                                : std::make_shared<ProgramInterface>()) {}

  /** Discard queued work if a prepared program is abandoned before checking. */
  ~SemanticAnalyzer();

  /** Reports the active operation; OutsideProgramAnalysis also covers direct
   * helper invocations.
   */
  SemanticAnalysisPhase phase() const { return state_.phase_; }

  /** Evaluate a declaration's required constant, preparing only needed bodies.
   * @param global Checked global whose value determines a declaration's type.
   * @return Cached constant or startup decision; callers enforce constant
   * rules.
   */
  const constants::GlobalInitRecord &evaluateDeclarationConstant(
      const ast::VariableCreationAST &global);

  /** Whether ordinary traversal must skip a body completed as a prerequisite.
   * @param function Source function encountered by body traversal.
   * @return Whether its checked semantic body is already constructed.
   */
  bool hasPrerequisiteBody(const ast::FunctionAST &function) const {
    return state_.prerequisiteBodies_.contains(&function);
  }

  /** Rejects callable body entry during preparation or publication.
   * For example, a specialization cannot drain bodies while collecting
   * signatures. Direct helper use outside program analysis remains supported,
   * except during declaration collection. Throws a compiler error before
   * entering body scopes.
   * @param expression Function or lambda supplying the diagnostic location.
   */
  void requireBodyAnalysisAllowed(const sun::ast::ExprAST &expression) const;
  /** Keep pass and helper references tied to this session. */
  SemanticAnalyzer(const SemanticAnalyzer &) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  SemanticAnalyzer &operator=(const SemanticAnalyzer &) = delete;

  /** Scopes, symbol tables and the type registry of this analysis run. */
  AnalysisContext &state() { return state_; }

  /** Inspect retained scopes and session facts without changing analysis state.
   */
  const AnalysisContext &state() const { return state_; }

  /** Construct the complete initial interface without checking ordinary bodies.
   * For example, an array dimension can require a constant function's body;
   * that body's facts and operations remain in this analyzer for later reuse.
   * Initial registration is closed before the read-only handle is returned.
   * @param block Source and imported syntax, retained through subsequent
   * stages.
   * @param artifactHash Identity assigned to this compilation's declarations.
   * @param partial Optional destination for completed records after an error.
   * @param groupModuleInitializers Whether startup follows the input file list.
   * @return Shared ownership of the prepared interface through a const handle.
   */
  std::shared_ptr<const ProgramInterface> prepareProgramInterface(
      ast::BlockExprAST &block, const std::string &artifactHash,
      std::unique_ptr<const program::SemanticSnapshot> *partial = nullptr,
      bool groupModuleInitializers = false);

  /** Check exactly one logical module, including its reopened source fragments.
   * Nested modules require their own calls. Generated bodies owned by other
   * modules remain queued for their module task or final program completion.
   * @param programInterface Prepared interface returned by this analyzer.
   * @param module Source module local ID, including getGlobalModuleId().
   * @param partial Optional destination for completed records after an error.
   */
  void analyzeModule(
      const ProgramInterface &programInterface, DeclarationId module,
      std::unique_ptr<const program::SemanticSnapshot> *partial = nullptr);

  /** Complete generated work and publish after all source modules are checked.
   * For example, a later caller can request a specialization owned by an
   * already checked module. Finalization drains it before validating global
   * initialization and the completed semantic graph.
   * @param programInterface Prepared interface returned by this analyzer.
   * @param partial Optional destination for completed records after an error.
   * @return Validated whole-program output owned independently of this
   * analyzer.
   */
  std::unique_ptr<const program::SemanticUnit> finishProgram(
      const ProgramInterface &programInterface,
      std::unique_ptr<const program::SemanticSnapshot> *partial = nullptr);

  /** Prepare, check every source module, and publish in one call.
   * For example, a scalar function produces owned declarations and operations.
   * Uses the same preparation, module analysis, and completion entry points.
   * @param block Prepared syntax analyzed by the existing handlers.
   * @param artifactHash Identity assigned to this compilation's declarations.
   * @param partial Optional destination for completed records after an error.
   * @return Validated semantic output with no references to syntax or analysis.
   */
  std::unique_ptr<const program::SemanticUnit> analyzeProgram(
      sun::ast::BlockExprAST &block, const std::string &artifactHash,
      std::unique_ptr<const program::SemanticSnapshot> *partial = nullptr);
  /** Finish an analyzed library and retain syntax bindings in its definition
   * scopes. For example, an exported template keeps exact imported module
   * identities.
   * @param programInterface Prepared interface returned by this analyzer.
   * @param partial Optional destination for completed records after an error.
   * @return Independent semantic records and owned export metadata.
   */
  LibraryAnalysisOutput finishLibrary(
      const ProgramInterface &programInterface,
      std::unique_ptr<const program::SemanticSnapshot> *partial = nullptr);
  /** Check a source template without publishing abstract operations.
   * Imported templates are not rechecked during Moon-library importing;
   * concrete specializations still undergo body analysis when requested.
   */
  void analyzeTemplateBody(ast::FunctionAST &function);

  /** Construct owned semantic output from facts selected by analysis. */
  program::SemanticUnitBuilder &builder() { return *builder_; }

  /** Assign identities to generated syntax before resolving it.
   * A generated function also records the current lexical scope as its
   * defining scope. Nested declarations register when their scopes are entered.
   */
  void prepareGenerated(const ExprAST &expression, DeclarationId owner = {},
                        const ExprAST *origin = nullptr);
  /** Prepare generated method identities and names in their enclosing scope. */
  void prepareGenerated(ExprAST &expression,
                        const std::vector<std::string> &scope,
                        DeclarationId owner = {},
                        const ExprAST *origin = nullptr);

  /** Recursive statement and function-body checking. */
  BodyAnalyzer &bodies() { return bodyAnalyzer_; }

  /** Monomorphization: the specializations this run has built. */
  GenericSpecializer &generics() { return genericSpecializer_; }

  /** Type-annotation resolution and scoped substitutions. */
  type_analysis::TypeResolver &typeResolver() { return typeResolver_; }

  /** Enum definitions, variant construction, and match patterns. */
  EnumAnalyzer &enums() { return enumAnalyzer_; }

  /** Interface contracts, default methods, and class conformance. */
  InterfaceAnalyzer &interfaces() { return interfaceAnalyzer_; }

  /** Declaration checks, signatures, and global initializer dependencies. */
  DeclarationAnalyzer &declarations() { return declarationAnalyzer_; }

  /** Class definitions, partial classes, and packed layout restrictions. */
  ClassAnalyzer &classes() { return classAnalyzer_; }

  /** Expression checking, result types, conversions, and value access. */
  ExpressionAnalyzer &expressions() { return expressionAnalyzer_; }

  /** Call resolution and checking. */
  CallAnalyzer &calls() { return callAnalyzer_; }

  /** The global scope, for debugging and visualization. */
  const LexicalScope &getRootScope() const { return state_.rootScope(); }

  /**
   * Check an expression after declaration passes have run. Resolve its type
   * and record what codegen
   * needs. expectedType is an optional hint from the context, such as the
   * declared type of the variable being assigned.
   */
  void analyzeExpr(sun::ast::ExprAST &expr,
                   sun::types::TypePtr expectedType = nullptr);

 private:
  /** Require a live preparation owned by this analyzer before consuming it. */
  void requirePreparedProgram(const ProgramInterface &programInterface) const;
  /** Release queued work and construction storage after success or failure. */
  void resetProgramConstruction();
  /** Check one evaluator-requested source body in its definition scope.
   * @param function Non-generic source callable selected by constant
   * evaluation.
   */
  void analyzePrerequisiteBody(const ast::FunctionAST &function);
  /** Dispatches and times one frontend phase, restoring the phase on exit.
   * For example, CollectDeclarations resolves signatures using registered
   * types.
   * @param phase Operation to execute; OutsideProgramAnalysis is not
   * executable.
   * @param block Prepared source and imported declaration syntax.
   * @param artifactHash Identity assigned to this compilation's declarations.
   * @return Published semantic output for PublishProgram; null for other
   * phases.
   */
  std::unique_ptr<const program::SemanticUnit> runPhase(
      SemanticAnalysisPhase phase, sun::ast::BlockExprAST &block,
      const std::string &artifactHash);
  /** Check Moon library ABI assertions after bodies and global initialization.
   * For example, validate a library's target layout before publishing output.
   * @param block Registered source and imported module tree.
   * @param inImportedLibrary Whether this subtree belongs to an imported Moon
   * library.
   */
  void checkLibraryAssertions(const ast::BlockExprAST &block,
                              bool inImportedLibrary = false);
  /** Register and check already loaded Moon libraries before source
   * declarations. */
  void importMoonLibraries(sun::ast::BlockExprAST &block);
  /** Assign identities and names and register globals, types, and templates. */
  void registerDeclarations(sun::ast::BlockExprAST &block,
                            const std::string &artifactHash);
  /** Bind using statements in registered module scopes before resolving class
   * targets.
   * @param block Registered source or imported module declarations.
   */
  void bindUsingStatements(sun::ast::BlockExprAST &block);
  /** Merge partial-class methods after using statements are bound, before
   * contracts resolve.
   * @param block Registered source or imported module declarations.
   */
  void mergePartialClasses(sun::ast::BlockExprAST &block);
  /** Resolve fields, signatures, and conformance using registered declarations.
   */
  void collectDeclarations(sun::ast::BlockExprAST &block);
  /** Resolve the pending declaration work list through constant evaluation.
   * For example, an array contract can request a function body, evaluate its
   * dimension, and unblock another declaration. Finish only when every pending
   * declaration is ready; report dependency cycles and evaluation failures.
   */
  void evaluateConstants();
  /** Determine constant values and startup work after bodies are available. */
  void evaluateGlobalInitializers(sun::ast::BlockExprAST &block);
};
}  // namespace sun::semantic_analysis
