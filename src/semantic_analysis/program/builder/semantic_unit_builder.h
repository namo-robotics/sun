/** @file Mutable semantic construction and validated publication. */
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "semantic_analysis/analysis_outcome.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/program/builder/source_construction_state.h"

/** Supplies checked facts and source scopes without invoking analysis. */
namespace sun::semantic_analysis {
class ProgramAnalysisResult;
class ModuleAnalysisResult;
}

#include "semantic_analysis/program/builder/call_inputs.h"
#include "semantic_analysis/program/builder/expression_inputs.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/semantic_unit.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A constructed unit, or a compiler diagnostic with an optional editor
 * snapshot. */
using ConstructionOutcome =
    AnalysisOutcome<std::unique_ptr<const SemanticUnit>, SemanticSnapshot>;

/** Builds value-owned records, then transfers them to a read-only program.
 * For example, reserve a function and its nominal type before completing
 * either. Source operations borrow checked frontend facts and copy them into
 * owned records; published programs retain no mutable frontend objects.
 */
class SemanticUnitBuilder {
  /** Source syntax used only while constructing checked operations. */
  using ExprAST = sun::ast::ExprAST;
  /** A dependent record: declaration/type discriminator and zero-based index.
   */
  using PersistentIdTarget = std::pair<bool, size_t>;
  /** Borrow checked results; their retained source must outlive this builder.
   */
  const ProgramAnalysisResult *analysisResult_ = nullptr;
  /** Definition owner for module output; absent for whole-program output. */
  std::optional<DeclarationId> module_;
  /** Own traversal mappings and pending construction lifecycles. */
  SourceConstructionState construction_;
  /** Representation facts needed while nominal declarations are incomplete. */
  std::map<size_t, TypeId> enumRepresentations_;
  /** Source signedness retained for logical results used in numeric contexts.
   */
  std::map<size_t, bool> logicalSignedness_;
  std::unique_ptr<DeclarationRegistry> ownedRegistry_;
  DeclarationRegistry *registry_;
  std::set<DeclarationId> resolvedDeclarations_;
  /** Type identities already propagated to declaration specializations. */
  std::set<size_t> resolvedTypes_;
  std::unique_ptr<SemanticUnit> program_;
  std::vector<RecordState> nodes_;
  /** Specializations for reservations that do not yet have concrete records. */
  std::vector<std::optional<Specialization>> pendingSpecializations_;
  std::vector<std::vector<PersistentIdTarget>> typeIdDependents_,
      declarationIdDependents_;

 public:
  /** Construct legacy whole-program output from a completed analysis outcome.
   * For example, a failed body check produces an editor snapshot while keeping
   * its original diagnostic. This adapter does not invoke analysis or schedule
   * module work; the module pipeline retains its separate construction
   * boundary.
   * @param analysis Owned checked results or incomplete results and a
   * diagnostic.
   * @return Independent unit, or a diagnostic with a best-effort snapshot.
   */
  static ConstructionOutcome constructProgram(
      AnalysisOutcome<std::unique_ptr<const ProgramAnalysisResult>> analysis);

