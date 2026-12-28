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
#include "semantic_analysis/body_analyzer.h"
#include "semantic_analysis/call_analysis/call_analyzer.h"
#include "semantic_analysis/class_analysis/class_analyzer.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_analyzer.h"
#include "semantic_analysis/enum_analyzer.h"
#include "semantic_analysis/expression_analysis/expression_analyzer.h"
#include "semantic_analysis/inference_result.h"
#include "semantic_analysis/interface_analyzer.h"
#include "semantic_analysis/library_analysis_output.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/semantic_analysis_state.h"
#include "semantic_analysis/semantic_context.h"
#include "semantic_analysis/semantic_scope.h"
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

/** Identifies the active frontend operation and restricts body analysis.
 * For example, CollectDeclarations must not enter callable bodies.
 * These phases do not imply immutable contract publication.
 */
enum class SemanticAnalysisPhase {
  OutsideProgramAnalysis,
  ImportMoonLibraries,
  RegisterDeclarations,
  BindUsingStatements,
  MergePartialClasses,
  CollectDeclarations,
  EvaluateConstants,
  AnalyzeBodies,
  EvaluateGlobalInitializers,
  CheckLibraryAssertions,
  PublishProgram
};

/** Coordinate whole-program analysis and on-demand semantic checks. */
class SemanticAnalyzer {
  SemanticContext ctx_;
  SemanticAnalysisPhase phase_ = SemanticAnalysisPhase::OutsideProgramAnalysis;
  /** Functions completed as prerequisites, skipped by ordinary body traversal.
   */
  std::set<const ast::FunctionAST *> prerequisiteBodies_;
  /** Active prerequisite bodies, used to reject value/layout dependency cycles.
   */
  std::set<const ast::FunctionAST *> prerequisiteBodiesInProgress_;
  /** Own construction independently of the checking helpers. */
  std::unique_ptr<program::SemanticUnitBuilder> builder_ =
      std::make_unique<program::SemanticUnitBuilder>(ctx_);
  // Recursively checks statements and manages function scopes.
  BodyAnalyzer bodyAnalyzer_{ctx_, *this};
  // Builds and caches every specialization the program asks for.
  GenericSpecializer &genericSpecializer_ = ctx_.state().specializer;
  // Resolve written types and scoped substitutions, requesting specializations
  // as needed.
  type_analysis::TypeResolver typeResolver_{ctx_, genericSpecializer_, *this};
  // Checks enum definitions, variant construction, and match patterns.
  EnumAnalyzer enumAnalyzer_{ctx_, *this, genericSpecializer_, typeResolver_};
  // Resolves interface contracts and checks their implementations.
  InterfaceAnalyzer interfaceAnalyzer_{ctx_, *this, genericSpecializer_,
                                       typeResolver_};
  DeclarationAnalyzer declarationAnalyzer_{ctx_, *this};
  ClassAnalyzer classAnalyzer_{ctx_, *this};
  ExpressionAnalyzer expressionAnalyzer_{ctx_, *this};
  // Resolves and checks every form of call.
  CallAnalyzer callAnalyzer_{ctx_, *this, genericSpecializer_, typeResolver_};

 public:
  /** Create the shared context and checking helpers for a program. */
  explicit SemanticAnalyzer(
      std::shared_ptr<sun::semantic_analysis::SemanticAnalysisState> state)
      : ctx_(std::move(state)) {}

  /** Reports the active operation; OutsideProgramAnalysis also covers direct
   * helper invocations.
   */
  SemanticAnalysisPhase phase() const { return phase_; }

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
    return prerequisiteBodies_.contains(&function);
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
  SemanticContext &context() { return ctx_; }

  /** Inspect retained scopes and session facts without changing analysis state.
   */
  const SemanticContext &context() const { return ctx_; }

  /** Analyze prepared syntax and publish its owned semantic unit.
   * For example, a scalar function produces owned declarations and operations.
   * Frontend facts remain private to the analysis session.
   * @param block Prepared syntax analyzed by the existing handlers.
   * @param artifactHash Identity assigned to this compilation's declarations.
   * @param partial Optional destination for completed records after an error.
   * @return Validated semantic output with no references to syntax or analysis.
   */
  std::unique_ptr<const program::SemanticUnit> analyzeProgram(
      sun::ast::BlockExprAST &block, const std::string &artifactHash,
      std::unique_ptr<const program::SemanticSnapshot> *partial = nullptr);
  /** Analyze a library and finish retained syntax bindings in its definition
   * scopes. For example, an exported template keeps exact imported module
   * identities.
   * @param block Prepared source and imported declaration syntax.
   * @param artifactHash Identity of the library being compiled.
   * @return Independent semantic records and owned export metadata.
   */
  LibraryAnalysisOutput analyzeLibrary(sun::ast::BlockExprAST &block,
                                       const std::string &artifactHash);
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
  const SemanticScope &getRootScope() const { return ctx_.rootScope(); }

  /**
   * Check an expression after declaration passes have run. Resolve its type
   * and record what codegen
   * needs. expectedType is an optional hint from the context, such as the
   * declared type of the variable being assigned.
   */
  void analyzeExpr(sun::ast::ExprAST &expr,
                   sun::types::TypePtr expectedType = nullptr);

 private:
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
  /** Check specializations requested by signatures, then bodies and their
   * requests. */
  void analyzeBodies(sun::ast::BlockExprAST &block);
  /** Determine constant values and startup work after bodies are available. */
  void evaluateGlobalInitializers(sun::ast::BlockExprAST &block);
};
}  // namespace sun::semantic_analysis
