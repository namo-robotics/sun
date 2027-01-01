/** @file Checked source decisions consumed by a separate construction pass. */
#pragma once
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <variant>
#include <vector>

#include "ast.h"
#include "semantic_analysis/class_declaration_data.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/analysis_session.h"
#include "types/enum_type.h"

/** Retains analysis decisions without constructing semantic tree operations. */
namespace sun::semantic_analysis {
class ModuleAnalysisResult;
/** Constructs semantic output from retained checking decisions. */
namespace program {
class SemanticUnitBuilder;
}
/** Source expressions remain identities in checked results. */
using ast::ExprAST;

/** Resolved operands and decisions for bound method. */
struct CheckedBoundMethod {
  const ast::MemberAccessAST* member;
  sun::types::ClassMethod method;
  sun::types::TypePtr type;
};

/** Resolved operands and decisions for generic call. */
struct CheckedGenericCall {
  const ast::GenericCallAST* call;
  DeclarationId target;
};

/** Resolved operands and decisions for loop. */
struct CheckedLoop {
  const ExprAST* expression;
  const ExprAST* condition;
  const ExprAST* body;
  const ExprAST* step;
  const ExprAST* initializer;
};

/** Resolved operands and decisions for loop exit. */
struct CheckedLoopExit {
  const ExprAST* expression;
  bool isContinue;
};

/** Resolved operands and decisions for block. */
struct CheckedBlock {
  const ast::BlockExprAST* block;
};

/** Resolved operands and decisions for array literal. */
struct CheckedArrayLiteral {
  const ast::ArrayLiteralAST* array;
  sun::types::TypePtr type;
};

/** Resolved operands and decisions for index. */
struct CheckedIndex {
  const ast::IndexAST* index;
  sun::types::TypePtr type;
};

/** Resolved operands and decisions for class index. */
struct CheckedClassIndex {
  const ast::IndexAST* index;
  sun::types::ClassMethod getter;
  sun::types::TypePtr resultType;
};

/** Resolved operands and decisions for indexed assignment. */
struct CheckedIndexedAssignment {
  const ast::IndexedAssignmentAST* assignment;
  DeclarationId setter;
};

/** Resolved operands and decisions for array query. */
struct CheckedArrayQuery {
  const ast::CallExprAST* call;
  const ast::MemberAccessAST* member;
  sun::types::TypePtr arrayType;
};

/** Resolved operands and decisions for match. */
struct CheckedMatch {
  const ast::MatchExprAST* match;
  sun::types::TypePtr resultType;
};

/** Resolved operands and decisions for unsafe block. */
struct CheckedUnsafeBlock {
  const ast::UnsafeBlockAST* block;
};

/** Resolved operands and decisions for branch. */
struct CheckedBranch {
  const ExprAST* expression;
  const ExprAST* condition;
  const ExprAST* thenArm;
  const ExprAST* elseArm;
  sun::types::TypePtr resultType;
};

/** Resolved operands and decisions for bool literal. */
struct CheckedBoolLiteral {
  const ast::BoolLiteralAST* literal;
};

/** Resolved operands and decisions for string literal. */
struct CheckedStringLiteral {
  const ast::StringLiteralAST* literal;
};

/** Resolved operands and decisions for null literal. */
struct CheckedNullLiteral {
  const ast::NullLiteralAST* literal;
};

/** Resolved operands and decisions for char literal. */
struct CheckedCharLiteral {
  const ast::CharLiteralAST* literal;
};

/** Resolved operands and decisions for number literal. */
struct CheckedNumberLiteral {
  const ast::NumberExprAST* literal;
  sun::types::TypePtr resolvedType;
};

/** Resolved operands and decisions for enum value. */
struct CheckedEnumValue {
  const ast::ExprAST* expression;
  sun::types::TypePtr type;
  uint64_t bits;
};

/** Resolved operands and decisions for iteration. */
struct CheckedIteration {
  const sun::ast::ForInExprAST* loop;
  std::optional<sun::types::ClassMethod> factory;
  sun::types::ClassMethod next;
};

/** Resolved operands and decisions for field access. */
struct CheckedFieldAccess {
  const sun::ast::ExprAST* expression;
  const sun::ast::ExprAST* object;
  sun::types::ClassField field;
};

/** Resolved operands and decisions for field store. */
struct CheckedFieldStore {
  const sun::ast::MemberAssignmentAST* assignment;
  sun::types::ClassField field;
};

/** Resolved operands and decisions for struct literal. */
struct CheckedStructLiteral {
  const sun::ast::StructLiteralAST* literal;
  sun::types::TypePtr type;
  std::vector<sun::types::ClassField> fields;
};

/** Resolved operands and decisions for type declaration. */
struct CheckedTypeDeclaration {
  const ast::DeclareTypeAST* declaration;
  sun::types::TypePtr type;
};

/** Resolved operands and decisions for class construction. */
struct CheckedClassConstruction {
  const sun::ast::ExprAST* call;
  std::vector<const ast::ExprAST*> arguments;
  sun::types::TypePtr type;
  DeclarationId constructor;
};

/** Resolved operands and decisions for enum construction. */
struct CheckedEnumConstruction {
  const ast::CallExprAST* call;
  sun::types::TypePtr type;
  sun::types::EnumVariant variant;
};

/** Resolved operands and decisions for enum pattern. */
struct CheckedEnumPattern {
  const ast::MatchArm* arm;
  sun::types::TypePtr type;
  sun::types::EnumVariant variant;
};

/** Resolved operands and decisions for typed pattern. */
struct CheckedTypedPattern {
  const ast::MatchArm* arm;
  sun::types::TypePtr discriminant;
  sun::types::TypePtr bindingType;
};

/** Resolved operands and decisions for read. */
struct CheckedRead {
  const ExprAST* expression;
  DeclarationId target;
};

/** Resolved operands and decisions for binary operation. */
struct CheckedBinaryOperation {
  const ast::BinaryExprAST* binary;
  sun::types::TypePtr resultType;
  bool unsignedOperation;
};

/** Resolved operands and decisions for unary operation. */
struct CheckedUnaryOperation {
  const ast::UnaryExprAST* unary;
};

/** Resolved operands and decisions for builtin value. */
struct CheckedBuiltinValue {
  const ast::GenericCallAST* call;
  sun::types::TypePtr resultType;
};

/** Resolved operands and decisions for static pointer query. */
struct CheckedStaticPointerQuery {
  const ast::CallExprAST* call;
  const ast::MemberAccessAST* member;
  sun::types::TypePtr resultType;
};

/** Resolved operands and decisions for raw reference. */
struct CheckedRawReference {
  const ast::GenericCallAST* call;
  sun::types::TypePtr resultType;
};

/** Resolved operands and decisions for raw memory. */
struct CheckedRawMemory {
  const ast::GenericCallAST* call;
  sun::types::TypePtr resultType;
  sun::types::TypePtr elementType;
};

/** Resolved operands and decisions for type query. */
struct CheckedTypeQuery {
  const ast::GenericCallAST* call;
  sun::types::TypePtr resultType;
  sun::types::TypePtr queriedType;
};

/** Resolved operands and decisions for type test. */
struct CheckedTypeTest {
  const ast::GenericCallAST* call;
  bool matches;
};

/** Resolved operands and decisions for scalar lifetime. */
struct CheckedScalarLifetime {
  const ast::GenericCallAST* call;
  sun::types::TypePtr storageType;
  DeclarationId constructor;
};

/** Resolved operands and decisions for aligned allocation. */
struct CheckedAlignedAllocation {
  const ast::GenericCallAST* call;
  sun::types::TypePtr resultType;
  sun::types::TypePtr storageType;
};

/** Resolved operands and decisions for runtime operation. */
struct CheckedRuntimeOperation {
  const ast::GenericCallAST* call;
  sun::types::TypePtr resultType;
  sun::types::TypePtr selectedType;
};

/** Resolved operands and decisions for intrinsic. */
struct CheckedIntrinsic {
  const ast::ExprAST* call;
  sun::types::TypePtr signature;
};

/** Resolved operands and decisions for division overflow. */
struct CheckedDivisionOverflow {
  const ast::CallExprAST* call;
  sun::types::TypePtr operandType;
};

/** Resolved operands and decisions for call. */
struct CheckedCall {
  const ast::CallExprAST* call;
  DeclarationId target;
  sun::types::TypePtr resultType;
};

/** Resolved operands and decisions for indirect call. */
struct CheckedIndirectCall {
  const ast::CallExprAST* call;
  sun::types::TypePtr signature;
};

/** Resolved operands and decisions for variable. */
struct CheckedVariable {
  const ast::VariableCreationAST* variable;
};

/** Resolved operands and decisions for reference. */
struct CheckedReference {
  const ast::ReferenceCreationAST* reference;
  sun::types::TypePtr type;
};

/** Resolved operands and decisions for variable assignment. */
struct CheckedVariableAssignment {
  const ast::VariableAssignmentAST* assignment;
  DeclarationId target;
};

/** Resolved operands and decisions for store. */
struct CheckedStore {
  const ExprAST* assignment;
  const ExprAST* value;
  DeclarationId target;
};

/** Resolved operands and decisions for compound assignment. */
struct CheckedCompoundAssignment {
  const ast::CompoundAssignmentAST* compound;
  DeclarationId target;
  DeclarationId setter;
};

/** Resolved operands and decisions for catch binding. */
struct CheckedCatchBinding {
  const ast::VariableCreationAST* binding;
  sun::types::TypePtr type;
};

/** Resolved operands and decisions for throw. */
struct CheckedThrow {
  const ast::ThrowAST* statement;
};

/** Resolved operands and decisions for try catch. */
struct CheckedTryCatch {
  const ast::TryCatchAST* statement;
};

/** Resolved operands and decisions for return. */
struct CheckedReturn {
  const ast::ReturnExprAST* returned;
  sun::types::TypePtr resultType;
};

/** One resolved source operation; its operands remain source identities. */
using CheckedOperation = std::variant<
    CheckedBoundMethod, CheckedGenericCall, CheckedLoop, CheckedLoopExit,
    CheckedBlock, CheckedArrayLiteral, CheckedIndex, CheckedClassIndex,
    CheckedIndexedAssignment, CheckedArrayQuery, CheckedMatch,
    CheckedUnsafeBlock, CheckedBranch, CheckedBoolLiteral, CheckedStringLiteral,
    CheckedNullLiteral, CheckedCharLiteral, CheckedNumberLiteral,
    CheckedEnumValue, CheckedIteration, CheckedFieldAccess, CheckedFieldStore,
    CheckedStructLiteral, CheckedTypeDeclaration, CheckedClassConstruction,
    CheckedEnumConstruction, CheckedRead, CheckedBinaryOperation,
    CheckedUnaryOperation, CheckedBuiltinValue, CheckedStaticPointerQuery,
    CheckedRawReference, CheckedRawMemory, CheckedTypeQuery, CheckedTypeTest,
    CheckedScalarLifetime, CheckedAlignedAllocation, CheckedRuntimeOperation,
    CheckedIntrinsic, CheckedDivisionOverflow, CheckedCall, CheckedIndirectCall,
    CheckedVariable, CheckedReference, CheckedVariableAssignment, CheckedStore,
    CheckedCompoundAssignment, CheckedCatchBinding, CheckedThrow,
    CheckedTryCatch, CheckedReturn>;
/** A checked match binding installed before its arm body. */
using CheckedPattern = std::variant<CheckedEnumPattern, CheckedTypedPattern>;

/** Owns the decisions needed to construct a unit after analysis completes.
 * Source syntax is borrowed from the driver's retained tree; generated syntax
 * and declaration environments are retained through the shared session.
 * No semantic nodes or builder callbacks are stored here.
 */
class ProgramAnalysisResult {
 public:
  std::shared_ptr<const AnalysisSession> session;
  const ast::BlockExprAST* source = nullptr;
  ExpressionFacts facts;
  std::map<const ast::ExprAST*, CheckedOperation> operations;
  std::map<const ast::ExprAST*, CheckedPattern> patterns;
  std::map<const ast::ForInExprAST*, sun::types::TypePtr> iterationBindings;
  std::map<const ast::LambdaAST*, sun::types::TypePtr> lambdas;
  std::map<const ast::FunctionAST*, bool> functions;
  std::vector<const ast::FunctionAST*> functionOrder;
  std::map<const ast::MemberAssignmentAST*, bool> fieldInitializations;
  /** Initialization plan completed during preparation and consumed by the builder. */
  constants::GlobalInitializationPlan globals;
  std::set<DeclarationId> selectedDeclarations;
  std::set<DeclarationId> importedRoots;
  /** Analysis-reserved storage for closures and iteration temporaries. */
  std::map<std::pair<DeclarationId, std::string>, DeclarationId>
      generatedStorage;
  /** Nominal conversions validated during checking, using type local IDs. */
  std::set<std::pair<size_t, size_t>> nominalBorrows;
  bool complete = false;