  /** Construct a semantic unit from completed, read-only analysis results.
   * @param checked Complete analysis output whose retained syntax outlives this
   * call.
   * @return Independent unit containing operations and prepared record copies.
   */
  static std::unique_ptr<const SemanticUnit> build(
      const ProgramAnalysisResult &checked);
  /** Construct one source module from independently retained decisions.
   * For example, reopened fragments share a unit while nested modules have
   * separate units. Generated functions follow their declaration's module.
   * @param checked Module result whose borrowed source syntax remains alive.
   * @return Independent unit containing only this module's definitions.
   */
  static std::unique_ptr<const SemanticUnit> buildModule(
      const ModuleAnalysisResult &checked);
  /** Construct editor output from the decisions completed before an analysis
   * error. */
  static std::unique_ptr<const SemanticSnapshot> buildSnapshot(
      const ProgramAnalysisResult &checked);
  /** Copy a prepared module, class, or template contract into output.
   * Module records do not traverse their children. Other declarations use
   * their specific builder methods.
   * @param expression Syntax whose contract has already been resolved.
   */
  void beginDeclarationConstruction(const ExprAST &expression);
  /** Read retained analysis results and allocate private output registries.
   * @param checked Checked source and contracts retained through construction.
   */
  explicit SemanticUnitBuilder(const ProgramAnalysisResult &checked);
  /** Retain an imported root for demand-driven contract construction.
   * @param id Already registered library module identity.
   */
  void addImportedRoot(DeclarationId id);
  /** Complete pending declarations and publish the checked source program.
   * For example, templates retain their resolved declaration environment.
   * @return Validated program owning its records and source mappings.
   */
  std::unique_ptr<const SemanticUnit> finishProgramConstruction();
  /** Preserve completed source mappings after an interrupted analysis.
   * @return Owned partial program and completion states for editor queries.
   */
  std::unique_ptr<const SemanticSnapshot> takeConstructionSnapshot();
  /** Attach resolved interface contracts after a class's conformance is
   * checked. For example, completing Item implements Named retains Named's
   * contract.
   * @param id Class whose frontend conformance and method targets are resolved.
   */
  void completeClassContracts(DeclarationId id);
  /** Select a function contract already published by declaration analysis.
   * For example, selecting identity retains its parameter storage types.
   * Missing contracts are errors; this operation never prepares a signature.
   * @param declaration Prepared function declaration local ID.
   */
  void selectFunctionDeclaration(DeclarationId declaration);
  /** Resolve lambda construction inputs before its body analyzer runs.
   * @param declaration Reserved lambda identity with prepared construction
   * inputs.
   * @param type Selected lambda value type.
   * @return Explicit builder state retained until body analysis completes.
   */
  program::LambdaConstruction beginLambdaConstruction(DeclarationId declaration,
                                                      sun::types::TypePtr type);
  /** Finish the builder lifecycle and associate its closure with source syntax.
   */
  void finishLambdaConstruction(const ast::LambdaAST &lambda,
                                const program::LambdaConstruction &pending);
  /** Publish a selected method value with its borrowed receiver and callable
   * type. */
  void constructBoundMethod(const ast::MemberAccessAST &member,
                            const sun::types::ClassMethod &method,
                            sun::types::TypePtr type);
  /** Select the concrete instance for source mappings before checking its body.
   */
  void beginFunctionConstruction(const ast::FunctionAST &function);
  /** Record a generic call after specialization and argument checks finish. */
  void constructValue(const ast::GenericCallAST &call, DeclarationId target);
  // These construction hooks do nothing when semantic output is disabled.
  /** Reserve a loop target before analyzing its body and exits. */
  void beginLoopConstruction();
  /** Complete a structured loop using its analyzed components.
   * For example, a for loop wraps its initializer around the loop operation.
   * @param expression Source loop expression.
   * @param condition Checked condition, absent for an unconditional loop.
   * @param body Completed loop body.
   * @param step Checked for-loop increment, absent for while loops.
   * @param initializer Checked for-loop initializer, when present.
   */
  void finishLoopConstruction(const ExprAST &expression,
                              const ExprAST *condition, const ExprAST &body,
                              const ExprAST *step = nullptr,
                              const ExprAST *initializer = nullptr);
  /** Bind a checked break or continue to its enclosing semantic loop.
   * @param expression Source loop exit.
   * @param isContinue Whether this exit repeats rather than leaves the loop.
   */
  void constructLoopExit(const ExprAST &expression, bool isContinue);
  /** Record the completed statements of a lexical block.
   * For example, a conditional arm retains its ordered operations.
   * @param block Block whose statements have finished analysis.
   */
  void constructBlock(const ast::BlockExprAST &block);
  /** Record an array literal after its element type and extent are selected.
   * For example, [[1, 2]] retains its outer and inner construction operations.
   * @param array Analyzed literal supplying ordered element expressions.
   * @param type Array type selected by the existing inference rules.
   */
  void constructValue(const ast::ArrayLiteralAST &array,
                      sun::types::TypePtr type);
  /** Record an element's storage projection after indexing has been checked.
   * For example, values[i, j] projects one dimension at a time.
   * @param index Checked target and ordered index expressions.
   * @param type Element type selected by the existing index analysis.
   */
  void constructIndex(const ast::IndexAST &index, sun::types::TypePtr type);
  /** Publish constructor field-write decisions directly from initialization
   * analysis. */
  void constructFieldInitialization(const ast::MemberAssignmentAST &assignment,
                                    bool startsLife);
  /** Retain the selected class getter and its already analyzed index operands.
   */
  void constructClassIndex(const ast::IndexAST &index,
                           const sun::types::ClassMethod &getter,
                           sun::types::TypePtr resultType);
  /** Store into an already selected indexed place.
   * For example, values[i] = 2 converts the value to the selected element type.
   * @param assignment Checked indexed destination and replacement expression.
   */
  void constructIndexedAssignment(const ast::IndexedAssignmentAST &assignment,
                                  DeclarationId setter = {});
  /** Record a checked array rank or dimension query using the selected receiver
   * type. */
  void constructArrayQuery(const ast::CallExprAST &call,
                           const ast::MemberAccessAST &member,
                           sun::types::TypePtr arrayType);
  /** Record ordered scalar match tests and their selected result type.
   * @param match Match whose patterns and arm bodies have been checked.
   * @param resultType Result selected by the existing match analysis.
   */
  void constructMatch(const ast::MatchExprAST &match,
                      sun::types::TypePtr resultType);
  /** Retain a checked unsafe boundary around its completed statement body. */
  void constructUnsafe(const ast::UnsafeBlockAST &block);
  /** Record a resolved conditional without repeating condition or type checks.
   * For example, a ternary retains its selected common type and arm
   * conversions.
   * @param expression Source conditional.
   * @param condition Checked condition expression.
   * @param thenArm Checked first arm.
   * @param elseArm Checked alternative, absent for an if without else.
   * @param resultType Common value type, absent for statement conditionals.
   */
  void constructBranch(const ExprAST &expression, const ExprAST &condition,
                       const ExprAST &thenArm, const ExprAST *elseArm,
                       sun::types::TypePtr resultType = nullptr);
  /** Record a checked boolean literal as exact semantic bits.
   * For example, true becomes a one-bit constant.
   * @param literal Parsed boolean literal supplying its value and source.
   */
  void constructValue(const ast::BoolLiteralAST &literal);
  /** Publish literal bytes without discarding embedded zeroes. */
  void constructValue(const ast::StringLiteralAST &literal);
  /** Publish a null pointer without assuming a target address width. */
  void constructValue(const ast::NullLiteralAST &literal);
  /** Record a character or byte literal with its fixed language type.
   * For example, 'a' stores a Unicode scalar and b'a' stores a byte.
   * @param literal Parsed literal supplying its value and source.
   */
  void constructValue(const ast::CharLiteralAST &literal);
  /** Record an existing evaluator's selected global initialization decision.
   * For example, an image constant needs no startup operation.
   * @param variable Global whose initializer was already constructed.
   * @param decision Exact value or runtime-initialization reason from
   * evaluation.
   */
  void constructGlobalInitialization(
      const ast::VariableCreationAST &variable,
      const constants::GlobalInitRecord &decision);
  /** Retain the literal type selected by initial inference or later coercion.
   * For example, overload resolution replaces a pending i32 literal with i8.
   * @param literal Parsed numeric literal supplying its value and source.
   * @param resolvedType Type selected by the existing literal rules.
   */
  void constructLiteral(const ast::NumberExprAST &literal,
                        sun::types::TypePtr resolvedType);
  /** Publish a resolved enum variant as exact bits in its nominal type.
   * @param expression Source expression selecting the variant.
   * @param type Resolved enum description from the existing member resolver.
   * @param bits Selected variant's integer representation.
   */
  void constructEnumValue(const ast::ExprAST &expression,
                          sun::types::TypePtr type, uint64_t bits);
  /** Complete enum metadata after the existing declaration handler resolves
   * payload types. */
  void constructEnumDefinition(sun::types::TypePtr type);
  /** Publish a resolved interface and its concrete method contracts directly
   * from analysis. */
  void constructInterfaceDefinition(
      sun::types::TypePtr type,
      const sun::ast::InterfaceDefinitionAST &definition);
  /** Publish the iteration binding and reserve its loop target before analyzing
   * the body. */
  void beginIterationConstruction(const sun::ast::ForInExprAST &loop,
                                  sun::types::TypePtr bindingType);
  /** Publish selected iterator calls and payload control flow after analyzing
   * the body. */
  void finishIterationConstruction(const sun::ast::ForInExprAST &loop,
                                   const sun::types::ClassMethod *factory,
                                   const sun::types::ClassMethod &next);
  /** Complete class and field records after the existing class handler resolves
   * their types. */
  void constructClassDefinition(
      sun::types::TypePtr type,
      const sun::ast::ClassDefinitionAST *definition = nullptr);
  /** Publish a field projection selected by existing member resolution. */
  void constructField(const sun::ast::ExprAST &expression,
                      const sun::ast::ExprAST &object,
                      const sun::types::ClassField &field);
  /** Publish a checked write to a selected class field. */
  void constructFieldStore(const sun::ast::MemberAssignmentAST &assignment,
                           const sun::types::ClassField &field);
  /** Publish a field literal with selected fields in source evaluation order.
   */
  void constructStructLiteral(
      const sun::ast::StructLiteralAST &literal, sun::types::TypePtr type,
      const std::vector<const sun::types::ClassField *> &fields);
  /** Publish an explicit type instantiation and its optional alias declaration.
   */
  void constructTypeDeclaration(const ast::DeclareTypeAST &declaration,
                                sun::types::TypePtr type);
  /** Publish default construction for a class without a user constructor. */
  void constructClass(const sun::ast::ExprAST &call,
                      const std::vector<const sun::ast::ExprAST *> &arguments,
                      sun::types::TypePtr type, DeclarationId constructor = {});
  /** Publish a selected payload variant with explicit argument conversions. */
  void constructEnum(const ast::CallExprAST &call, sun::types::TypePtr type,
                     const sun::types::EnumVariant &variant);
  /** Publish variant identity and local payload bindings before checking its
   * arm body. */
  void constructEnumPattern(const ast::MatchArm &arm, sun::types::TypePtr type,
                            const sun::types::EnumVariant &variant);
  /** Publish a typed borrow and its selected payload variants before its body.
   */
  void constructTypedPattern(const ast::MatchArm &arm,
                             sun::types::TypePtr discriminant,
                             sun::types::TypePtr bindingType);
  /** Record a variable read using the binding selected by its handler.
   * For example, a parameter read becomes a load from its declared storage.
   * @param expression Source reference.
   * @param target Resolved declaration identity.
   */
  void constructRead(const ExprAST &expression, DeclarationId target);
  /** Record a numeric operation with its resolved result and signedness.
   * For example, signed division retains the left operand's signedness.
   * @param binary Checked binary expression supplying operands and location.
   * @param resultType Type selected by the expression analyzer.
   * @param unsignedOperation Whether the selected operation is unsigned.
   */
  void constructValue(const ast::BinaryExprAST &binary,
                      sun::types::TypePtr resultType, bool unsignedOperation);
  /** Record a checked unary operation over its semantic operand.
   * For example, negation subtracts the operand from zero.
   * @param unary Checked unary expression.
   */
  void constructValue(const ast::UnaryExprAST &unary);
  /** Record an explicit conversion selected by intrinsic analysis.
   * For example, `_convert<i8>(value)` selects truncation before codegen.
   * @param call Checked conversion call.
   * @param resultType Resolved destination type.
   */
  void constructValue(const ast::GenericCallAST &call,
                      sun::types::TypePtr resultType);
  /** Publish a static pointer accessor after existing method resolution.
   * @param call Source call selecting length() or raw().
   * @param member Source receiver to consume once.
   * @param resultType Type selected by the existing builtin resolver.
   */
  void constructStaticPointerQuery(const ast::CallExprAST &call,
                                   const ast::MemberAccessAST &member,
                                   sun::types::TypePtr resultType);
  /** Publish an address extraction or an unsafe raw pointer to reference
   * conversion.
   * @param call Checked intrinsic and its single operand.
   * @param resultType Pointer or reference type selected by existing analysis.
   */
  void constructRawReference(const ast::GenericCallAST &call,
                             sun::types::TypePtr resultType);
  /** Publish a resolved raw memory access within its existing unsafe scope.
   * @param call Source call with pointer, index and optional value operands.
   * @param resultType Loaded type or void for a store.
   * @param elementType Resolved element type for address arithmetic.
   */
  void constructRawMemory(const ast::GenericCallAST &call,
                          sun::types::TypePtr resultType,
                          sun::types::TypePtr elementType);
  /** Retain a resolved size or alignment query for target-specific lowering.
   * @param call Source call supplying its location and selected intrinsic name.
   * @param resultType Integer type returned by the intrinsic.
   * @param queriedType Resolved storage type selected by existing type
   * analysis.
   */
  void constructTypeQuery(const ast::GenericCallAST &call,
                          sun::types::TypePtr resultType,
                          sun::types::TypePtr queriedType);
  /** Publish the existing type predicate's result while retaining its checked
   * operand.
   * @param call Checked type-test call whose operand is not executed.
   * @param matches Result selected by trait and concrete type analysis.
   */
  void constructTypeTest(const ast::GenericCallAST &call, bool matches);
  /** Publish initialization or destruction of resource-free raw storage.
   * For example, _init<i32>(address) stores the zero representation.
   * @param call Checked intrinsic call supplying pointer and optional value.
   * @param storageType Resolved storage type selected by existing analysis.
   * @param constructor Selected class initializer, when initialization calls
   * one.
   */
  void constructScalarLifetime(const ast::GenericCallAST &call,
                               sun::types::TypePtr storageType,
                               DeclarationId constructor = {});
  /** Publish allocation using a target-dependent storage alignment.
   * For example, allocating for i64 retains its target alignment query.
   * @param call Checked allocation call supplying its byte count.
   * @param resultType Selected raw byte pointer result.
   * @param storageType Resolved type whose alignment is required.
   */
  void constructAlignedAllocation(const ast::GenericCallAST &call,
                                  sun::types::TypePtr resultType,
                                  sun::types::TypePtr storageType);
  /** Publish runtime ownership operations with selected types and operands. */
  void constructRuntimeOperation(const ast::GenericCallAST &call,
                                 sun::types::TypePtr resultType,
                                 sun::types::TypePtr selectedType);
  /** Publish a selected builtin and explicit argument conversions.
   * For example, a byte swap retains its unsigned operand width.
   * @param call Checked call supplying arguments and source location.
   * @param signature Callable signature selected by existing resolution.
   */
  void constructIntrinsic(const ast::ExprAST &call,
                          sun::types::TypePtr signature);
  /** Publish the signed division overflow predicate with ordered operands.
   * For example, the signed minimum divided by minus one reports true.
   * @param call Checked intrinsic call supplying both operands.
   * @param operandType Common integer type selected by numeric analysis.
   */
  void constructDivisionOverflow(const ast::CallExprAST &call,
                                 sun::types::TypePtr operandType);
  /** Record a direct call after the existing overload resolver selects it.
   * For example, `f(1i64)` retains the selected overload's identity.
   * @param call Checked call supplying ordered arguments and location.
   * @param target Selected function declaration.
   */
  void constructValue(const ast::CallExprAST &call, DeclarationId target,
                      sun::types::TypePtr resultType = {});
  /** Record an indirect call after the existing resolver selects its signature.
   */
  void constructIndirectCall(const ast::CallExprAST &call,
                             sun::types::TypePtr signature);
  /** Record local storage and its checked initializer.
   * For example, a typed local retains its selected integer conversion.
   * @param variable Checked variable declaration.
   */
  void constructVariable(const ast::VariableCreationAST &variable);
  /** Publish a local reference binding to already resolved storage.
   * @param reference Source declaration and target expression.
   * @param type Reference type selected by the declaration analyzer.
   */
  void constructReference(const ast::ReferenceCreationAST &reference,
                          sun::types::TypePtr type);
  /** Record replacement of an already resolved variable.
   * For example, `x = y` converts the value before storing it.
   * @param assignment Checked assignment expression.
   * @param target Variable selected by statement analysis.
   */
  void constructAssignment(const ast::VariableAssignmentAST &assignment,
                           DeclarationId target);
  /** Store a checked value in the declaration selected by an assignment
   * handler. For example, a module-qualified write uses the same storage
   * operation as a local write.
   * @param assignment Source assignment expression.
   * @param value Checked value being stored.
   * @param target Resolved storage declaration.
   */
  void constructStore(const ExprAST &assignment, const ExprAST &value,
                      DeclarationId target);
  /** Record a checked compound update of resolved storage.
   * For example, `x += y` produces a load, addition and store.
   * @param compound Checked compound assignment.
   * @param target Variable selected by statement analysis.
   */
  void constructAssignment(const ast::CompoundAssignmentAST &compound,
                           DeclarationId target, DeclarationId setter = {});
  /** Publish the resolved payload type and identity of a catch binding. */
  void beginCatchConstruction(const ast::VariableCreationAST &binding,
                              sun::types::TypePtr type);
  /** Publish an explicit throw or a rethrow of the current caught record. */
  void constructThrow(const ast::ThrowAST &statement);
  /** Publish the protected body and its ordered typed or anonymous handlers. */
  void constructTry(const ast::TryCatchAST &statement);
  /** Record a return using its function's resolved result type.
   * For example, a narrow return value retains the selected extension.
   * @param returned Checked return statement.
   * @param resultType Result type from the active function scope.
   */
  void constructReturn(const ast::ReturnExprAST &returned,
                       sun::types::TypePtr resultType);
  /** Complete a function from the semantic operations produced by its body.
   * For example, a forward call's reserved declaration gains its checked body.
   * @param function Function whose existing body analyzer has finished.
   */
  void finishFunctionConstruction(const ast::FunctionAST &function);
  /** Complete variable storage and build its initialization operation.
   * For example, a global retains an initializer block while a local uses a
   * store.
   * @param id Reserved variable identity.
   * @param record Read-only variable metadata copied into owned storage.
   * @param initializer Checked value or borrow with the variable's type.
   * @param global Whether to retain a module initialization block.
   * @return Completed initialization operation for source-expression mapping.
   */
  SemanticNodeId completeVariable(DeclarationId id,
                                  const VariableDeclarationRecord &record,
                                  SemanticNodeId initializer, bool global);

  /** Assemble an aggregate from its selected fields, constructor or variant.
   * @param input Resolved aggregate type, source origin, operands, and selected
   * constructor, fields, or variant.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildConstruct(const ResolvedConstruction &input);

  /** Assemble a compiler operation from its resolved types and declarations.
   * @param input Resolved intrinsic, result type, operands, source origin, and
   * selected declarations.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildIntrinsic(const ResolvedIntrinsic &input);
  /** Assemble captures and an environment before checking a lambda body.
   * For example, a borrowed capture retains the original place and its
   * mutability.
   * @param id Reserved lambda declaration identity.
   * @param record Resolved callable metadata receiving capture descriptions.
   * @param captures Captures selected by analysis in environment order.
   * @param environment Reserved environment identity, absent without captures.
   * @return Construction state to pass to finishLambdaConstruction after body
   * analysis.
   */
  LambdaConstruction beginLambdaConstruction(
      DeclarationId id, LambdaDeclarationRecord &record,
      const std::vector<ResolvedCapture> &captures, DeclarationId environment);
  /** Complete a lambda declaration and produce its closure expression.
   * For example, a captured lambda evaluates its environment initialization
   * first.
   * @param construction State returned by beginLambdaConstruction.
   * @param record Prepared callable metadata to complete alongside the body.
   * @param body Completed body operation.
   * @return Closure value, including any required environment initialization.
   */
  SemanticNodeId finishLambdaConstruction(
      const LambdaConstruction &construction,
      const LambdaDeclarationRecord &record, SemanticNodeId body);
  /** Store a completed callable contract and its separate body root.
   * For example, finishing a lambda uses the same storage as a function.
   * @param id Reserved callable declaration local ID.
   * @param record Prepared contract to copy into declaration storage.
   * @param body Completed body root.
   */
  void finishFunctionConstruction(DeclarationId id,
                                  const CallableDeclarationRecord &record,
                                  SemanticNodeId body);
  /** Complete a reserved loop with its resolved condition, body and optional
   * step. */
  void finishLoopConstruction(SemanticNodeId id, TypeId type,
                              SourceOrigin source, SemanticNodeId condition,
                              SemanticNodeId body, SemanticNodeId step = {});