 private:
  bool recording_ = false;

 public:
  /** Retain the session that owns declaration and generated syntax storage.
   */
  explicit ProgramAnalysisResult(
      std::shared_ptr<const AnalysisSession> prepared)
      : session(std::move(prepared)) {}

  /** Copy one source module's decisions after its source task completes.
   * For example, a specialization requested by B is retained with its origin A.
   * Source syntax remains borrowed from the driver's retained tree. Shared
   * frontend contracts still require serial access. Before the final join, late
   * generated definitions may still extend this module; extract again after
   * completion to obtain its final definition set.
   * @param module Prepared source module local ID, or the global module ID.
   * @return Independently retained decisions for module construction.
   */
  std::unique_ptr<const ModuleAnalysisResult> extractModuleResult(
      DeclarationId module) const;

  /** Enable concrete checking decisions, suspending them for abstract
   * templates. */
  bool setRecordingEnabled(bool enabled) {
    const auto previous = recording_;
    recording_ = enabled;
    return previous;
  }

  /** Whether concrete body decisions are being retained. */
  bool isRecordingEnabled() const { return recording_; }

  /** Read the prepared session session without mutable analyzer state. */
  const AnalysisSession& analysisSession() const { return *session; }

  /** Read expression decisions retained by analysis. */
  const ExpressionFacts& expressionFacts() const { return facts; }