  /** Read an array's rank or the extent of a selected dimension.
   * @param type Integer result type local ID for the rank or extent.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param array Array value operation local ID.
   * @param dimension Dimension index operation local ID; absent to query the
   * rank.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildArrayQuery(TypeId type, SourceOrigin origin,
                                 SemanticNodeId array,
                                 SemanticNodeId dimension = {});

  /** Write to storage, retaining initialization and assignment-result behavior.
   * @param type Assignment result type local ID, or void for a statement.
   * @param category Value for an expression result, or Statement for a plain
   * store.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param storage Destination storage operation local ID, evaluated before the
   * value.
   * @param value Value operation local ID, already converted to the storage
   * type.
   * @param initializes Whether the store initializes storage instead of
   * replacing its value.
   * @param resultValue Optional result alias within value or its conversions;
   * not evaluated again.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildAssign(TypeId type, ValueCategory category,
                             SourceOrigin origin, SemanticNodeId storage = {},
                             SemanticNodeId value = {},
                             bool initializes = false,
                             SemanticNodeId resultValue = {});

  /** Group resolved operations in their execution order.
   * @param type Block result type local ID, or void for a statement block.
   * @param category Result category: value, storage, or statement.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param operations Child operation local IDs in execution order.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildBlock(TypeId type, ValueCategory category,
                            SourceOrigin origin,
                            std::vector<SemanticNodeId> operations = {});

  /** Select between resolved blocks using a condition evaluated once.
   * @param type Selected branch result type local ID, or void for a statement.
   * @param category Result category: value, storage, or statement.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param condition Boolean condition operation local ID, evaluated once.
   * @param thenBlock Block operation local ID selected when the condition is
   * true.
   * @param elseBlock Block operation local ID selected when false; absent
   * without an else.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildBranch(TypeId type, ValueCategory category,
                             SourceOrigin origin, SemanticNodeId condition = {},
                             SemanticNodeId thenBlock = {},
                             SemanticNodeId elseBlock = {});

  /** Build a resolved call with ordered arguments and dispatch metadata.
   * For example, a direct method call places its receiver before explicit
   * arguments; this builds the operation without executing the call.
   * @param type Called function's return type local ID, matching the signature.
   * @param category Result category; calls use Value, including void results.
   * @param origin Source syntax and specialization instance for diagnostics.
   * @param callee Selected callable declaration local ID; absent for an
   * indirect call, which supplies its callable through options.
   * @param signature Resolved callable type local ID for checking arguments and
   * the result, required for both direct and indirect calls.
   * @param arguments Converted operand local IDs in evaluation order, including
   * the receiver first for a direct method call.
   * @param interfaceSlot Optional zero-based member slot in the callee's owning
   * interface for dynamic dispatch; absent for other calls.
   * @param options Indirect callable evaluated before arguments, index-protocol
   * borrowing metadata, and fields initialized by a constructor helper.
   * @return Local ID of the call operation stored in this semantic unit.
   */
  SemanticNodeId buildCall(TypeId type, ValueCategory category,
                           SourceOrigin origin, DeclarationId callee = {},
                           TypeId signature = {},
                           std::vector<SemanticNodeId> arguments = {},
                           std::optional<size_t> interfaceSlot = {},
                           CallOptions options = {});

  /** Create a callable value with its ordered captures and environment
   * identity.
   * @param type Closure callable type local ID.
   * @param category Value category for the resulting closure.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param function Function or lambda declaration local ID invoked by the
   * closure.
   * @param captures Captured declarations, value operands, and modes in
   * environment order.
   * @param options Environment storage declaration and whether this binds a
   * method receiver.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildClosure(TypeId type, ValueCategory category,
                              SourceOrigin origin, DeclarationId function = {},
                              std::vector<Capture> captures = {},
                              ClosureOptions options = {});

  /** Compare resolved operands using the selected comparison and signedness.
   * @param type Boolean comparison result type local ID.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param operation Selected integer, floating-point, or equality predicate.
   * @param isUnsigned Whether integer ordering uses unsigned operands.
   * @param left Left operand operation local ID.
   * @param right Right operand operation local ID, with the same type as left.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildCompare(TypeId type, SourceOrigin origin,
                              ComparisonOperation operation, bool isUnsigned,
                              SemanticNodeId left, SemanticNodeId right);

  /** Store a constant spelling or an exact evaluated value with its type.
   * @param type Constant value type local ID.
   * @param category Value category for the constant.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param spelling Literal text; empty when an evaluated value is supplied.
   * @param evaluated Exact evaluated value, supplied instead of a nonempty
   * spelling.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildConstant(
      TypeId type, ValueCategory category, SourceOrigin origin,
      std::string spelling = {},
      std::optional<ConstantEvalResult> evaluated = {});

  /** Construct an aggregate using selected fields, a constructor or an enum
   * variant.
   * @param type Constructed aggregate type local ID.
   * @param category Value category for the constructed aggregate.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param constructor Selected constructor declaration local ID; absent for
   * direct construction.
   * @param arguments Converted constructor, field, or payload operation local
   * IDs in source order.
   * @param options Selected enum variant or field declarations corresponding to
   * arguments.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildConstruct(TypeId type, ValueCategory category,
                                SourceOrigin origin,
                                DeclarationId constructor = {},
                                std::vector<SemanticNodeId> arguments = {},
                                ConstructOptions options = {});

  /** Apply an explicitly selected conversion without resolving names or
   * overloads.
   * @param type Destination type local ID.
   * @param category Value category for the converted result.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param value Source value or storage operation local ID required by the
   * conversion.
   * @param conversionKind Conversion selected by analysis, such as a borrow or
   * numeric widening.
   * @param options Numeric conversion details, selected method, and pointer
   * lifetime retention.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildConvert(
      TypeId type, ValueCategory category, SourceOrigin origin,
      SemanticNodeId value = {},
      ConversionKind conversionKind = ConversionKind::PassValue,
      ConvertOptions options = {});

  /** Expose the referent storage of a resolved reference value.
   * @param type Referent storage type local ID.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param reference Reference value operation local ID whose storage is
   * exposed.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildDereference(TypeId type, SourceOrigin origin,
                                  SemanticNodeId reference);

  /** Evaluate retained operands and an effect before yielding the selected
   * result.
   * @param type Yielded result type local ID.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param bindings Operation local IDs evaluated once in order and retained
   * within this node.
   * @param operation Optional effect operation local ID, performed after the
   * bindings.
   * @param result Value operation local ID yielded afterward, reusing the
   * retained bindings.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildEvaluate(TypeId type, SourceOrigin origin,
                               std::vector<SemanticNodeId> bindings,
                               SemanticNodeId operation, SemanticNodeId result);

  /** Project a selected field from resolved object storage.
   * @param type Selected field storage type local ID.
   * @param category Storage category for the projected field.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param base Object storage operation local ID.
   * @param field Field declaration local ID belonging to the base type.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildField(TypeId type, ValueCategory category,
                            SourceOrigin origin, SemanticNodeId base = {},
                            DeclarationId field = {});

  /** Apply the selected floating-point operation to resolved operands.
   * @param type Floating-point operand and result type local ID.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param operation Selected arithmetic operation, including unary negation.
   * @param left Left operand, or sole operand for negation, as an operation
   * local ID.
   * @param right Right operand operation local ID; absent for negation.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildFloating(TypeId type, SourceOrigin origin,
                               FloatingOperation operation, SemanticNodeId left,
                               SemanticNodeId right = {});

  /** Create a value referring to a selected function.
   * @param type Selected function signature type local ID.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param function Callable declaration local ID represented by the value.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildFunctionValue(TypeId type, SourceOrigin origin,
                                    DeclarationId function);

  /** Project array storage at resolved coordinates, including runtime view
   * dimensions.
   * @param type Projected element or subarray storage type local ID.
   * @param category Storage category for the indexed result.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param base Base storage or evaluated array value operation local ID.
   * @param index First integer coordinate operation local ID.
   * @param additionalIndices Remaining coordinate operation local IDs for a
   * runtime array view.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildIndex(TypeId type, ValueCategory category,
                            SourceOrigin origin, SemanticNodeId base = {},
                            SemanticNodeId index = {},
                            std::vector<SemanticNodeId> additionalIndices = {});

  /** Apply selected integer arithmetic, bitwise, or shift operations.
   * @param type Shared operand and result type local ID.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param operation Selected arithmetic, bitwise, or shift operation.
   * @param left Left operand operation local ID.
   * @param right Right operand operation local ID.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildIntegerBinary(TypeId type, SourceOrigin origin,
                                    IntegerBinaryOperation operation,
                                    SemanticNodeId left, SemanticNodeId right);

  /** Build a compiler operation with resolved operands and declaration
   * metadata.
   * @param type Result type local ID.
   * @param category Result category: value, storage, or statement.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param operation Compiler intrinsic selected by analysis.
   * @param operands Operand operation local IDs in evaluation order.
   * @param options Optional exception binding, type argument, and success or
   * failure variants.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildIntrinsic(TypeId type, ValueCategory category,
                                SourceOrigin origin,
                                sun::intrinsics::Intrinsic operation,
                                std::vector<SemanticNodeId> operands,
                                IntrinsicOptions options = {});

  /** Retain a resolved iteration protocol and its executable body.
   * @param type Void type local ID for the iteration statement.
   * @param category Statement category for the iteration.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param iterable Iterable value operation local ID evaluated before
   * iteration.
   * @param body Block operation local ID executed for each yielded value.
   * @param binding Declaration local ID receiving each yielded value.
   * @param protocol Selected factory, next method, iterator and result types,
   * and result variants.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildIterate(TypeId type, ValueCategory category,
                              SourceOrigin origin, SemanticNodeId iterable,
                              SemanticNodeId body, DeclarationId binding,
                              IterationProtocol protocol);

  /** Read a value from resolved storage.
   * @param type Loaded value type local ID, matching the storage type.
   * @param category Value category for the loaded result.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param storage Storage operation local ID to read.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildLoad(TypeId type, ValueCategory category,
                           SourceOrigin origin, SemanticNodeId storage = {});

  /** Exit or continue the selected enclosing loop.
   * @param type Void type local ID for the control-flow operation.
   * @param category Statement category for the exit or continuation.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param loop Target loop or iteration operation local ID.
   * @param isContinue True to continue the loop; false to break out of it.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildLoopExit(TypeId type, ValueCategory category,
                               SourceOrigin origin, SemanticNodeId loop = {},
                               bool isContinue = false);

  /** Build a loop from its resolved condition, body and optional step.
   * @param type Void type local ID for the loop statement.
   * @param category Statement category for the loop.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param condition Optional boolean condition operation local ID, tested each
   * iteration.
   * @param body Block operation local ID executed on each iteration.
   * @param step Optional operation local ID executed after the body or a
   * continue.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildLoop(TypeId type, ValueCategory category,
                           SourceOrigin origin, SemanticNodeId condition = {},
                           SemanticNodeId body = {}, SemanticNodeId step = {});

  /** Select a resolved match arm using the evaluated subject.
   * @param type Selected arm result type local ID, or void for a statement.
   * @param category Result category: value, storage, or statement.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param value Subject operation local ID, evaluated once before testing
   * arms.
   * @param arms Resolved patterns, bindings, and bodies in source order.
   * @param coversAllValues Whether analysis proved the arms cover every
   * possible subject value.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildMatch(TypeId type, ValueCategory category,
                            SourceOrigin origin, SemanticNodeId value = {},
                            std::vector<MatchArm> arms = {},
                            bool coversAllValues = false);

  /** Retain a computed value in temporary addressable storage.
   * @param type Temporary storage type local ID, matching the input value type.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param value Computed value operation local ID to place in addressable
   * storage.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildMaterialize(TypeId type, SourceOrigin origin,
                                  SemanticNodeId value);

  /** Load, store or destroy an element through a resolved raw pointer.
   * @param type Loaded value type local ID, or void for a store or destruction.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param elementType Element type local ID used for pointer arithmetic and
   * access.
   * @param pointer Raw pointer operation local ID, evaluated first.
   * @param index Signed element-offset operation local ID, evaluated second.
   * @param storedValue Optional value operation local ID to store; absent for
   * loads or destruction.
   * @param destroysValue Whether to destroy the element instead of loading or
   * storing it.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildRawMemory(TypeId type, SourceOrigin origin,
                                TypeId elementType, SemanticNodeId pointer,
                                SemanticNodeId index,
                                SemanticNodeId storedValue = {},
                                bool destroysValue = false);

  /** Return an optional converted value from the active callable.
   * @param type Void type local ID for the return operation, not the returned
   * value type.
   * @param category Statement category for the return.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param value Converted return value operation local ID; absent for a void
   * return.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildReturn(TypeId type, ValueCategory category,
                             SourceOrigin origin, SemanticNodeId value = {});

  /** Read a static pointer's raw address or element count.
   * @param type Raw pointer or integer element-count result type local ID.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param pointer Static pointer value operation local ID, evaluated once.
   * @param raw True to extract the raw address; false to read the element
   * count.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildStaticPointerQuery(TypeId type, SourceOrigin origin,
                                         SemanticNodeId pointer, bool raw);

  /** Refer to storage belonging to a selected declaration.
   * @param type Declared storage type local ID.
   * @param category Storage category for the selected declaration.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param declaration Variable, parameter, or binding declaration local ID
   * owning the storage.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildStorage(TypeId type, ValueCategory category,
                              SourceOrigin origin,
                              DeclarationId declaration = {});

  /** Raise an exception value or rethrow the selected catch binding.
   * @param type Void type local ID for the throw operation.
   * @param category Statement category for the throw.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param value Exception payload operation local ID; absent for a rethrow.
   * @param rethrowBinding Catch binding declaration local ID for a rethrow;
   * otherwise absent.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildThrow(TypeId type, ValueCategory category,
                            SourceOrigin origin, SemanticNodeId value = {},
                            DeclarationId rethrowBinding = {});

  /** Associate a resolved body with its ordered exception handlers.
   * @param type Result type local ID of the try operation.
   * @param category Result category: value, storage, or statement.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param body Protected block operation local ID.
   * @param handlers Resolved catch bindings and handler bodies in matching
   * order.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildTry(TypeId type, ValueCategory category,
                          SourceOrigin origin, SemanticNodeId body = {},
                          std::vector<Handler> handlers = {});

  /** Query the size or alignment of a resolved type.
   * @param type Integer result type local ID for the size or alignment.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param queriedType Type local ID whose storage layout is queried.
   * @param alignment True to query alignment; false to query size.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildTypeQuery(TypeId type, SourceOrigin origin,
                                TypeId queriedType, bool alignment);

  /** Retain a resolved type-test result without evaluating its operand.
   * @param type Boolean result type local ID.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param operand Checked expression operation local ID; not evaluated at
   * runtime.
   * @param matches Type or trait matching result already determined by
   * analysis.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildTypeTest(TypeId type, SourceOrigin origin,
                               SemanticNodeId operand, bool matches);

  /** Retain the explicit unsafe boundary around an analyzed body.
   * @param type Body result type local ID, or void for a statement.
   * @param category Result category: value, storage, or statement.
   * @param origin Source origin for diagnostics and specialization tracking.
   * @param body Analyzed block operation local ID enclosed by the unsafe
   * boundary.
   * @return Local ID of the newly stored operation.
   */
  SemanticNodeId buildUnsafe(TypeId type, ValueCategory category,
                             SourceOrigin origin, SemanticNodeId body = {});
  /** Append one complete operation, excluding mutable aliases. */
  SemanticNodeId add(const SemanticNode &node);
  /** Store exact bits selected by analysis rather than source text for codegen.
   * For example, a negative integer retains its two's-complement bits.
   * @param type Resolved scalar type.
   * @param source Source origin of the constant.
   * @param bits Value bits, masked to the selected precision.
   * @return Completed constant operation.
   */
  SemanticNodeId constant(TypeId type, SourceOrigin source, uint64_t bits);
  /** Return the scalar or nested-array type stored in one outer array slot. */
  TypeId arraySlot(TypeId id);
  /** Preserve source signedness when widening a boolean runtime result. */
  bool booleanSign(SemanticNodeId value) const;
  /** Identify a reference result forwarded through lexical storage wrappers. */
  bool referenceResult(SemanticNodeId id) const;
  /** Choose the established floating-point comparison predicate.
   * Equality is ordered; relational comparisons include unordered operands.
   * @param operation Integer predicate corresponding to the source operator.
   * @param type Already selected common operand type.
   * @return Explicit comparison predicate for emission.
   */
  ComparisonOperation comparison(ComparisonOperation operation,
                                 TypeId type) const;
  /** Return the representation width of a resolved scalar type. */
  unsigned scalarWidth(TypeId id) const;
  /** Assemble an allowed conversion from completed operand and type records.
   * For example, widening an unsigned integer creates a zero extension.
   * @param value Resolved source operation.
   * @param target Resolved destination type.
   * @param source Source origin of the conversion.
   * @param signedReturn Whether the calling convention requires sign extension.
   * @return Original value or the completed conversion operation.
   */
  SemanticNodeId convert(SemanticNodeId value, TypeId target,
                         SourceOrigin source, bool signedReturn = false);
  /** Retain an enum's resolved integer representation, or clear it for
   * payloads. */
  void setEnumRepresentation(TypeId id, TypeId representation);
  /** Read an enum's integer representation, or an absent ID for other types. */
  TypeId enumRepresentation(TypeId id) const;
  /** Retain source signedness when a logical result is widened later. */
  void setBooleanSign(SemanticNodeId id, bool isSigned);
  /** Build named storage from its resolved declaration and type. */
  SemanticNodeId storage(DeclarationId declaration, TypeId type,
                         SourceOrigin source);
  /** Project the referent of reference storage, leaving ordinary storage
   * intact. */
  SemanticNodeId place(SemanticNodeId storage, SourceOrigin source);
  /** Retain a directed nominal borrow after import ABI checks accept both
   * revisions. For example, a compatible library update can borrow an older
   * record.
   * @param source Exact source referent type.
   * @param target Exact target referent type accepted by the selected
   * signature.
   */
  void authorizeNominalBorrow(TypeId source, TypeId target);