  /** Read the canonical declarations without permitting publication. */
  const DeclarationRegistry& declarationRegistry() const {
    return session->declarationRegistry;
  }

  /** Read registered source syntax retained for the output traversal. */
  const ast::ExprAST* getDeclarationSyntax(DeclarationId id) const {
    return session->getDeclarationSyntax(id);
  }

  /** Read canonical type contracts; construction uses private output types. */
  const TypeRegistry& types() const { return *session->types; }

  /** Retain one declaration dependency selected by analysis. */
  void selectDeclaration(DeclarationId id) {
    if (recording_ && id) {
      selectedDeclarations.insert(id);
    }
  }

  /** Retain the nominal dependencies of a checked type without constructing
   * them. */
  void selectType(const sun::types::TypePtr& type);
  /** Retain library compatibility decisions before construction releases
   * analysis. */
  void recordNominalBorrowCompatibility();
  /** Whether analysis has completed a callable body. */
  bool hasCheckedBody(DeclarationId id) const;
  /** Whether a variable initializer has completed checking. */
  bool hasCheckedInitializer(DeclarationId id) const;

  /** Record an imported root without requiring construction of its unused
   * bodies. */
  void addImportedRoot(DeclarationId id) { importedRoots.insert(id); }

  /** Whether a specialization belongs to source or a selected imported
   * dependency. */
  bool needsSemanticBody(DeclarationId id) const;
  /** Record entry to a concrete function body; incomplete entries support
   * editor output. */
  void beginFunction(const ast::FunctionAST& function);
  /** Mark the checked function body complete. */
  void finishFunction(const ast::FunctionAST& function);