  /** Begin an independent semantic unit with its own declaration registry.
   */
  SemanticUnitBuilder()
      : ownedRegistry_(std::make_unique<DeclarationRegistry>()),
        registry_(ownedRegistry_.get()),
        program_(new SemanticUnit(std::make_shared<TypeRegistry>(*registry_))) {
  }

  /** Construct semantic records using the analysis session's registry.
   * For example, a variable retains the handle assigned during name lookup.
   * @param registry Declaration storage that must outlive this builder.
   */
  explicit SemanticUnitBuilder(DeclarationRegistry &registry)
      : registry_(&registry),
        program_(new SemanticUnit(std::make_shared<TypeRegistry>(registry))) {}

  /** Read the declaration registry used by this construction session. */
  const DeclarationRegistry &declarationRegistry() const { return *registry_; }

  /** Prevent duplicate builders retaining the same program identity. */
  SemanticUnitBuilder(const SemanticUnitBuilder &) = delete;
  /** Prevent duplicate builder ownership. */
  SemanticUnitBuilder &operator=(const SemanticUnitBuilder &) = delete;
  /** Register a prepared source node without taking a mutable AST pointer. */
  SyntaxId addSyntax(const sun::support::SourceLocation &source);
  /** Retain an analyzed expression's type and selected declaration for queries.
   */
  void addSourceValue(const SourceValue &value);
  /** Allocate a local node ID for an operation with structured back edges. */
  SemanticNodeId reserveNode();
  /** Allocate a local type ID before recursive members are resolved. */
  TypeId reserveType();
  /** Reuse an equal completed type; recursive nominal types use reservations.
   */
  TypeId internType(const TypeRecord &record);
  /** Return an independent copy of a completed operation for further analysis.
   */
  std::unique_ptr<SemanticNode> getNode(SemanticNodeId id) const;
  /** Return a detached source range without exposing mutable builder storage.
   */
  sun::support::SourceLocation source(SyntaxId id) const;
  /** Return a detached completed type description for further analysis. */
  TypeRecord type(TypeId id) const;
  /** Return a detached completed declaration for further analysis. */
  std::unique_ptr<DeclarationRecord> getDeclaration(DeclarationId id) const;
  /** Read the body prepared for a registered callable, or an absent local ID.
   * For example, signature collection leaves the callable without a body.
   * @param id Registered callable declaration local ID in this session.
   * @return Executable root; unknown or non-callable declarations are errors.
   */
  SemanticNodeId getCallableBody(DeclarationId id) const;
  /** Read a checked global initializer separately from its variable contract.
   * For example, an imported variable has no local initializer root.
   * @param id Variable declaration local ID belonging to this session.
   * @return Completed root, or an absent local ID when no root is available;
   * unknown or non-variable declarations are errors.
   */
  SemanticNodeId getGlobalInitializer(DeclarationId id) const;
  /** Find an instance by its local declaration ID without allocating another
   * record.
   */
  DeclarationId findSpecialization(const Specialization &key) const;
  /** Reserve or reuse an instance before resolving its recursive body. Failed
   * instances retain their identity and cannot be retried as new records. */
  DeclarationId reserveSpecialization(const Specialization &key,
                                      DeclarationId id = {});
  /** Allocate a local declaration ID before resolving mutually recursive
   * bodies. */
  DeclarationId reserveDeclaration(
      std::optional<semantic_analysis::PersistentDeclarationId> persistentId =
          {});
  /** Reserve a frontend declaration under its existing identity.
   * For example, a variable retains the ID used to resolve its references.
   * @param id Shared declaration identity allocated during analysis.
   * @param persistentId Optional artifact identity of this declaration.
   * @return The supplied identity, with storage reserved in this builder.
   */
  DeclarationId reserveDeclaration(
      DeclarationId id,
      std::optional<semantic_analysis::PersistentDeclarationId> persistentId =
          {});
  /** Bind an original or imported persistent ID to a local declaration ID.
   */
  void bindPersistentId(
      DeclarationId id,
      const semantic_analysis::PersistentDeclarationId &persistentId);
  /** Read an assigned persistent type ID using its local type ID.
   */
  semantic_analysis::PersistentTypeId persistentId(TypeId id) const;
  /** Read an assigned persistent declaration ID using its local declaration ID.
   */
  semantic_analysis::PersistentDeclarationId persistentId(
      DeclarationId id) const;
  /** Complete a node once, cloning it to exclude retained mutable aliases. */
  void complete(SemanticNodeId id, const SemanticNode &node);
  /** Refine a field store after constructor initialization analysis completes.
   * For example, a constructor's first field write must not drop old storage.
   * This changes only the initialization decision before publication.
   * @param id Completed field assignment being resolved.
   * @param startsLife Whether this write initializes previously empty storage.
   */
  void resolveFieldInitialization(SemanticNodeId id, bool startsLife);
  /** Complete a type once, copying its value-owned description. */
  void complete(TypeId id, const TypeRecord &record);
  /** Complete a declaration once, preserving existing persistent identities. */
  void defineDeclaration(DeclarationId id, const DeclarationRecord &record);
  /** Mark a reserved operation as failed; it can never be published. */
  void fail(SemanticNodeId id);
  /** Mark a reserved type as failed. */
  void fail(TypeId id);
  /** Mark a reserved declaration as failed. */
  void fail(DeclarationId id);
  /** Read a declaration's construction state for recursive analysis. */
  RecordState state(DeclarationId id) const;
  /** Read a type's construction state for recursive analysis. */
  RecordState state(TypeId id) const;
  /** Read an operation's construction state. */
  RecordState state(SemanticNodeId id) const;
  /** Reuse one logical module while retaining distinct source fragments. */
  DeclarationId module(const std::string &name, DeclarationId owner,
                       const SourceOrigin &fragment);
  /** Append a global initializer in analysis-selected execution order. */
  void addInitialization(const Initialization &initialization);
  /** Retain a target assertion as a module-level semantic root. */
  void addTargetAssertion(SemanticNodeId assertion);
  /** Validate and consume the builder; failures leave it available for
   * diagnostics. */
  std::unique_ptr<const SemanticUnit> publish();
  /** Consume interrupted construction for editor queries without publication.
   * For example, preserve locals resolved before a diagnostic. Incomplete
   * records remain inaccessible and the result cannot be compiled.
   * @return Owned completed records and their source ranges.
   */
  std::unique_ptr<const SemanticSnapshot> takeSnapshot();

 private:
  /** Construct checked output and preserve its diagnostic if snapshot recovery
   * fails.
   * @param checked Complete analysis output, borrowed through construction.
   * @return Independent unit or construction failure with available source
   * mappings.
   */
  static ConstructionOutcome constructCheckedProgram(
      const ProgramAnalysisResult &checked);
  /** Copy prepared inputs and limit definition ownership when a module is set. */
  SemanticUnitBuilder(const ProgramAnalysisResult &checked,
                      std::optional<DeclarationId> module);
  /** Whether this output owns a declaration's body or global initializer. */
  bool ownsDefinition(DeclarationId declaration) const;
  /** Traverse checked syntax and materialize its retained decisions. */
  void constructFromAnalysis(const ProgramAnalysisResult &checked);
  /** Select already prepared declaration metadata before visiting bodies. */
  void selectPreparedDeclaration(DeclarationId id);
  /** Copy a completed contract and its binders into this builder's output.
   * For example, finishing a prepared function retains its signature without
   * rewriting the session signature fields.
   * @param id Reserved declaration local ID with a prepared session contract.
   * @param output Optional detached output description, such as a template with
   * its export environment. The shared contract is never overwritten.
   */
  void retainDeclarationContract(DeclarationId id,
                                 const DeclarationRecord *output = nullptr);
  /** Select a prepared callable and its canonical parameter/type dependencies.
   */
  void selectCallableForOutput(DeclarationId id);
  /** Retain the output dependencies of an already interned type description.
   * @param id Canonical type local ID whose dependencies are selected.
   */
  void selectTypeForOutput(TypeId id);
  /** Drop types whose declarations were not selected, preserving local IDs. */
  void selectPublishedTypes();

  /** Access this builder's private output copy for source mappings and storage.
   * Named functions use retainDeclarationContract to preserve their prepared
   * inputs.
   */
  template <typename Record>
  Record &mutableDeclaration(DeclarationId id) {
    auto &entry = registry_->entries_[registry_->getDeclarationPosition(id)];
    if (!entry.declaration) {
      support::logAndThrowError("Declaration source record is not registered");
    }
    if (entry.declaration->getKind() == DeclarationKind::Function) {
      support::logAndThrowError(
          "Function preparation belongs to declaration analysis");
    }
    auto *record = dynamic_cast<Record *>(entry.declaration.get());
    if (!record) {
      support::logAndThrowError("Unexpected registered declaration kind");
    }
    return *record;
  }

  /** Select a source declaration and return its private output record.
   */
  template <typename Record>
  Record &selectDeclaration(std::set<DeclarationId> &selected,
                            DeclarationId id) {
    selected.insert(id);
    return mutableDeclaration<Record>(id);
  }