  /** Retain a selected iteration binding before checking its body. */
  void recordIterationBinding(const ast::ForInExprAST& loop,
                              sun::types::TypePtr type) {
    if (recording_) {
      iterationBindings[&loop] = std::move(type);
    }
  }

  /** Retain a checked lambda signature before checking its body. */
  void recordLambda(const ast::LambdaAST& lambda, sun::types::TypePtr type) {
    if (recording_) {
      lambdas[&lambda] = std::move(type);
    }
  }

  /** Retain whether a checked constructor store begins a field's lifetime. */
  void recordFieldInitialization(const ast::MemberAssignmentAST& assignment,
                                 bool startsLife) {
    if (recording_) {
      fieldInitializations[&assignment] = startsLife;
    }
  }

  /** Retain the checked operands and decisions for later construction. */
  void recordBoundMethod(const ast::MemberAccessAST& member,
                         const sun::types::ClassMethod& method,
                         sun::types::TypePtr type);
  /** Retain the checked operands and decisions for later construction. */
  void recordValue(const ast::GenericCallAST& call, DeclarationId target);
  /** Retain the checked operands and decisions for later construction. */
  void recordLoopConstruction(const ExprAST& expression,
                              const ExprAST* condition, const ExprAST& body,
                              const ExprAST* step = nullptr,
                              const ExprAST* initializer = nullptr);
  /** Retain the checked operands and decisions for later construction. */
  void recordLoopExit(const ExprAST& expression, bool isContinue);
  /** Retain the checked operands and decisions for later construction. */
  void recordBlock(const ast::BlockExprAST& block);
  /** Retain the checked operands and decisions for later construction. */
  void recordValue(const ast::ArrayLiteralAST& array, sun::types::TypePtr type);
  /** Retain the checked operands and decisions for later construction. */
  void recordIndex(const ast::IndexAST& index, sun::types::TypePtr type);
  /** Retain the checked operands and decisions for later construction. */
  void recordClassIndex(const ast::IndexAST& index,
                        const sun::types::ClassMethod& getter,
                        sun::types::TypePtr resultType);
  /** Retain the checked operands and decisions for later construction. */
  void recordIndexedAssignment(const ast::IndexedAssignmentAST& assignment,
                               DeclarationId setter = {});
  /** Retain the checked operands and decisions for later construction. */
  void recordArrayQuery(const ast::CallExprAST& call,
                        const ast::MemberAccessAST& member,
                        sun::types::TypePtr arrayType);
  /** Retain the checked operands and decisions for later construction. */
  void recordMatch(const ast::MatchExprAST& match,
                   sun::types::TypePtr resultType);
  /** Retain the checked operands and decisions for later construction. */
  void recordUnsafe(const ast::UnsafeBlockAST& block);
  /** Retain the checked operands and decisions for later construction. */
  void recordBranch(const ExprAST& expression, const ExprAST& condition,
                    const ExprAST& thenArm, const ExprAST* elseArm,
                    sun::types::TypePtr resultType = nullptr);
  /** Retain the checked operands and decisions for later construction. */
  void recordValue(const ast::BoolLiteralAST& literal);
  /** Retain the checked operands and decisions for later construction. */
  void recordValue(const ast::StringLiteralAST& literal);
  /** Retain the checked operands and decisions for later construction. */
  void recordValue(const ast::NullLiteralAST& literal);
  /** Retain the checked operands and decisions for later construction. */
  void recordValue(const ast::CharLiteralAST& literal);
  /** Retain the checked operands and decisions for later construction. */
  void recordLiteral(const ast::NumberExprAST& literal,
                     sun::types::TypePtr resolvedType);
  /** Retain the checked operands and decisions for later construction. */
  void recordEnumValue(const ast::ExprAST& expression, sun::types::TypePtr type,
                       uint64_t bits);
  /** Retain the checked operands and decisions for later construction. */
  void recordIterationConstruction(const sun::ast::ForInExprAST& loop,
                                   const sun::types::ClassMethod* factory,
                                   const sun::types::ClassMethod& next);
  /** Retain the checked operands and decisions for later construction. */
  void recordField(const sun::ast::ExprAST& expression,
                   const sun::ast::ExprAST& object,
                   const sun::types::ClassField& field);
  /** Retain the checked operands and decisions for later construction. */
  void recordFieldStore(const sun::ast::MemberAssignmentAST& assignment,
                        const sun::types::ClassField& field);
  /** Retain the checked operands and decisions for later construction. */
  void recordStructLiteral(
      const sun::ast::StructLiteralAST& literal, sun::types::TypePtr type,
      const std::vector<const sun::types::ClassField*>& fields);
  /** Retain the checked operands and decisions for later construction. */
  void recordTypeDeclaration(const ast::DeclareTypeAST& declaration,
                             sun::types::TypePtr type);
  /** Retain the checked operands and decisions for later construction. */
  void recordClass(
      const sun::ast::ExprAST& call,
      const std::vector<std::unique_ptr<sun::ast::ExprAST>>& arguments,
      sun::types::TypePtr type, DeclarationId constructor = {});
  /** Retain the checked operands and decisions for later construction. */
  void recordEnum(const ast::CallExprAST& call, sun::types::TypePtr type,
                  const sun::types::EnumVariant& variant);
  /** Retain the checked operands and decisions for later construction. */
  void recordEnumPattern(const ast::MatchArm& arm, sun::types::TypePtr type,
                         const sun::types::EnumVariant& variant);
  /** Retain the checked operands and decisions for later construction. */
  void recordTypedPattern(const ast::MatchArm& arm,
                          sun::types::TypePtr discriminant,
                          sun::types::TypePtr bindingType);
  /** Retain the checked operands and decisions for later construction. */
  void recordRead(const ExprAST& expression, DeclarationId target);
  /** Retain the checked operands and decisions for later construction. */
  void recordValue(const ast::BinaryExprAST& binary,
                   sun::types::TypePtr resultType, bool unsignedOperation);
  /** Retain the checked operands and decisions for later construction. */
  void recordValue(const ast::UnaryExprAST& unary);
  /** Retain the checked operands and decisions for later construction. */
  void recordValue(const ast::GenericCallAST& call,
                   sun::types::TypePtr resultType);
  /** Retain the checked operands and decisions for later construction. */
  void recordStaticPointerQuery(const ast::CallExprAST& call,
                                const ast::MemberAccessAST& member,
                                sun::types::TypePtr resultType);
  /** Retain the checked operands and decisions for later construction. */
  void recordRawReference(const ast::GenericCallAST& call,
                          sun::types::TypePtr resultType);
  /** Retain the checked operands and decisions for later construction. */
  void recordRawMemory(const ast::GenericCallAST& call,
                       sun::types::TypePtr resultType,
                       sun::types::TypePtr elementType);
  /** Retain the checked operands and decisions for later construction. */
  void recordTypeQuery(const ast::GenericCallAST& call,
                       sun::types::TypePtr resultType,
                       sun::types::TypePtr queriedType);
  /** Retain the checked operands and decisions for later construction. */
  void recordTypeTest(const ast::GenericCallAST& call, bool matches);
  /** Retain the checked operands and decisions for later construction. */
  void recordScalarLifetime(const ast::GenericCallAST& call,
                            sun::types::TypePtr storageType,
                            DeclarationId constructor = {});
  /** Retain the checked operands and decisions for later construction. */
  void recordAlignedAllocation(const ast::GenericCallAST& call,
                               sun::types::TypePtr resultType,
                               sun::types::TypePtr storageType);
  /** Retain the checked operands and decisions for later construction. */
  void recordRuntimeOperation(const ast::GenericCallAST& call,
                              sun::types::TypePtr resultType,
                              sun::types::TypePtr selectedType);
  /** Retain the checked operands and decisions for later construction. */
  void recordIntrinsic(const ast::ExprAST& call, sun::types::TypePtr signature);
  /** Retain the checked operands and decisions for later construction. */
  void recordDivisionOverflow(const ast::CallExprAST& call,
                              sun::types::TypePtr operandType);
  /** Retain the checked operands and decisions for later construction. */
  void recordValue(const ast::CallExprAST& call, DeclarationId target,
                   sun::types::TypePtr resultType = {});
  /** Retain the checked operands and decisions for later construction. */
  void recordIndirectCall(const ast::CallExprAST& call,
                          sun::types::TypePtr signature);
  /** Retain the checked operands and decisions for later construction. */
  void recordVariable(const ast::VariableCreationAST& variable,
                      sun::types::TypePtr resolvedType);
  /** Retain the checked operands and decisions for later construction. */
  void recordReference(const ast::ReferenceCreationAST& reference,
                       sun::types::TypePtr type);
  /** Retain the checked operands and decisions for later construction. */
  void recordAssignment(const ast::VariableAssignmentAST& assignment,
                        DeclarationId target);
  /** Retain the checked operands and decisions for later construction. */
  void recordStore(const ExprAST& assignment, const ExprAST& value,
                   DeclarationId target);
  /** Retain the checked operands and decisions for later construction. */
  void recordAssignment(const ast::CompoundAssignmentAST& compound,
                        DeclarationId target, DeclarationId setter = {});
  /** Retain the checked operands and decisions for later construction. */
  void recordCatchConstruction(const ast::VariableCreationAST& binding,
                               sun::types::TypePtr type);
  /** Retain the checked operands and decisions for later construction. */
  void recordThrow(const ast::ThrowAST& statement);
  /** Retain the checked operands and decisions for later construction. */
  void recordTry(const ast::TryCatchAST& statement);
  /** Retain the checked operands and decisions for later construction. */
  void recordReturn(const ast::ReturnExprAST& returned,
                    sun::types::TypePtr resultType);
};

/** Owns one module's checked decisions independently of the aggregate result.
 * For example, release ProgramAnalysisResult before constructing module A.
 * The driver must retain source syntax; the retained session owns generated
 * syntax and shared frontend types. This is not a concurrent publication API.
 */
class ModuleAnalysisResult {
 private:
  DeclarationId module_;
  ProgramAnalysisResult checked_;
  friend class ProgramAnalysisResult;
  friend class program::SemanticUnitBuilder;

 public:
  /** Read the logical owner of the retained definitions. */
  DeclarationId getModuleId() const { return module_; }
  /** Read expression decisions owned by this module result. */
  const ExpressionFacts& expressionFacts() const { return checked_.facts; }

 private:
  /** Initialize private result storage for a prepared source module. */
  ModuleAnalysisResult(DeclarationId module,
                       std::shared_ptr<const AnalysisSession> session)
      : module_(module), checked_(std::move(session)) {}
};
}  // namespace sun::semantic_analysis