  /** Read the analysis results supplied for source construction. */
  const ProgramAnalysisResult &analysisResults() const;
  /** Associate a completed result with its source expression.
   * For example, a reference-returning call records addressable referent
   * storage.
   * @param expression Analyzed syntax whose output is being retained.
   * @param result Completed value operation.
   * @param resultType Resolved result type controlling reference projection.
   */
  void constructResult(const ExprAST &expression,
                       program::SemanticNodeId result,
                       program::TypeId resultType);
  /** Determine whether a variable belongs to module or file scope. */
  bool isGlobalVariable(DeclarationId id) const;
  /** Report whether a declaration belongs to a loaded library. */
  bool isImportedDeclaration(DeclarationId id) const;
  /** Complete an imported declaration and its contract dependencies on first
   * use. For example, a method returning an imported interface also completes
   * that interface. Active recursive requests reuse their reserved identities.
   * @param id Declaration selected by semantic construction.
   */
  void ensureImportedDeclaration(DeclarationId id);
  /** Read a callable record, completing an imported signature when necessary.
   */
  const CallableDeclarationRecord &semanticFunction(DeclarationId id);
  /** Read a selected declaration from already constructed semantic operations.
   * For example, a load of a local keeps the local's declaration identity.
   * @param id Operation selected by an analysis handler.
   * @return Selected declaration, or an absent ID for computed values.
   */
  DeclarationId selectedDeclaration(program::SemanticNodeId id);
  /** Preserve source results from handler output without reading AST
   * annotations. For example, an unconsumed literal remains queryable after a
   * later error.
   */
  void retainSourceValues();
  /** Copy a source position once without retaining syntax in published data.
   * For example, a compound expression shares an origin across its operations.
   * @param expression Syntax supplying the source range.
   * @return Owned source identity in this program.
   */
  program::SourceOrigin origin(const ExprAST &expression);
  /** Copy a source position, optionally sharing it between concrete instances.
   * For example, identity<i32> and identity<i64> retain one source range.
   * @param p Source coordinates selected by analysis.
   * @param shared Whether concrete clones reuse the same syntax identity.
   * @return Owned origin before its concrete instance is attached.
   */
  program::SourceOrigin origin(const sun::support::SourceLocation &p,
                               bool shared = false);
  /** Intern the description of an already resolved scalar language type.
   * For example, an i32 becomes a signed integer record with its precision.
   * @param resolved Language type selected by an existing analysis handler.
   * @return Program-owned type identity; unsupported types report an error.
   */
  program::TypeId type(const sun::types::TypePtr &resolved);
  /** Complete enum declarations after the existing handler resolves every
   * payload type. */
  void completeEnum(const sun::types::TypePtr &resolved);
  /** Reserve semantic storage while preserving the declaration identity.
   * For example, a call can reference a function before its body is complete.
   * The builder retains the supplied ID; callers complete its record
   * separately.
   * @param id Declaration identity in the frontend analysis session.
   * @return The supplied declaration ID, now reserved in the semantic builder.
   */
  DeclarationId reserveSemanticDeclaration(DeclarationId id);
  /** Retain the prepared lifetime binders and attach output source mappings.
   * For example, a function or class declaring 'a reuses its registered ID.
   * @param record Private output copy whose binders are being retained.
   * @param owner Identity of the declaring function, class, or interface.
   */
  void retainLifetimeParameters(GenericDeclarationRecord &record,
                                DeclarationId owner);
  /** Copy an evaluated constant into program-owned types and exact values.
   * For example, a matrix retains one nested value for each row.
   * @param value Result supplied by the existing constant evaluator.
   * @return Detached constant description for image initialization.
   */
  program::ConstantEvalResult constantResult(
      const constants::ConstantValue &value);
  /** Build receiver and index-array borrows for a selected indexing method.
   * For example, `box[i]` lends the box and its retained index buffer.
   * @param index Resolved receiver and index storage.
   * @param method Selected getter or setter declaration.
   * @param source Source operation responsible for the call.
   * @return Arguments in receiver-then-index order.
   */
  std::vector<program::SemanticNodeId> indexArguments(
      const SourceConstructionState::ClassIndex &index, DeclarationId method,
      program::SourceOrigin source);
  /** Publish a getter when an index expression needs a value or reference.
   * For example, plain `box[i] = v` needs only the setter and skips this
   * getter.
   * @param expression Analyzed index syntax identifying the retained operands.
   */
  void completeClassIndex(const ExprAST &expression);
  /** Read a handler's output; literals wait until contextual coercion finishes.
   * For example, overload resolution can choose i8 for an unsuffixed argument.
   * @param expression An expression already checked by the existing handlers.
   * @return Its semantic operation, with the final selected literal type.
   */
  program::SemanticNodeId node(const ExprAST &expression);
  /** Select the exact bit operation for a conversion already allowed by
   * analysis.
   * @param value Source operation.
   * @param target Resolved destination type.
   * @param source Source location responsible for the conversion.
   * @param signedReturn Preserve the existing signed return extension rule.
   * @return Original value or a complete conversion operation.
   */
  program::SemanticNodeId convertCheckedValue(program::SemanticNodeId value,
                                              program::TypeId target,
                                              program::SourceOrigin source,
                                              bool signedReturn = false);
  /** Select value passing or a borrow for one resolved call argument.
   * For example, a call result passed by const reference gets temporary
   * storage.
   * @param expression An argument analyzed by the existing call resolver.
   * @param target Selected parameter type.
   * @param source Source call responsible for the conversion.
   * @return Argument value in its selected parameter representation.
   */
  program::SemanticNodeId argument(const ExprAST &expression,
                                   program::TypeId target,
                                   program::SourceOrigin source);
  /** Encode an integer operator with the signedness selected by its operands.
   */
  program::IntegerBinaryOperation operation(parsing::TokenKind token,
                                            bool isUnsigned);
  /** Store arithmetic selected by an existing analysis handler.
   * For example, f32 addition records an operation with two converted operands.
   * @param type Selected common result and operand type.
   * @param source Source expression selecting the operation.
   * @param token Selected arithmetic operator.
   * @param isUnsigned Integer ordering selected from the original left operand.
   * @param left First converted operand.
   * @param right Second converted operand.
   * @return Completed arithmetic operation.
   */
  program::SemanticNodeId arithmetic(program::TypeId type,
                                     program::SourceOrigin source,
                                     parsing::TokenKind token, bool isUnsigned,
                                     program::SemanticNodeId left,
                                     program::SemanticNodeId right);
  /** Read or write an already bound local declaration. */
  program::SemanticNodeId storage(DeclarationId target,
                                  program::SourceOrigin source);
  /** Return the value type stored in a variable or its selected referent. */
  program::TypeId referentType(DeclarationId target);
  /** Select variable storage, following a reference binding when present. */
  program::SemanticNodeId place(DeclarationId target,
                                program::SourceOrigin source);
  /** Read specialization inputs before or after a concrete record is completed.
   */
  const std::optional<Specialization> &getDeclarationSpecialization(
      DeclarationId id) const;
  /** Record persistent-ID inputs once a type description becomes available. */
  void trackPersistentIdDependencies(TypeId id);
  /** Record specialization inputs before its recursive body is completed. */
  void trackPersistentIdDependencies(DeclarationId id);
  /** Assign ready persistent IDs and notify dependents without recursive
   * encoding. */
  void resolvePersistentIds(PersistentIdTarget target);
  /** Register specialization inputs once their structural argument types
   * resolve. */
  void registerIdentity(DeclarationId id);
  /** Reject access after successful publication. */
  SemanticUnit &active() const;
  /** Complete ownership effects from resolved operations before publication.
   * For example, an aggregate call argument moves into its parameter.
   */
  void completeOwnershipEffects();
  /** Copy assigned keys into completed declaration records before ownership
   * transfer. */
  void retainDeclarationIdentities();
  /** Check every record and edge before transferring ownership. */
  void validate() const;
  /** Reject unfinished or failed records before reading their contents. */
  void validateRecordCompletion() const;
  /** Reject cycles in persistent ID inputs, allowing nominal member recursion.
   */
  void validateIdentityDependencies() const;
  /** Check canonical types, their referenced records, and nominal ownership. */
  void validateTypes() const;
  /** Reject recursive structural types while allowing nominal recursion. */
  void validateStructuralTypeDependencies() const;
  /** Check declaration contracts, bodies, ownership, and specialization
   * uniqueness. */
  void validateDeclarations() const;
  /** Check each operation against its resolved operands, type, and source
   * origin. */
  void validateOperations() const;
  /** Reject cycles in evaluation edges; calls and loop exits may reference
   * targets. */
  void validateEvaluationDependencies() const;
  /** Check that module target assertions are supported and listed only once. */
  void validateTargetAssertions() const;
  /** Check global initialization decisions and require dependencies to precede
   * use. */
  void validateInitializationOrder() const;
};

}  // namespace sun::semantic_analysis::program
