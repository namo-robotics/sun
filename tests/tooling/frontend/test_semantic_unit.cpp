/** @file Tests ownership and publication boundaries of semantic storage. */
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "ast.pb.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declarations/definition_kind.h"
#include "semantic_analysis/declarations/lifetime_kind.h"
#include "semantic_analysis/declarations/records/binding_declaration_record.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/declarations/records/declaration_record.h"
#include "semantic_analysis/declarations/records/enum_declaration_record.h"
#include "semantic_analysis/declarations/records/field_declaration_record.h"
#include "semantic_analysis/declarations/records/function_declaration_record.h"
#include "semantic_analysis/declarations/records/lambda_declaration_record.h"
#include "semantic_analysis/declarations/records/lifetime_parameter_declaration_record.h"
#include "semantic_analysis/declarations/records/module_declaration_record.h"
#include "semantic_analysis/declarations/records/parameter_declaration_record.h"
#include "semantic_analysis/declarations/records/variable_declaration_record.h"
#include "semantic_analysis/declarations/records/variant_declaration_record.h"
#include "semantic_analysis/declarations/template_record.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/initialization.h"
#include "semantic_analysis/program/nodes/branch_node.h"
#include "semantic_analysis/program/nodes/capture_mode.h"
#include "semantic_analysis/program/nodes/convert_node.h"
#include "semantic_analysis/program/nodes/integer_binary_node.h"
#include "semantic_analysis/program/nodes/iterate_node.h"
#include "semantic_analysis/program/nodes/match_arm.h"
#include "semantic_analysis/program/nodes/pattern_kind.h"
#include "semantic_analysis/program/nodes/return_node.h"
#include "semantic_analysis/program/nodes/semantic_node_kind.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/program_id.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/specialization/specialization.h"
#include "support/error.h"
#include "support/source_location.h"
#include "types/lambda_type.h"
#include "types/type.h"
#include "types/type_factory.h"

/** Keeps program fixtures independent of frontend analysis. */
namespace {
/** Makes a source range with byte offsets for semantic storage fixtures. */
sun::support::SourceLocation sourceRange(const std::string& file, int begin,
                                         int end) {
  sun::support::SourceLocation position(1, 1, begin, file);
  position.endOffset = end;
  return position;
}

using namespace sun::semantic_analysis::program;
using sun::semantic_analysis::BindingDeclarationRecord;
using sun::semantic_analysis::CallableDeclarationRecord;
using sun::semantic_analysis::ClassDeclarationRecord;
using sun::semantic_analysis::DeclarationKind;
using sun::semantic_analysis::DefinitionKind;
using sun::semantic_analysis::EnumDeclarationRecord;
using sun::semantic_analysis::FieldDeclarationRecord;
using sun::semantic_analysis::FunctionDeclarationRecord;
using sun::semantic_analysis::LambdaDeclarationRecord;
using sun::semantic_analysis::LifetimeKind;
using sun::semantic_analysis::LifetimeParameterDeclarationRecord;
using sun::semantic_analysis::ModuleDeclarationRecord;
using sun::semantic_analysis::ParameterDeclarationRecord;
using sun::semantic_analysis::Specialization;
using sun::semantic_analysis::TemplateRecord;
using sun::semantic_analysis::VariableDeclarationRecord;
using sun::semantic_analysis::VariantDeclarationRecord;
using sun::support::SunError;

/** Supplies a source origin and completed primitive types for storage tests. */
class Tooling_Frontend_SemanticStorage : public testing::Test {
 protected:
  SemanticUnitBuilder builder;
  SyntaxId source = builder.addSyntax(sourceRange("test.sun", 0, 20));
  TypeId integer = builder.reserveType();
  TypeId voidType = builder.reserveType();

  /** Complete primitive records before each test constructs its own graph. */
  void SetUp() override {
    TypeRecord number;
    number.kind = TypeKind::Integer;
    number.name = "i32";
    number.bitWidth = 32;
    number.isSigned = true;
    builder.complete(integer, number);
    builder.complete(voidType, TypeRecord{});
  }

  /** Encode an owned generic declaration with the existing Moon schema. */
  std::string templateSyntax() {
    sun::proto::ast::ASTNode node;
    auto* function = node.mutable_function_def();
    function->mutable_proto()->set_name("identity");
    function->set_body_present(true);
    function->mutable_body();
    return node.SerializeAsString();
  }

  /** Reserve a generic function with real retained syntax. */
  DeclarationId genericFunction() {
    auto id = builder.reserveDeclaration();
    auto record = createRecord<FunctionDeclarationRecord>();
    record.type = {};
    record.definition = DefinitionKind::Template;
    record.generic = TemplateRecord{templateSyntax(), {}};
    builder.defineDeclaration(id, record);
    return id;
  }

  /** Describe a bodyless imported callable with its concrete signature. */
  FunctionDeclarationRecord createFunction(
      TypeId result, std::vector<TypeId> parameters = {}) {
    TypeRecord signature;
    signature.kind = TypeKind::Function;
    signature.result = result;
    signature.parameters = std::move(parameters);
    auto record = createRecord<FunctionDeclarationRecord>();
    record.definition = DefinitionKind::Imported;
    record.type = builder.internType(signature);
    return record;
  }

  /** Add a literal with a known source and integer type. */
  SemanticNodeId constant() {
    auto id = builder.reserveNode();
    builder.complete(
        id, ConstantNode{integer, ValueCategory::Value, {source, {}, {}}, "1"});
    return id;
  }

  /** Create a structured body with explicitly ordered operations. */
  SemanticNodeId block(std::vector<SemanticNodeId> operations = {}) {
    auto id = builder.reserveNode();
    builder.complete(
        id,
        BlockNode{
            voidType, ValueCategory::Statement, {source, {}, {}}, operations});
    return id;
  }

  /** Describe a source global without publishing caller-owned references. */
  template <typename Record = VariableDeclarationRecord>
  Record createRecord() {
    Record record;
    record.name = "x";
    if constexpr (requires { record.type; }) {
      record.type = integer;
    }
    record.origins.push_back({source, {}, {}});
    return record;
  }
};

/** Interrupted output exposes completed records without publishing holes. */
TEST_F(Tooling_Frontend_SemanticStorage, snapshot_preserves_completed_records) {
  const auto ready = constant();
  const auto pending = builder.reserveNode();
  const auto failed = builder.reserveNode();
  builder.fail(failed);
  const auto pendingType = builder.reserveType();
  const auto declaration = builder.reserveDeclaration();
  builder.defineDeclaration(declaration, createRecord());
  const auto pendingDeclaration = builder.reserveDeclaration();
  auto snapshot = builder.takeSnapshot();
  EXPECT_EQ(snapshot->nodes(), std::vector<SemanticNodeId>{ready});
  EXPECT_EQ(snapshot->declarations(), std::vector<DeclarationId>{declaration});
  ASSERT_NE(snapshot->node(ready), nullptr);
  EXPECT_EQ(snapshot->node(pending), nullptr);
  EXPECT_EQ(snapshot->node(failed), nullptr);
  EXPECT_EQ(snapshot->type(pendingType), nullptr);
  EXPECT_EQ(snapshot->declaration(pendingDeclaration), nullptr);
  ASSERT_NE(snapshot->type(integer), nullptr);
  EXPECT_EQ(snapshot->type(integer)->name, "i32");
  EXPECT_EQ(snapshot->source(source).filePath, "test.sun");
  EXPECT_THROW(builder.publish(), SunError);
}

/** Snapshot queries reject identities allocated by another analysis session. */
TEST_F(Tooling_Frontend_SemanticStorage, snapshot_rejects_foreign_ids) {
  auto snapshot = builder.takeSnapshot();
  SemanticUnitBuilder foreign;
  EXPECT_THROW(snapshot->type(foreign.reserveType()), SunError);
  EXPECT_THROW(snapshot->node(foreign.reserveNode()), SunError);
  EXPECT_THROW(snapshot->declaration(foreign.reserveDeclaration()), SunError);
}

/** Binary operations require explicit conversions before publication. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsMismatchedIntegerOperands) {
  TypeRecord wide;
  wide.kind = TypeKind::Integer;
  wide.bitWidth = 64;
  wide.isSigned = true;
  auto type = builder.internType(wide);
  auto left = constant();
  auto right = builder.reserveNode();
  builder.complete(
      right, ConstantNode(type, ValueCategory::Value, {source, {}, {}}, "2"));
  auto binary = builder.reserveNode();
  builder.complete(binary, IntegerBinaryNode(integer, {source, {}, {}},
                                             IntegerBinaryOperation::ShiftLeft,
                                             left, right));
  EXPECT_THROW(builder.publish(), SunError);
}

/** Equal numeric indices in different programs must not compare equal. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsForeignProgramIdentity) {
  SemanticUnitBuilder other;
  auto foreign = other.reserveType();
  EXPECT_EQ(integer.index(), foreign.index());
  EXPECT_NE(integer, foreign);
  EXPECT_THROW(builder.complete(foreign, TypeRecord{}), SunError);
  auto program = builder.publish();
  EXPECT_THROW(program->types().getTypeRecord(foreign), SunError);
  EXPECT_THROW(program->types().getTypeRecord({}), SunError);
}

/** Publication validates foreign references nested inside completed records. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsForeignReferenceOnPublication) {
  SemanticUnitBuilder other;
  auto node = builder.reserveNode();
  builder.complete(
      node,
      ConstantNode{
          other.reserveType(), ValueCategory::Value, {source, {}, {}}, "1"});
  EXPECT_THROW(builder.publish(), SunError);
}

/** A successful publication consumes the builder and exposes const records. */
TEST_F(Tooling_Frontend_SemanticStorage, PublicationConsumesBuilder) {
  auto program = builder.publish();
  static_assert(
      std::is_same_v<decltype(program->types().getTypeRecord(integer)),
                     const TypeRecord&>);
  EXPECT_EQ(program->types().getTypeRecord(integer).name, "i32");
  EXPECT_THROW(builder.reserveType(), SunError);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Failed validation preserves reserved records so analysis can finish them. */
TEST_F(Tooling_Frontend_SemanticStorage, IncompleteRecordCannotPublish) {
  auto reserved = builder.reserveType();
  EXPECT_EQ(builder.state(reserved), RecordState::Reserved);
  EXPECT_THROW(builder.publish(), SunError);
  TypeRecord boolean;
  boolean.kind = TypeKind::Bool;
  builder.complete(reserved, boolean);
  EXPECT_EQ(builder.state(reserved), RecordState::Complete);
  EXPECT_NO_THROW(builder.publish());
}

/** Explicit failure cannot be turned into a successful publication. */
TEST_F(Tooling_Frontend_SemanticStorage, FailedRecordCannotPublishOrComplete) {
  auto reserved = builder.reserveDeclaration();
  builder.fail(reserved);
  EXPECT_EQ(builder.state(reserved), RecordState::Failed);
  EXPECT_THROW(builder.defineDeclaration(reserved, createRecord()), SunError);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Each reservation has exactly one completion transition. */
TEST_F(Tooling_Frontend_SemanticStorage, CompletedRecordCannotBeOverwritten) {
  EXPECT_THROW(builder.complete(integer, TypeRecord{}), SunError);
  EXPECT_THROW(builder.fail(integer), SunError);
}

/** Caller mutations cannot reach completed or published storage. */
TEST_F(Tooling_Frontend_SemanticStorage, RecordsDoNotRetainMutableAliases) {
  auto id = builder.reserveDeclaration();
  auto record = createRecord();
  builder.defineDeclaration(id, record);
  record.name = "changed";
  record.origins.clear();
  auto program = builder.publish();
  EXPECT_EQ(program->declarations().getDefinedRecord(id).name, "x");
  EXPECT_EQ(program->declarations().getDefinedRecord(id).origins.size(), 1u);
}

/** Cloned builder queries retain concrete fields without aliasing stored data.
 */
TEST_F(Tooling_Frontend_SemanticStorage, ClonesConcreteDeclarationRecords) {
  auto local = builder.reserveDeclaration();
  builder.defineDeclaration(local, createRecord());
  TypeRecord signature;
  signature.kind = TypeKind::Lambda;
  signature.result = integer;
  auto record = createRecord<LambdaDeclarationRecord>();
  record.type = builder.internType(signature);
  record.definition = DefinitionKind::Imported;
  record.captures = {{local, integer, true}};
  record.lifetimes.lifetime.kind = LifetimeKind::Static;
  auto id = builder.reserveDeclaration();
  builder.defineDeclaration(id, record);
  record.captures.clear();
  record.lifetimes = {};

  auto copy = builder.getDeclaration(id);
  auto* lambda = dynamic_cast<LambdaDeclarationRecord*>(copy.get());
  ASSERT_NE(lambda, nullptr);
  ASSERT_EQ(lambda->captures.size(), 1u);
  EXPECT_EQ(lambda->lifetimes.lifetime.kind, LifetimeKind::Static);
  lambda->captures.front().isConst = false;
  lambda->lifetimes = {};

  auto program = builder.publish();
  const auto& stored =
      program->declarations().getDefinedRecord<LambdaDeclarationRecord>(id);
  EXPECT_EQ(stored.getKind(), DeclarationKind::Lambda);
  ASSERT_EQ(stored.captures.size(), 1u);
  EXPECT_TRUE(stored.captures.front().isConst);
  EXPECT_EQ(stored.lifetimes.lifetime.kind, LifetimeKind::Static);
}

/** Typed lookup must reject a different declaration even when both have types.
 */
TEST_F(Tooling_Frontend_SemanticStorage,
       RejectsWrongConcreteDeclarationLookup) {
  auto id = builder.reserveDeclaration();
  builder.defineDeclaration(id, createRecord());
  auto program = builder.publish();
  EXPECT_THROW(
      program->declarations().getDefinedRecord<FieldDeclarationRecord>(id),
      SunError);
  EXPECT_EQ(program->declarations().getDefinedRecord(id).getType(), integer);
}

/** Nominal declarations and reference types can be mutually recursive. */
TEST_F(Tooling_Frontend_SemanticStorage, ReservesRecursiveNominalTypes) {
  auto declaration = builder.reserveDeclaration();
  auto field = builder.reserveDeclaration();
  auto nominal = builder.reserveType();
  auto reference = builder.reserveType();
  TypeRecord ref;
  ref.kind = TypeKind::Reference;
  ref.element = nominal;
  builder.complete(reference, ref);
  TypeRecord type;
  type.kind = TypeKind::Nominal;
  type.declaration = declaration;
  builder.complete(nominal, type);
  auto member = createRecord<FieldDeclarationRecord>();
  member.owner = declaration;
  member.type = reference;
  builder.defineDeclaration(field, member);
  auto record = createRecord<ClassDeclarationRecord>();
  record.type = nominal;
  record.fields = {field};
  builder.defineDeclaration(declaration, record);
  auto program = builder.publish();
  EXPECT_EQ(program->types()
                .getTypeRecord(
                    program->declarations().getDefinedRecord(field).getType())
                .element,
            nominal);
}

/** Calls may select declarations reserved before either body is finished. */
TEST_F(Tooling_Frontend_SemanticStorage, ReservesMutuallyRecursiveFunctions) {
  auto first = builder.reserveDeclaration();
  auto second = builder.reserveDeclaration();
  auto signature = builder.reserveType();
  TypeRecord type;
  type.kind = TypeKind::Function;
  type.result = voidType;
  builder.complete(signature, type);
  auto firstCall = builder.reserveNode();
  auto secondCall = builder.reserveNode();
  builder.complete(firstCall, CallNode{voidType,
                                       ValueCategory::Value,
                                       {source, {}, {}},
                                       second,
                                       signature,
                                       {},
                                       {}});
  builder.complete(secondCall, CallNode{voidType,
                                        ValueCategory::Value,
                                        {source, {}, {}},
                                        first,
                                        signature,
                                        {},
                                        {}});
  auto record = createRecord<FunctionDeclarationRecord>();
  record.definition = DefinitionKind::Executable;
  record.type = signature;
  const auto firstBody = block({firstCall});
  builder.finishFunctionConstruction(first, record, firstBody);
  record.name = "second";
  builder.finishFunctionConstruction(second, record, block({secondCall}));
  EXPECT_EQ(builder.getCallableBody(first), firstBody);
  EXPECT_EQ(builder.getDeclaration(first)->getType(), signature);
  auto program = builder.publish();
  EXPECT_EQ(program->declarations().getDefinedRecord(first).getType(),
            signature);
  const auto& tree = program->tree();
  EXPECT_EQ(tree.children(program->getCallableBody(first)),
            std::vector<SemanticNodeId>{firstCall});
  EXPECT_EQ(tree.children(program->getCallableBody(second)),
            std::vector<SemanticNodeId>{secondCall});
  EXPECT_TRUE(tree.children(firstCall).empty());
  EXPECT_TRUE(tree.children(secondCall).empty());
}

/** Body queries reject declarations outside the callable storage domain. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsInvalidCallableBodyLookup) {
  const auto variable = builder.reserveDeclaration();
  builder.defineDeclaration(variable, createRecord());
  SemanticUnitBuilder other;
  const auto foreign = other.reserveDeclaration();
  EXPECT_THROW(builder.getCallableBody(variable), SunError);
  EXPECT_THROW(builder.getCallableBody(foreign), SunError);
  auto program = builder.publish();
  EXPECT_THROW(program->getCallableBody(variable), SunError);
  EXPECT_THROW(program->getCallableBody(foreign), SunError);
}

/** Interrupted analysis preserves completed bodies and hides unfinished ones.
 */
TEST_F(Tooling_Frontend_SemanticStorage, SnapshotRetainsCompletedCallableBody) {
  auto record = createFunction(voidType);
  record.definition = DefinitionKind::Executable;
  const auto ready = builder.reserveDeclaration();
  const auto body = block();
  builder.finishFunctionConstruction(ready, record, body);
  const auto pending = builder.reserveDeclaration();
  const auto snapshot = builder.takeSnapshot();
  EXPECT_EQ(snapshot->getCallableBody(ready), body);
  EXPECT_FALSE(snapshot->getCallableBody(pending));
  EXPECT_FALSE(snapshot->getCallableBody({}));
  SemanticUnitBuilder other;
  EXPECT_THROW(snapshot->getCallableBody(other.reserveDeclaration()), SunError);
}

/** Multiple file fragments contribute to one logical module. */
TEST_F(Tooling_Frontend_SemanticStorage, ReopenedModulesShareDeclaration) {
  auto another = builder.addSyntax(sourceRange("other.sun", 10, 30));
  auto first = builder.module("shared", {}, {source, {}, {}});
  auto second = builder.module("shared", {}, {another, {}, {}});
  EXPECT_EQ(first, second);
  auto program = builder.publish();
  EXPECT_EQ(program->declarations().size(), 1u);
  EXPECT_EQ(program->declarationsFor(another),
            std::vector<DeclarationId>{first});
  EXPECT_EQ(program->declarations().getDefinedRecord(first).origins.size(), 2u);
}

/** Source queries retain each operation instance and its reverse source
 * mapping. */
TEST_F(Tooling_Frontend_SemanticStorage,
       SourceMapsToMultipleSemanticInstances) {
  auto first = constant();
  auto second = constant();
  auto program = builder.publish();
  EXPECT_EQ(program->instances(source),
            (std::vector<SemanticNodeId>{first, second}));
  EXPECT_EQ(program->tree().node(second).origin.syntax, source);
  EXPECT_EQ(program->source(source).filePath, "test.sun");
}

/** Generated operations must retain the syntax that caused their creation. */
TEST_F(Tooling_Frontend_SemanticStorage, GeneratedOperationRequiresOrigin) {
  auto id = builder.reserveNode();
  builder.complete(
      id, ConstantNode{
              integer, ValueCategory::Value, {{}, {}, "main-result"}, "1"});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Missing executable bodies cannot pass publication as completed declarations.
 */
TEST_F(Tooling_Frontend_SemanticStorage, SourceFunctionRequiresBody) {
  auto signature = builder.reserveType();
  TypeRecord type;
  type.kind = TypeKind::Function;
  type.result = voidType;
  builder.complete(signature, type);
  auto id = builder.reserveDeclaration();
  auto record = createRecord<FunctionDeclarationRecord>();
  record.type = signature;
  record.definition = DefinitionKind::Executable;
  builder.defineDeclaration(id, record);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Imported callables have a resolved signature but need no local body. */
TEST_F(Tooling_Frontend_SemanticStorage, ImportedFunctionMayOmitBody) {
  auto signature = builder.reserveType();
  TypeRecord type;
  type.kind = TypeKind::Function;
  type.result = voidType;
  builder.complete(signature, type);
  auto id = builder.reserveDeclaration();
  auto record = createRecord<FunctionDeclarationRecord>();
  record.type = signature;
  record.definition = DefinitionKind::Imported;
  record.origins.clear();
  builder.defineDeclaration(id, record);
  EXPECT_FALSE(builder.getCallableBody(id));
  const auto program = builder.publish();
  EXPECT_FALSE(program->getCallableBody(id));
}

/** Loads explicitly bridge storage and value categories. */
TEST_F(Tooling_Frontend_SemanticStorage, LoadsResolvedStorage) {
  auto variableId = builder.reserveDeclaration();
  builder.defineDeclaration(variableId, createRecord());
  auto storage = builder.reserveNode();
  builder.complete(
      storage,
      StorageNode{
          integer, ValueCategory::Storage, {source, {}, {}}, variableId});
  auto load = builder.reserveNode();
  builder.complete(
      load, LoadNode{integer, ValueCategory::Value, {source, {}, {}}, storage});
  auto program = builder.publish();
  EXPECT_EQ(program->tree().node(load).type, integer);
}

/** Storage operations must identify the declaration whose value they access. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsStorageWithoutDeclaration) {
  auto storage = builder.reserveNode();
  builder.complete(
      storage,
      StorageNode{integer, ValueCategory::Storage, {source, {}, {}}, {}});
  EXPECT_THROW(builder.publish(), SunError);
}

/** A field projection must select a field declaration before publication. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsFieldWithoutDeclaration) {
  auto owner = builder.reserveDeclaration();
  TypeRecord nominal;
  nominal.kind = TypeKind::Nominal;
  nominal.declaration = owner;
  auto type = builder.internType(nominal);
  auto record = createRecord<ClassDeclarationRecord>();
  record.type = type;
  builder.defineDeclaration(owner, record);
  auto variable = builder.reserveDeclaration();
  auto slot = createRecord();
  slot.type = type;
  builder.defineDeclaration(variable, slot);
  auto storage = builder.reserveNode();
  builder.complete(
      storage,
      StorageNode{type, ValueCategory::Storage, {source, {}, {}}, variable});
  auto field = builder.reserveNode();
  builder.complete(
      field,
      FieldNode{
          integer, ValueCategory::Storage, {source, {}, {}}, storage, {}});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Computed values cannot be treated as assignable locations. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsLoadFromValue) {
  auto value = constant();
  auto load = builder.reserveNode();
  builder.complete(
      load, LoadNode{integer, ValueCategory::Value, {source, {}, {}}, value});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Duplicate persistent keys cannot silently change artifact ownership. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsDuplicatePersistentIdentity) {
  auto record = createRecord();
  auto key = sun::semantic_analysis::PersistentDeclarationId::original(
      std::string(64, 'a'), 1);
  auto first = builder.reserveDeclaration();
  auto second = builder.reserveDeclaration();
  builder.bindPersistentId(first, key);
  EXPECT_THROW(builder.bindPersistentId(second, key), SunError);
  builder.defineDeclaration(first, record);
  builder.defineDeclaration(second, record);
  EXPECT_NO_THROW(builder.publish());
}

/** Startup ordering is stored explicitly and does not depend on table order. */
TEST_F(Tooling_Frontend_SemanticStorage, PreservesInitializationOrder) {
  auto first = builder.reserveDeclaration();
  auto second = builder.reserveDeclaration();
  builder.defineDeclaration(first, createRecord());
  builder.defineDeclaration(second, createRecord());
  auto body = block();
  builder.addInitialization({second, body, {}});
  builder.addInitialization({first, body, {}});
  auto program = builder.publish();
  EXPECT_EQ(program->initializationOrder()[0].declaration, second);
  EXPECT_EQ(program->initializationOrder()[1].declaration, first);
}

/** Repeated global initialization cannot be published. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsDuplicateInitialization) {
  auto global = builder.reserveDeclaration();
  builder.defineDeclaration(global, createRecord());
  auto body = block();
  builder.addInitialization({global, body, {}});
  builder.addInitialization({global, body, {}});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Declaration ownership must remain a tree even when types are recursive. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsCyclicDeclarationOwnership) {
  auto first = builder.reserveDeclaration();
  auto second = builder.reserveDeclaration();
  auto record = createRecord();
  record.owner = second;
  builder.defineDeclaration(first, record);
  record.owner = first;
  builder.defineDeclaration(second, record);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Complete structural types reuse a canonical identity for specialization
 * keys. */
TEST_F(Tooling_Frontend_SemanticStorage, InternsEqualTypes) {
  auto record = builder.type(integer);
  EXPECT_EQ(builder.internType(record), integer);
  record.name = "i64";
  record.bitWidth = 64;
  EXPECT_NE(builder.internType(record), integer);
  EXPECT_NO_THROW(builder.publish());
}

/** A builder query returns a copy, so retained edits cannot change storage. */
TEST_F(Tooling_Frontend_SemanticStorage, BuilderQueriesAreDetached) {
  auto record = builder.type(integer);
  record.name = "changed";
  EXPECT_EQ(builder.type(integer).name, "i32");
}

/** Duplicate completion preserves the reservation and its dependent types. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsDuplicateTypes) {
  using sun::semantic_analysis::PersistentTypeId;
  auto duplicate = builder.reserveType();
  TypeRecord array;
  array.kind = TypeKind::Array;
  array.element = integer;
  array.dimensions = {4};
  const auto canonical = builder.internType(array);
  TypeRecord pointer;
  pointer.kind = TypeKind::Pointer;
  pointer.element = duplicate;
  const auto dependent = builder.internType(pointer);

  EXPECT_THROW(builder.complete(duplicate, array), SunError);
  EXPECT_EQ(builder.state(duplicate), RecordState::Reserved);
  EXPECT_EQ(builder.internType(array), canonical);
  EXPECT_EQ(builder.type(dependent).element, duplicate);
  EXPECT_FALSE(builder.type(dependent).persistentId);

  array.dimensions = {8};
  builder.complete(duplicate, array);
  auto unit = builder.publish();
  EXPECT_EQ(unit->types().getTypeRecord(dependent).persistentId,
            PersistentTypeId::pointer(
                PersistentTypeId::array(PersistentTypeId::primitive("i32"), {8}),
                false));
}

/** Calls must select either a direct declaration or an indirect callable. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsCallWithoutTarget) {
  TypeRecord type;
  type.kind = TypeKind::Function;
  type.result = voidType;
  auto signature = builder.internType(type);
  auto call = builder.reserveNode();
  builder.complete(
      call,
      CallNode{
          voidType, ValueCategory::Value, {source, {}, {}}, {}, signature});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Resolved calls must include all signature arguments. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsCallWithMissingArgument) {
  auto signature = builder.reserveType();
  TypeRecord type;
  type.kind = TypeKind::Function;
  type.result = voidType;
  type.parameters.push_back(integer);
  builder.complete(signature, type);
  auto callee = builder.reserveDeclaration();
  auto record = createRecord<FunctionDeclarationRecord>();
  record.type = signature;
  record.definition = DefinitionKind::Imported;
  builder.defineDeclaration(callee, record);
  auto call = builder.reserveNode();
  builder.complete(call, CallNode{voidType,
                                  ValueCategory::Value,
                                  {source, {}, {}},
                                  callee,
                                  signature,
                                  {},
                                  {}});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Global dependency checks reject a consumer scheduled before its producer. */
TEST_F(Tooling_Frontend_SemanticStorage,
       RejectsInitializationBeforeDependency) {
  auto first = builder.reserveDeclaration();
  auto second = builder.reserveDeclaration();
  builder.defineDeclaration(first, createRecord());
  builder.defineDeclaration(second, createRecord());
  auto body = block();
  builder.addInitialization({second, body, {first}});
  builder.addInitialization({first, body, {}});
  EXPECT_THROW(builder.publish(), SunError);
}

/** A structured body cannot contain itself as an evaluation child. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsCyclicEvaluationGraph) {
  auto body = builder.reserveNode();
  builder.complete(
      body,
      BlockNode{voidType, ValueCategory::Statement, {source, {}, {}}, {body}});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Loop-target back references do not make evaluation cyclic. */
TEST_F(Tooling_Frontend_SemanticStorage, PermitsStructuredLoopBackReference) {
  auto loop = builder.reserveNode();
  auto exit = builder.reserveNode();
  builder.complete(
      exit,
      LoopExitNode{voidType, ValueCategory::Statement, {source, {}, {}}, loop});
  builder.complete(loop, LoopNode{voidType,
                                  ValueCategory::Statement,
                                  {source, {}, {}},
                                  {},
                                  block({exit}),
                                  {}});
  auto program = builder.publish();
  EXPECT_TRUE(program->tree().children(exit).empty());
  EXPECT_EQ(program->tree().children(loop).size(), 1u);
}

/** Generic declarations can retain unresolved syntax without executable bodies.
 */
TEST_F(Tooling_Frontend_SemanticStorage,
       RetainsTemplateAndConcreteInstanceContext) {
  auto generic = builder.reserveDeclaration();
  auto record = createRecord<FunctionDeclarationRecord>();
  record.type = {};
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{templateSyntax(), {}};
  builder.defineDeclaration(generic, record);
  auto signature = builder.reserveType();
  TypeRecord type;
  type.kind = TypeKind::Function;
  type.result = voidType;
  builder.complete(signature, type);
  auto concrete = builder.reserveDeclaration();
  auto body = builder.reserveNode();
  builder.complete(
      body,
      BlockNode{voidType, ValueCategory::Statement, {source, concrete, {}}});
  record.generic.reset();
  record.type = signature;
  record.definition = DefinitionKind::Executable;
  record.specialization = Specialization{generic, {}, {integer}, std::nullopt};
  builder.finishFunctionConstruction(concrete, record, body);
  EXPECT_EQ(builder.findSpecialization(*record.specialization), concrete);
  auto emptyPack = *record.specialization;
  emptyPack.variadic = std::vector<TypeId>{};
  EXPECT_FALSE(builder.findSpecialization(emptyPack));
  auto program = builder.publish();
  EXPECT_EQ(program->tree().node(body).origin.instance, concrete);
  EXPECT_TRUE(program->declarations().isSpecialization(concrete));
  EXPECT_EQ(program->declarations().getSpecializationOrigin(concrete), generic);
}

/** Two declarations cannot publish the same concrete specialization. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsDuplicateSpecialization) {
  auto generic = builder.reserveDeclaration();
  auto record = createRecord<FunctionDeclarationRecord>();
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{templateSyntax(), {}};
  builder.defineDeclaration(generic, record);
  record = createFunction(integer);
  record.specialization = Specialization{generic, {}, {integer}, std::nullopt};
  builder.defineDeclaration(builder.reserveDeclaration(), record);
  builder.defineDeclaration(builder.reserveDeclaration(), record);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Program IDs are never reused, even after their storage is gone.
 */
TEST_F(Tooling_Frontend_SemanticStorage, DestroyedProgramIdsCannotBeReused) {
  TypeId stale;
  {
    SemanticUnitBuilder previous;
    stale = previous.internType(TypeRecord{});
    auto published = previous.publish();
  }
  EXPECT_EQ(stale.index(), integer.index());
  EXPECT_NE(stale, integer);
  auto program = builder.publish();
  EXPECT_THROW(program->types().getTypeRecord(stale), SunError);
}

/** Traversal follows operand order even when nodes were allocated differently.
 */
TEST_F(Tooling_Frontend_SemanticStorage, TreePreservesChildOrder) {
  auto first = constant();
  auto second = constant();
  auto body = block({second, first});
  auto program = builder.publish();
  EXPECT_EQ(program->tree().children(body),
            (std::vector<SemanticNodeId>{second, first}));
  EXPECT_TRUE(program->tree().children(first).empty());
}

/** Tree lookup and traversal reject IDs from another program. */
TEST_F(Tooling_Frontend_SemanticStorage, TreeRejectsForeignNodes) {
  SemanticUnitBuilder other;
  auto foreign = other.reserveNode();
  auto local = constant();
  EXPECT_EQ(foreign.index(), local.index());
  auto program = builder.publish();
  EXPECT_THROW(program->tree().node(foreign), SunError);
  EXPECT_THROW(program->tree().children(foreign), SunError);
}

/** Completing a node copies its concrete fields and shared metadata. */
TEST_F(Tooling_Frontend_SemanticStorage,
       ClonesConcreteNodeWithoutMutableAliases) {
  auto id = builder.reserveNode();
  ConstantNode input{integer, ValueCategory::Value, {source, {}, {}}, "42"};
  const SemanticNode& base = input;
  builder.complete(id, base);
  input.spelling = "changed";
  input.type = voidType;
  input.origin = {};
  auto program = builder.publish();
  const auto* constant =
      dynamic_cast<const ConstantNode*>(&program->tree().node(id));
  ASSERT_NE(constant, nullptr);
  EXPECT_EQ(constant->spelling, "42");
  EXPECT_EQ(constant->type, integer);
  EXPECT_EQ(constant->origin.syntax, source);
}

/** Child lists in stored nodes do not share the caller's vector storage. */
TEST_F(Tooling_Frontend_SemanticStorage, ClonesNodeChildren) {
  auto value = constant();
  auto id = builder.reserveNode();
  BlockNode input{
      voidType, ValueCategory::Statement, {source, {}, {}}, {value}};
  builder.complete(id, input);
  auto program = builder.publish();
  input.operations.clear();
  EXPECT_EQ(program->tree().children(id), std::vector<SemanticNodeId>{value});
}

/** An explicit walk selects handlers by kind and follows block operands. */
TEST_F(Tooling_Frontend_SemanticStorage, WalksTreeByNodeKind) {
  auto value = constant();
  auto body = block({value});
  auto program = builder.publish();
  std::vector<SemanticNodeId> visited;
  const auto walk = [&](const auto& self, SemanticNodeId id) -> void {
    visited.push_back(id);
    const auto& node = program->tree().node(id);
    switch (node.kind()) {
      case SemanticNodeKind::Constant:
        EXPECT_EQ(static_cast<const ConstantNode&>(node).spelling, "1");
        break;
      case SemanticNodeKind::Block:
        for (auto child : static_cast<const BlockNode&>(node).operations) {
          self(self, child);
        }
        break;
      default:
        ADD_FAILURE() << "Unexpected node kind";
    }
  };
  walk(walk, body);
  EXPECT_EQ(visited, (std::vector<SemanticNodeId>{body, value}));
}

/** An ordinary top-level function is not a constructor for a primitive type. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsUnownedConstructor) {
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = integer;
  auto function = createRecord<FunctionDeclarationRecord>();
  function.definition = DefinitionKind::Imported;
  function.type = builder.internType(signature);
  auto callee = builder.reserveDeclaration();
  builder.defineDeclaration(callee, function);
  builder.complete(
      builder.reserveNode(),
      ConstructNode{integer, ValueCategory::Value, {source, {}, {}}, callee});
  EXPECT_THROW(builder.publish(), SunError);
}

/** A closure's type must identify the signature of its selected function. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsClosureWithWrongSignature) {
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = integer;
  auto function = createRecord<FunctionDeclarationRecord>();
  function.definition = DefinitionKind::Imported;
  function.type = builder.internType(signature);
  auto callee = builder.reserveDeclaration();
  builder.defineDeclaration(callee, function);
  signature.result = voidType;
  auto wrongSignature = builder.internType(signature);
  builder.complete(
      builder.reserveNode(),
      ClosureNode{
          wrongSignature, ValueCategory::Value, {source, {}, {}}, callee});
  EXPECT_THROW(builder.publish(), SunError);
}

/** An instance must have the same declaration role as its generic origin. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsSpecializationOfAnotherKind) {
  auto generic = builder.reserveDeclaration();
  auto record = createRecord<FunctionDeclarationRecord>();
  record.type = {};
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{templateSyntax(), {}};
  builder.defineDeclaration(generic, record);
  auto instanceId = builder.reserveDeclaration();
  TypeRecord nominal;
  nominal.kind = TypeKind::Nominal;
  nominal.declaration = instanceId;
  auto instance = createRecord<ClassDeclarationRecord>();
  instance.type = builder.internType(nominal);
  instance.specialization =
      Specialization{generic, {}, {integer}, std::nullopt};
  builder.defineDeclaration(instanceId, instance);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Constructors owned by a nominal declaration remain valid call targets. */
TEST_F(Tooling_Frontend_SemanticStorage, AcceptsOwnedConstructor) {
  auto owner = builder.reserveDeclaration();
  auto constructor = builder.reserveDeclaration();
  auto nominal = builder.reserveType();
  TypeRecord type;
  type.kind = TypeKind::Nominal;
  type.declaration = owner;
  builder.complete(nominal, type);
  auto record = createRecord<ClassDeclarationRecord>();
  record.type = nominal;
  builder.defineDeclaration(owner, record);
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = voidType;
  TypeRecord receiverType;
  receiverType.kind = TypeKind::Reference;
  receiverType.element = nominal;
  receiverType.isMutable = true;
  signature.receiver = builder.internType(receiverType);
  auto receiver = builder.reserveDeclaration();
  auto parameter = createRecord<ParameterDeclarationRecord>();
  parameter.owner = constructor;
  parameter.type = signature.receiver;
  builder.defineDeclaration(receiver, parameter);
  auto callableRecord = createRecord<FunctionDeclarationRecord>();
  callableRecord.owner = owner;
  callableRecord.receiver = receiver;
  callableRecord.type = builder.internType(signature);
  callableRecord.definition = DefinitionKind::Imported;
  builder.defineDeclaration(constructor, callableRecord);
  builder.complete(
      builder.reserveNode(),
      ConstructNode{
          nominal, ValueCategory::Value, {source, {}, {}}, constructor});
  EXPECT_NO_THROW(builder.publish());
}

/** A closure retains the resolved signature of its selected function. */
TEST_F(Tooling_Frontend_SemanticStorage, AcceptsClosureWithMatchingSignature) {
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = integer;
  auto function = createRecord<FunctionDeclarationRecord>();
  function.definition = DefinitionKind::Imported;
  function.type = builder.internType(signature);
  auto callee = builder.reserveDeclaration();
  builder.defineDeclaration(callee, function);
  builder.complete(
      builder.reserveNode(),
      ClosureNode{
          function.type, ValueCategory::Value, {source, {}, {}}, callee});
  EXPECT_NO_THROW(builder.publish());
}

/** A generic origin must be a separate declaration from its instance. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsSelfSpecialization) {
  auto generic = builder.reserveDeclaration();
  auto record = createRecord<FunctionDeclarationRecord>();
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{templateSyntax(), {}};
  record.specialization = Specialization{generic, {}, {integer}, std::nullopt};
  builder.defineDeclaration(generic, record);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Structural traversal omits absent optional branches without reordering
 * operands. */
TEST_F(Tooling_Frontend_SemanticStorage, TraversalOmitsAbsentOptionalChildren) {
  auto condition = builder.reserveNode();
  auto thenBlock = builder.reserveNode();
  BranchNode branch{voidType,
                    ValueCategory::Statement,
                    {source, {}, {}},
                    condition,
                    thenBlock};
  EXPECT_EQ(branch.children(),
            (std::vector<SemanticNodeId>{condition, thenBlock}));
  ReturnNode emptyReturn{voidType, ValueCategory::Statement, {source, {}, {}}};
  EXPECT_TRUE(emptyReturn.children().empty());
}

/** Same-kind IDs compare both program identity and table position. */
TEST(Tooling_Frontend_RecordIds, ConcreteIdsCompareProgramAndIndex) {
  auto program = createProgramId();
  TypeId type{program, 1};
  EXPECT_EQ(type, (TypeId{program, 1}));
  EXPECT_NE(type, (TypeId{program, 2}));
  EXPECT_NE(type, (TypeId{createProgramId(), 1}));
}

/** A public ID constructor cannot bypass bounds checks on table access. */
TEST(Tooling_Frontend_RecordIds, ConcreteIdsRejectOutOfRangeIndices) {
  auto program = createProgramId();
  EXPECT_EQ((TypeId{program, 1}).checkedIndex(program, 1), 0u);
  EXPECT_THROW((TypeId{program, 2}).checkedIndex(program, 1), SunError);
  EXPECT_THROW((TypeId{program, 0}).checkedIndex(program, 1), SunError);
}

/** A nonzero index alone does not identify a record without a program. */
TEST(Tooling_Frontend_RecordIds, ConcreteIdsRejectAbsentPrograms) {
  TypeId type{0, 1};
  EXPECT_FALSE(type);
  EXPECT_THROW(type.checkedIndex(0, 1), SunError);
}

/** Default construction leaves both parts of each record ID unassigned. */
TEST(Tooling_Frontend_RecordIds, DefaultIdsAreAbsent) {
  TypeId type;
  SemanticNodeId node;
  DeclarationId declaration;
  SyntaxId syntax;
  EXPECT_FALSE(type);
  EXPECT_FALSE(node);
  EXPECT_FALSE(declaration);
  EXPECT_FALSE(syntax);
  EXPECT_EQ(type, TypeId{});
}

/** Concurrent program creation cannot allocate duplicate or unassigned IDs. */
TEST(Tooling_Frontend_RecordIds, ProgramIdsAreUniqueAcrossThreads) {
  std::promise<void> start;
  auto ready = start.get_future().share();
  const auto allocate = [&] {
    ready.wait();
    std::vector<ProgramId> ids;
    for (size_t i = 0; i < 64; ++i) {
      ids.push_back(createProgramId());
    }
    return ids;
  };
  auto first = std::async(std::launch::async, allocate);
  auto second = std::async(std::launch::async, allocate);
  start.set_value();
  std::set<ProgramId> unique;
  for (const auto& batch : {first.get(), second.get()}) {
    for (auto id : batch) {
      EXPECT_NE(id, 0u);
      EXPECT_TRUE(unique.insert(id).second);
    }
  }
}

/** Recursive instances are discoverable before their bodies or enclosing
 * instance finish. */
TEST_F(Tooling_Frontend_SemanticStorage, ReusesReservedSpecializations) {
  auto generic = genericFunction();
  Specialization key{generic, {}, {integer}, std::nullopt};
  auto instance = builder.reserveSpecialization(key);
  EXPECT_EQ(builder.state(instance), RecordState::Reserved);
  EXPECT_EQ(builder.findSpecialization(key), instance);
  EXPECT_EQ(builder.reserveSpecialization(key), instance);
  auto nestedKey = key;
  nestedKey.enclosing = instance;
  auto nested = builder.reserveSpecialization(nestedKey);
  EXPECT_NE(nested, instance);
  auto record = createFunction(integer);
  record.specialization = key;
  builder.defineDeclaration(instance, record);
  record.specialization = nestedKey;
  builder.defineDeclaration(nested, record);
  EXPECT_EQ(builder.findSpecialization(key), instance);
  EXPECT_NO_THROW(builder.publish());
}

/** A failed recursive instance retains its identity and cannot publish or
 * restart. */
TEST_F(Tooling_Frontend_SemanticStorage,
       FailedSpecializationRemainsDiscoverable) {
  Specialization key{genericFunction(), {}, {integer}, std::nullopt};
  auto instance = builder.reserveSpecialization(key);
  builder.fail(instance);
  EXPECT_EQ(builder.reserveSpecialization(key), instance);
  EXPECT_EQ(builder.state(instance), RecordState::Failed);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Completion cannot overwrite the key used by recursive references. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsChangedReservationKey) {
  Specialization key{genericFunction(), {}, {integer}, std::nullopt};
  auto instance = builder.reserveSpecialization(key);
  auto record = createFunction(integer);
  record.specialization = key;
  record.specialization->variadic.emplace();
  EXPECT_THROW(builder.defineDeclaration(instance, record), SunError);
  EXPECT_EQ(builder.state(instance), RecordState::Reserved);
  record.specialization = key;
  builder.defineDeclaration(instance, record);
  EXPECT_NO_THROW(builder.publish());
}

/** Absent packs and resolved empty packs reserve distinct concrete instances.
 */
TEST_F(Tooling_Frontend_SemanticStorage, ReservationsDistinguishEmptyPacks) {
  Specialization key{genericFunction(), {}, {integer}, std::nullopt};
  auto absent = builder.reserveSpecialization(key);
  auto record = createFunction(integer);
  record.specialization = key;
  builder.defineDeclaration(absent, record);
  key.variadic.emplace();
  auto empty = builder.reserveSpecialization(key);
  EXPECT_NE(absent, empty);
  record.specialization = key;
  builder.defineDeclaration(empty, record);
  EXPECT_NO_THROW(builder.publish());
}

/** A reservation validates nested IDs before allocating any instance. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsForeignReservationArgument) {
  SemanticUnitBuilder other;
  Specialization key{
      genericFunction(), {}, {other.reserveType()}, std::nullopt};
  EXPECT_THROW(builder.reserveSpecialization(key), SunError);
  EXPECT_NO_THROW(builder.publish());
}

/** Nonempty arbitrary bytes are not retained Moon syntax. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsMalformedTemplateBytes) {
  auto record = createRecord<FunctionDeclarationRecord>();
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{"invalid protobuf", {}};
  builder.defineDeclaration(builder.reserveDeclaration(), record);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Valid wire syntax must describe the declaration retaining it. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsTemplateOfWrongSyntaxKind) {
  auto record = createRecord<ClassDeclarationRecord>();
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{templateSyntax(), {}};
  builder.defineDeclaration(builder.reserveDeclaration(), record);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Display names and supplied persistent IDs cannot split canonical types. */
TEST_F(Tooling_Frontend_SemanticStorage, TypeIdentityIgnoresMetadata) {
  auto description = builder.type(integer);
  description.name = "IntegerAlias";
  description.persistentId =
      sun::semantic_analysis::PersistentTypeId::primitive("i64");
  EXPECT_EQ(builder.internType(description), integer);
  EXPECT_NO_THROW(builder.publish());
}

/** New type descriptions preserve the existing structural artifact encoding. */
TEST_F(Tooling_Frontend_SemanticStorage, PersistentTypesMatchFrontendEncoding) {
  using sun::types::Types;
  sun::semantic_analysis::DeclarationRegistry registry;
  std::vector<std::pair<TypeId, sun::types::TypePtr>> cases;
  cases.emplace_back(integer, Types::Int32());
  cases.emplace_back(voidType, Types::Void());
  TypeRecord type;
  type.kind = TypeKind::Float;
  type.bitWidth = 64;
  cases.emplace_back(builder.internType(type), Types::Float64());
  type = {};
  type.kind = TypeKind::Reference;
  type.element = integer;
  type.isMutable = true;
  cases.emplace_back(builder.internType(type),
                     Types::Reference(Types::Int32(), true));
  type = {};
  type.kind = TypeKind::Array;
  type.element = integer;
  cases.emplace_back(builder.internType(type),
                     Types::Array(Types::Int32(), {}));
  type.dimensions = {2, 3};
  cases.emplace_back(builder.internType(type),
                     Types::Array(Types::Int32(), {2, 3}));
  type = {};
  type.kind = TypeKind::StaticPointer;
  type.element = integer;
  cases.emplace_back(builder.internType(type),
                     Types::StaticPointer(Types::Int32()));
  type = {};
  type.kind = TypeKind::Lambda;
  type.result = integer;
  type.parameters = {integer};
  type.canThrow = true;
  type.requiresUnsafe = true;
  type.hasRefEnvironment = true;
  auto lambda = std::make_shared<sun::types::LambdaType>(
      Types::Int32(), std::vector<sun::types::TypePtr>{Types::Int32()}, true,
      true);
  lambda->setHasRefCaptures(true);
  cases.emplace_back(builder.internType(type), lambda);
  auto program = builder.publish();
  for (const auto& [id, old] : cases) {
    EXPECT_EQ(
        program->persistentId(id),
        sun::semantic_analysis::PersistentTypeId::fromType(*old, registry));
  }
}

/** Lifetime use metadata remains declaration-local and does not split type
 * identity. */
TEST_F(Tooling_Frontend_SemanticStorage,
       RetainsLifetimeContractsOutsideTypeIdentity) {
  auto callable = builder.reserveDeclaration();
  auto lifetime = builder.reserveDeclaration();
  auto parameter = createRecord<LifetimeParameterDeclarationRecord>();
  parameter.owner = callable;
  builder.defineDeclaration(lifetime, parameter);
  auto record = createFunction(integer);
  record.lifetimeParameters = {lifetime};
  record.lifetimes.lifetime = {LifetimeKind::Parameter, lifetime};
  builder.defineDeclaration(callable, record);
  auto program = builder.publish();
  EXPECT_EQ(program->declarations()
                .getDefinedRecord(callable)
                .getLifetimes()
                .lifetime.parameter,
            lifetime);
}

/** Ordinary variables cannot be used as lifetime parameters. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsInvalidLifetimeParameter) {
  auto local = builder.reserveDeclaration();
  builder.defineDeclaration(local, createRecord());
  auto record = createFunction(integer);
  record.lifetimes.lifetime = {LifetimeKind::Parameter, local};
  builder.defineDeclaration(builder.reserveDeclaration(), record);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Floating constants retain a NaN payload without passing through a host
 * float. */
TEST_F(Tooling_Frontend_SemanticStorage, RetainsExactFloatBits) {
  TypeRecord type;
  type.kind = TypeKind::Float;
  type.bitWidth = 64;
  auto floating = builder.internType(type);
  ConstantNode node{floating, ValueCategory::Value, {source, {}, {}}};
  node.constantEvalResult = ConstantEvalResult{
      floating, ConstantEvalResultKind::Float, 0x7ff8000000000042};
  auto id = builder.reserveNode();
  builder.complete(id, node);
  node.constantEvalResult->bits = 0;
  auto program = builder.publish();
  EXPECT_EQ(static_cast<const ConstantNode&>(program->tree().node(id))
                .constantEvalResult->bits,
            0x7ff8000000000042u);
}

/** Exact scalar values cannot silently truncate excess bits. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsOversizedConstantEvalResult) {
  ConstantNode node{integer, ValueCategory::Value, {source, {}, {}}};
  node.constantEvalResult = ConstantEvalResult{
      integer, ConstantEvalResultKind::Integer, uint64_t{1} << 32};
  builder.complete(builder.reserveNode(), node);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Nested constant arrays retain typed rows and source-order element values. */
TEST_F(Tooling_Frontend_SemanticStorage,
       RetainsMultidimensionalConstantEvalResult) {
  TypeRecord type;
  type.kind = TypeKind::Array;
  type.element = integer;
  type.dimensions = {2};
  auto rowType = builder.internType(type);
  type.dimensions = {1, 2};
  auto matrixType = builder.internType(type);
  ConstantEvalResult row{rowType, ConstantEvalResultKind::Array};
  row.elements = {{integer, ConstantEvalResultKind::Integer, 1},
                  {integer, ConstantEvalResultKind::Integer, 2}};
  ConstantEvalResult matrix{matrixType, ConstantEvalResultKind::Array};
  matrix.elements = {row};
  auto global = builder.reserveDeclaration();
  auto record = createRecord();
  record.type = matrixType;
  builder.defineDeclaration(global, record);
  Initialization initialization{global, {}, {}};
  initialization.constantEvalResult = matrix;
  initialization.isConst = true;
  builder.addInitialization(initialization);
  initialization.constantEvalResult->elements.clear();
  auto program = builder.publish();
  EXPECT_EQ(program->initializationOrder()
                .front()
                .constantEvalResult->elements.front()
                .elements.back()
                .bits,
            2u);
}

/** A declared array extent must agree with the stored number of elements. */
TEST_F(Tooling_Frontend_SemanticStorage,
       RejectsConstantEvalResultShapeMismatch) {
  TypeRecord type;
  type.kind = TypeKind::Array;
  type.element = integer;
  type.dimensions = {2};
  auto array = builder.internType(type);
  ConstantNode node{array, ValueCategory::Value, {source, {}, {}}};
  node.constantEvalResult =
      ConstantEvalResult{array, ConstantEvalResultKind::Array};
  node.constantEvalResult->elements = {
      {integer, ConstantEvalResultKind::Integer, 1}};
  builder.complete(builder.reserveNode(), node);
  EXPECT_THROW(builder.publish(), SunError);
}

/** An indirect call evaluates its selected callable before its converted
 * arguments. */
TEST_F(Tooling_Frontend_SemanticStorage, RetainsIndirectCallEvaluationOrder) {
  auto record = createFunction(integer, {integer});
  auto functionId = builder.reserveDeclaration();
  builder.defineDeclaration(functionId, record);
  auto callable = builder.reserveNode();
  builder.complete(
      callable,
      ClosureNode{
          record.type, ValueCategory::Value, {source, {}, {}}, functionId});
  auto argument = constant();
  CallNode call{integer, ValueCategory::Value, {source, {}, {}},
                {},      record.type,          {argument}};
  call.callable = callable;
  auto id = builder.reserveNode();
  builder.complete(id, call);
  auto program = builder.publish();
  EXPECT_EQ(program->tree().children(id),
            (std::vector<SemanticNodeId>{callable, argument}));
}

/** Supplies a resolved optional payload enum for pattern and protocol tests. */
class Tooling_Frontend_SemanticRepresentation
    : public Tooling_Frontend_SemanticStorage {
 protected:
  TypeId option;
  DeclarationId some, none;

  /** Build a nominal enum with a negative payload tag and a distinct empty
   * case. */
  void SetUp() override {
    Tooling_Frontend_SemanticStorage::SetUp();
    auto owner = builder.reserveDeclaration();
    option = builder.reserveType();
    some = builder.reserveDeclaration();
    none = builder.reserveDeclaration();
    TypeRecord type;
    type.kind = TypeKind::Nominal;
    type.declaration = owner;
    type.members = {some, none};
    builder.complete(option, type);
    auto record = createRecord<EnumDeclarationRecord>();
    record.type = option;
    record.underlyingType = integer;
    builder.defineDeclaration(owner, record);
    auto variant = createRecord<VariantDeclarationRecord>();
    variant.type = option;
    variant.owner = owner;
    variant.variantTag = -7;
    variant.payloadTypes = {integer};
    builder.defineDeclaration(some, variant);
    variant.variantTag = 0;
    variant.payloadTypes.clear();
    builder.defineDeclaration(none, variant);
  }

  /** Create a loaded enum discriminant with no dependence on executable syntax.
   */
  SemanticNodeId discriminant() {
    auto declaration = builder.reserveDeclaration();
    auto record = createRecord();
    record.type = option;
    builder.defineDeclaration(declaration, record);
    auto storage = builder.reserveNode();
    builder.complete(
        storage,
        StorageNode{
            option, ValueCategory::Storage, {source, {}, {}}, declaration});
    auto value = builder.reserveNode();
    builder.complete(
        value,
        LoadNode{option, ValueCategory::Value, {source, {}, {}}, storage});
    return value;
  }

  /** Describe a variant pattern with its explicitly selected payload
   * projection. */
  MatchArm payloadArm() {
    auto binding = builder.reserveDeclaration();
    auto record = createRecord<BindingDeclarationRecord>();
    builder.defineDeclaration(binding, record);
    MatchArm arm{{}, block()};
    arm.kind = PatternKind::Variant;
    arm.origin = {source, {}, {}};
    arm.variants = {some};
    arm.bindings = {{binding, 0, integer, {source, {}, {}}}};
    return arm;
  }

  /** Build a complete iteration protocol, optionally through a separate
   * factory. */
  IterateNode iteration(bool withFactory) {
    auto owner = builder.reserveDeclaration();
    auto container = builder.reserveType();
    auto iteratorOwner = withFactory ? builder.reserveDeclaration() : owner;
    auto iterator = withFactory ? builder.reserveType() : container;
    auto next = builder.reserveDeclaration();
    auto factory = withFactory ? builder.reserveDeclaration() : DeclarationId{};
    TypeRecord type;
    type.kind = TypeKind::Nominal;
    type.declaration = owner;
    builder.complete(container, type);
    auto record = createRecord<ClassDeclarationRecord>();
    record.type = container;
    builder.defineDeclaration(owner, record);
    if (withFactory) {
      type.declaration = iteratorOwner;
      builder.complete(iterator, type);
      record.type = iterator;
      builder.defineDeclaration(iteratorOwner, record);
      auto factoryRecord = createFunction(iterator);
      factoryRecord.owner = owner;
      builder.defineDeclaration(factory, factoryRecord);
    }
    type = {};
    type.kind = TypeKind::Reference;
    type.element = container;
    type.isMutable = true;
    TypeRecord signature;
    signature.kind = TypeKind::Function;
    signature.result = option;
    signature.receiver = builder.internType(type);
    const auto receiver = builder.reserveDeclaration();
    auto receiverRecord = createRecord<ParameterDeclarationRecord>();
    receiverRecord.owner = next;
    receiverRecord.type = signature.receiver;
    builder.defineDeclaration(receiver, receiverRecord);
    auto nextRecord = createRecord<FunctionDeclarationRecord>();
    nextRecord.definition = DefinitionKind::Imported;
    nextRecord.type = builder.internType(signature);
    nextRecord.receiver = receiver;
    nextRecord.owner = iteratorOwner;
    builder.defineDeclaration(next, nextRecord);
    auto storageDeclaration = builder.reserveDeclaration();
    auto storageRecord = createRecord();
    storageRecord.type = container;
    builder.defineDeclaration(storageDeclaration, storageRecord);
    auto storage = builder.reserveNode();
    builder.complete(storage, StorageNode{container,
                                          ValueCategory::Storage,
                                          {source, {}, {}},
                                          storageDeclaration});
    auto binding = builder.reserveDeclaration();
    auto bindingRecord = createRecord<BindingDeclarationRecord>();
    builder.defineDeclaration(binding, bindingRecord);
    return IterateNode{voidType,
                       ValueCategory::Statement,
                       {source, {}, {}},
                       storage,
                       block(),
                       binding,
                       {factory, next, iterator, option, some, none}};
  }
};

/** Variant patterns retain negative tags, payload positions and wildcard arm
 * order. */
TEST_F(Tooling_Frontend_SemanticRepresentation, RetainsResolvedVariantPattern) {
  auto arm = payloadArm();
  auto body = arm.body;
  MatchArm wildcard{{}, block()};
  wildcard.kind = PatternKind::Wildcard;
  wildcard.origin = {source, {}, {}};
  auto value = discriminant();
  auto id = builder.reserveNode();
  builder.complete(id, MatchNode{voidType,
                                 ValueCategory::Statement,
                                 {source, {}, {}},
                                 value,
                                 {arm, wildcard}});
  auto program = builder.publish();
  EXPECT_EQ(program->declarations()
                .getDefinedRecord<VariantDeclarationRecord>(some)
                .variantTag,
            -7);
  EXPECT_EQ(program->tree().children(id),
            (std::vector<SemanticNodeId>{value, body, wildcard.body}));
}

/** Payload projection indices are checked against the selected variant. */
TEST_F(Tooling_Frontend_SemanticRepresentation,
       RejectsInvalidPayloadProjection) {
  auto arm = payloadArm();
  arm.bindings.front().payloadIndex = 1;
  builder.complete(builder.reserveNode(), MatchNode{voidType,
                                                    ValueCategory::Statement,
                                                    {source, {}, {}},
                                                    discriminant(),
                                                    {arm}});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Typed payload patterns must bind references rather than copy payload values.
 */
TEST_F(Tooling_Frontend_SemanticRepresentation,
       RejectsTypedPatternWithoutBorrow) {
  auto arm = payloadArm();
  arm.kind = PatternKind::Type;
  arm.bindingType = integer;
  builder.complete(builder.reserveNode(), MatchNode{voidType,
                                                    ValueCategory::Statement,
                                                    {source, {}, {}},
                                                    discriminant(),
                                                    {arm}});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Direct iterators keep an absent factory and the resolved next/result
 * protocol. */
TEST_F(Tooling_Frontend_SemanticRepresentation, RetainsDirectIterator) {
  auto node = iteration(false);
  auto id = builder.reserveNode();
  builder.complete(id, node);
  auto program = builder.publish();
  const auto& stored =
      static_cast<const IterateNode&>(program->tree().node(id));
  EXPECT_FALSE(stored.protocol.factory);
  EXPECT_EQ(program->tree().children(id),
            (std::vector<SemanticNodeId>{node.iterable, node.body}));
}

/** Iterable factories may select a separate iterator class. */
TEST_F(Tooling_Frontend_SemanticRepresentation, RetainsIteratorFactory) {
  auto node = iteration(true);
  auto id = builder.reserveNode();
  builder.complete(id, node);
  auto program = builder.publish();
  EXPECT_TRUE(static_cast<const IterateNode&>(program->tree().node(id))
                  .protocol.factory);
}

/** The iterator's yielded payload must agree with its resolved loop binding. */
TEST_F(Tooling_Frontend_SemanticRepresentation,
       RejectsIteratorBindingMismatch) {
  auto node = iteration(false);
  auto record = createRecord<BindingDeclarationRecord>();
  record.type = voidType;
  node.binding = builder.reserveDeclaration();
  builder.defineDeclaration(node.binding, record);
  builder.complete(builder.reserveNode(), node);
  EXPECT_THROW(builder.publish(), SunError);
}

/** A payload-free result case cannot be used as the yielded case. */
TEST_F(Tooling_Frontend_SemanticRepresentation,
       RejectsIteratorVariantMismatch) {
  auto node = iteration(false);
  std::swap(node.protocol.someVariant, node.protocol.noneVariant);
  builder.complete(builder.reserveNode(), node);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Closure environments preserve captured storage and explicit borrow mode. */
TEST_F(Tooling_Frontend_SemanticStorage, RetainsBorrowedClosureEnvironment) {
  auto local = builder.reserveDeclaration();
  builder.defineDeclaration(local, createRecord());
  auto storage = builder.reserveNode();
  builder.complete(
      storage,
      StorageNode{integer, ValueCategory::Storage, {source, {}, {}}, local});
  TypeRecord reference;
  reference.kind = TypeKind::Reference;
  reference.element = integer;
  auto borrowed = builder.internType(reference);
  TypeRecord signature;
  signature.kind = TypeKind::Lambda;
  signature.result = integer;
  signature.hasRefEnvironment = true;
  auto record = createFunction(integer);
  record.type = builder.internType(signature);
  record.captures = {{local, borrowed}};
  auto function = builder.reserveDeclaration();
  builder.defineDeclaration(function, record);
  ClosureNode node{record.type,
                   ValueCategory::Value,
                   {source, {}, {}},
                   function,
                   {{local, storage, CaptureMode::Borrow}}};
  auto id = builder.reserveNode();
  builder.complete(id, node);
  auto program = builder.publish();
  EXPECT_EQ(program->tree().children(id),
            (std::vector<SemanticNodeId>{storage}));
  EXPECT_EQ(program->declarations()
                .getDefinedRecord<CallableDeclarationRecord>(function)
                .captures.front()
                .type,
            borrowed);
}

/** Closure creation must supply the environment its selected function expects.
 */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsMissingClosureCapture) {
  auto local = builder.reserveDeclaration();
  builder.defineDeclaration(local, createRecord());
  auto record = createFunction(integer);
  auto signature = builder.type(record.type);
  signature.kind = TypeKind::Lambda;
  record.type = builder.internType(signature);
  record.captures = {{local, integer}};
  auto function = builder.reserveDeclaration();
  builder.defineDeclaration(function, record);
  builder.complete(
      builder.reserveNode(),
      ClosureNode{
          record.type, ValueCategory::Value, {source, {}, {}}, function});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Nested specializations retain the established enclosing-instance and pack
 * spelling. */
TEST_F(Tooling_Frontend_SemanticStorage,
       PersistentSpecializationsPreserveExistingKeys) {
  using sun::semantic_analysis::PersistentDeclarationId;
  using sun::semantic_analysis::PersistentTypeId;
  auto generic = builder.reserveDeclaration();
  auto record = createRecord<FunctionDeclarationRecord>();
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{templateSyntax(), {}};
  auto origin = PersistentDeclarationId::original(std::string(64, 'a'), 1);
  builder.bindPersistentId(generic, origin);
  builder.defineDeclaration(generic, record);
  Specialization key{generic, {}, {integer}, std::nullopt};
  auto outer = builder.reserveSpecialization(key);
  record = createFunction(integer);
  record.specialization = key;
  builder.defineDeclaration(outer, record);
  key.enclosing = outer;
  key.variadic.emplace();
  auto nested = builder.reserveSpecialization(key);
  record.specialization = key;
  builder.defineDeclaration(nested, record);
  auto program = builder.publish();
  auto integerKey = PersistentTypeId::primitive("i32");
  auto outerKey = PersistentDeclarationId::specialization(origin, {integerKey});
  auto nestedKey = PersistentDeclarationId::specialization(
      PersistentDeclarationId::inInstance(origin, outerKey), {integerKey},
      std::vector<PersistentTypeId>{});
  EXPECT_EQ(program->persistentId(outer), outerKey);
  EXPECT_EQ(program->persistentId(nested), nestedKey);
}

/** A nested expression cannot omit a required operand in retained syntax. */
TEST_F(Tooling_Frontend_SemanticStorage,
       RejectsIncompleteNestedTemplateSyntax) {
  sun::proto::ast::ASTNode syntax;
  ASSERT_TRUE(syntax.ParseFromString(templateSyntax()));
  syntax.mutable_function_def()
      ->mutable_body()
      ->add_body()
      ->mutable_binary_expr();
  auto record = createRecord<FunctionDeclarationRecord>();
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{syntax.SerializeAsString(), {}};
  builder.defineDeclaration(builder.reserveDeclaration(), record);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Catch-all handlers and rethrows retain their intentionally absent operands.
 */
TEST_F(Tooling_Frontend_SemanticStorage, RetainsCatchAllAndRethrowSyntax) {
  sun::proto::ast::ASTNode syntax;
  ASSERT_TRUE(syntax.ParseFromString(templateSyntax()));
  auto* statement = syntax.mutable_function_def()
                        ->mutable_body()
                        ->add_body()
                        ->mutable_native_try_catch();
  statement->mutable_body()->mutable_block_expr();
  statement->add_handlers()->mutable_body()->mutable_native_throw();
  auto record = createRecord<FunctionDeclarationRecord>();
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{syntax.SerializeAsString(), {}};
  builder.defineDeclaration(builder.reserveDeclaration(), record);
  EXPECT_NO_THROW(builder.publish());
}

/** Recursive nominal declarations are allowed, but recursive structural types
 * are not. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsStructuralTypeCycle) {
  auto id = builder.reserveType();
  TypeRecord type;
  type.kind = TypeKind::Reference;
  type.element = id;
  builder.complete(id, type);
  EXPECT_THROW(builder.publish(), SunError);
}

/** String values preserve embedded zero bytes independently of target layout.
 */
TEST_F(Tooling_Frontend_SemanticStorage, RetainsStringConstantBytes) {
  TypeRecord type;
  type.kind = TypeKind::Integer;
  type.bitWidth = 8;
  auto byte = builder.internType(type);
  type = {};
  type.kind = TypeKind::StaticPointer;
  type.element = byte;
  auto string = builder.internType(type);
  ConstantNode node{string, ValueCategory::Value, {source, {}, {}}};
  node.constantEvalResult =
      ConstantEvalResult{string, ConstantEvalResultKind::String};
  node.constantEvalResult->text = std::string("a\0b", 3);
  auto id = builder.reserveNode();
  builder.complete(id, node);
  auto program = builder.publish();
  EXPECT_EQ(static_cast<const ConstantNode&>(program->tree().node(id))
                .constantEvalResult->text,
            std::string("a\0b", 3));
}

/** Imported constant globals can retain values without requesting startup code.
 */
TEST_F(Tooling_Frontend_SemanticStorage, RetainsImportedConstantEvalResult) {
  auto global = builder.reserveDeclaration();
  auto record = createRecord();
  record.definition = DefinitionKind::Imported;
  builder.defineDeclaration(global, record);
  Initialization initialization{global, {}, {}};
  initialization.constantEvalResult =
      ConstantEvalResult{integer, ConstantEvalResultKind::Integer, 42};
  builder.addInitialization(initialization);
  EXPECT_NO_THROW(builder.publish());
}

/** Enum construction selects its variant and converts payloads before
 * publication. */
TEST_F(Tooling_Frontend_SemanticRepresentation,
       RetainsEnumPayloadConstruction) {
  auto value = constant();
  ConstructNode node{
      option, ValueCategory::Value, {source, {}, {}}, {}, {value}};
  node.variant = some;
  auto id = builder.reserveNode();
  builder.complete(id, node);
  auto program = builder.publish();
  EXPECT_EQ(static_cast<const ConstructNode&>(program->tree().node(id)).variant,
            some);
  EXPECT_EQ(program->tree().children(id), (std::vector<SemanticNodeId>{value}));
}

/** A selected payload variant cannot publish an omitted payload. */
TEST_F(Tooling_Frontend_SemanticRepresentation, RejectsMissingEnumPayload) {
  ConstructNode node{option, ValueCategory::Value, {source, {}, {}}};
  node.variant = some;
  builder.complete(builder.reserveNode(), node);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Field literals retain evaluation order even when it differs from member
 * order. */
TEST_F(Tooling_Frontend_SemanticStorage, RetainsFieldConstructionOrder) {
  auto owner = builder.reserveDeclaration();
  auto first = builder.reserveDeclaration();
  auto second = builder.reserveDeclaration();
  auto nominal = builder.reserveType();
  TypeRecord type;
  type.kind = TypeKind::Nominal;
  type.declaration = owner;
  builder.complete(nominal, type);
  auto record = createRecord<ClassDeclarationRecord>();
  record.type = nominal;
  record.fields = {first, second};
  builder.defineDeclaration(owner, record);
  auto fieldRecord = createRecord<FieldDeclarationRecord>();
  fieldRecord.owner = owner;
  builder.defineDeclaration(first, fieldRecord);
  builder.defineDeclaration(second, fieldRecord);
  auto firstValue = constant();
  auto secondValue = constant();
  ConstructNode node{nominal,
                     ValueCategory::Value,
                     {source, {}, {}},
                     {},
                     {secondValue, firstValue}};
  node.fields = {second, first};
  auto id = builder.reserveNode();
  builder.complete(id, node);
  auto program = builder.publish();
  EXPECT_EQ(program->tree().children(id),
            (std::vector<SemanticNodeId>{secondValue, firstValue}));
  EXPECT_EQ(static_cast<const ConstructNode&>(program->tree().node(id)).fields,
            (std::vector<DeclarationId>{second, first}));
}

/** Primitive copied captures remain valid without an explicit frame-bound
 * marker. */
TEST_F(Tooling_Frontend_SemanticStorage, RetainsCopiedCaptureConstness) {
  auto local = builder.reserveDeclaration();
  builder.defineDeclaration(local, createRecord());
  TypeRecord signature;
  signature.kind = TypeKind::Lambda;
  signature.result = integer;
  auto record = createFunction(integer);
  record.type = builder.internType(signature);
  record.captures = {{local, integer, true}};
  auto callable = builder.reserveDeclaration();
  builder.defineDeclaration(callable, record);
  auto value = constant();
  builder.complete(builder.reserveNode(),
                   ClosureNode{record.type,
                               ValueCategory::Value,
                               {source, {}, {}},
                               callable,
                               {{local, value, CaptureMode::Copy}}});
  auto program = builder.publish();
  EXPECT_TRUE(program->declarations()
                  .getDefinedRecord<CallableDeclarationRecord>(callable)
                  .captures.front()
                  .isConst);
}

/** An owned capture must retain the existing frame-bound lifetime restriction.
 */
TEST_F(Tooling_Frontend_SemanticStorage,
       RejectsOwnedCaptureWithoutEnvironmentMarker) {
  auto local = builder.reserveDeclaration();
  builder.defineDeclaration(local, createRecord());
  TypeRecord signature;
  signature.kind = TypeKind::Lambda;
  signature.result = integer;
  auto record = createFunction(integer);
  record.type = builder.internType(signature);
  record.captures = {{local, integer}};
  auto callable = builder.reserveDeclaration();
  builder.defineDeclaration(callable, record);
  auto value = constant();
  builder.complete(builder.reserveNode(),
                   ClosureNode{record.type,
                               ValueCategory::Value,
                               {source, {}, {}},
                               callable,
                               {{local, value, CaptureMode::Move}}});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Primitive IDs are stored when the type is completed, before publication. */
TEST_F(Tooling_Frontend_SemanticStorage,
       AssignsPrimitivePersistentIdImmediately) {
  auto expected = sun::semantic_analysis::PersistentTypeId::primitive("i32");
  EXPECT_EQ(builder.persistentId(integer), expected);
  EXPECT_EQ(builder.type(integer).persistentId, expected);
  auto program = builder.publish();
  EXPECT_EQ(program->persistentId(integer), expected);
  EXPECT_EQ(&program->persistentId(integer),
            &*program->types().getTypeRecord(integer).persistentId);
}

/** A specialization's identity does not depend on completing its executable
 * body. */
TEST_F(Tooling_Frontend_SemanticStorage, AssignsReservedInstancePersistentId) {
  using sun::semantic_analysis::PersistentDeclarationId;
  using sun::semantic_analysis::PersistentTypeId;
  auto generic = genericFunction();
  auto sourceId = PersistentDeclarationId::original(std::string(64, 'a'), 2);
  builder.bindPersistentId(generic, sourceId);
  Specialization key{generic, {}, {integer}, std::nullopt};
  auto instance = builder.reserveSpecialization(key);
  auto expected = PersistentDeclarationId::specialization(
      sourceId, {PersistentTypeId::primitive("i32")});
  EXPECT_EQ(builder.state(instance), RecordState::Reserved);
  EXPECT_EQ(builder.persistentId(instance), expected);
  auto record = createFunction(integer);
  record.specialization = key;
  builder.defineDeclaration(instance, record);
  EXPECT_EQ(builder.declarationRegistry().getPersistentId(instance), expected);
  EXPECT_NO_THROW(builder.publish());
}

/** Finishing a forward type wakes both waiting instances and nested instances.
 */
TEST_F(Tooling_Frontend_SemanticStorage,
       AssignsWaitingInstanceIdsOnTypeCompletion) {
  using sun::semantic_analysis::PersistentDeclarationId;
  auto generic = genericFunction();
  builder.bindPersistentId(
      generic, PersistentDeclarationId::original(std::string(64, 'a'), 2));
  auto argument = builder.reserveType();
  Specialization key{generic, {}, {argument}, std::nullopt};
  auto outer = builder.reserveSpecialization(key);
  auto nestedKey = key;
  nestedKey.enclosing = outer;
  auto nested = builder.reserveSpecialization(nestedKey);
  EXPECT_THROW(builder.persistentId(outer), SunError);
  EXPECT_THROW(builder.persistentId(nested), SunError);
  TypeRecord type;
  type.kind = TypeKind::Bool;
  builder.complete(argument, type);
  EXPECT_NO_THROW(builder.persistentId(outer));
  EXPECT_NO_THROW(builder.persistentId(nested));
  EXPECT_NE(builder.persistentId(outer), builder.persistentId(nested));
  auto record = createFunction(integer);
  record.specialization = key;
  builder.defineDeclaration(outer, record);
  record.specialization = nestedKey;
  builder.defineDeclaration(nested, record);
  EXPECT_NO_THROW(builder.publish());
}

/** Registry-resolved structural IDs still unblock declaration specializations. */
TEST_F(Tooling_Frontend_SemanticStorage,
       LateStructuralTypeIdentityReachesSpecialization) {
  using sun::semantic_analysis::PersistentDeclarationId;
  using sun::semantic_analysis::PersistentTypeId;
  const auto generic = genericFunction();
  const auto sourceId =
      PersistentDeclarationId::original(std::string(64, 'a'), 2);
  builder.bindPersistentId(generic, sourceId);
  const auto element = builder.reserveType();
  TypeRecord array;
  array.kind = TypeKind::Array;
  array.element = element;
  array.dimensions = {4};
  const auto argument = builder.internType(array);
  Specialization key{generic, {}, {argument}, std::nullopt};
  const auto instance = builder.reserveSpecialization(key);
  EXPECT_THROW(builder.persistentId(instance), SunError);
  TypeRecord boolean;
  boolean.kind = TypeKind::Bool;
  builder.complete(element, boolean);
  EXPECT_EQ(builder.persistentId(instance),
            PersistentDeclarationId::specialization(
                sourceId,
                {PersistentTypeId::array(PersistentTypeId::primitive("bool"),
                                         {4})}));
  auto record = createFunction(integer);
  record.specialization = key;
  builder.defineDeclaration(instance, record);
  EXPECT_NO_THROW(builder.publish());
}

/** Binding a source ID wakes nominal types and wrappers without waiting for
 * bodies. */
TEST_F(Tooling_Frontend_SemanticStorage, LateSourceIdWakesDependentTypes) {
  using sun::semantic_analysis::PersistentDeclarationId;
  using sun::semantic_analysis::PersistentTypeId;
  auto declaration = builder.reserveDeclaration();
  TypeRecord nominal;
  nominal.kind = TypeKind::Nominal;
  nominal.declaration = declaration;
  auto type = builder.internType(nominal);
  TypeRecord reference;
  reference.kind = TypeKind::Reference;
  reference.element = type;
  auto ref = builder.internType(reference);
  EXPECT_THROW(builder.persistentId(ref), SunError);
  auto sourceId = PersistentDeclarationId::original(std::string(64, 'a'), 2);
  builder.bindPersistentId(declaration, sourceId);
  auto expected =
      PersistentTypeId::reference(PersistentTypeId::nominal(sourceId), false);
  EXPECT_EQ(builder.persistentId(ref), expected);
  EXPECT_EQ(builder.state(declaration), RecordState::Reserved);
  auto record = createRecord<ClassDeclarationRecord>();
  record.type = type;
  builder.defineDeclaration(declaration, record);
  auto program = builder.publish();
  EXPECT_EQ(program->persistentId(ref), expected);
}

/** Known original identities can be assigned at reservation and survive
 * completion. */
TEST_F(Tooling_Frontend_SemanticStorage, ReservesOriginalWithPersistentId) {
  auto expected = sun::semantic_analysis::PersistentDeclarationId::original(
      std::string(64, 'a'), 2);
  auto declaration = builder.reserveDeclaration(expected);
  EXPECT_EQ(builder.persistentId(declaration), expected);
  builder.defineDeclaration(declaration, createRecord());
  EXPECT_EQ(builder.declarationRegistry().getPersistentId(declaration),
            expected);
  EXPECT_NO_THROW(builder.publish());
}

/** Changing a detached type description must not reuse its old computed ID. */
TEST_F(Tooling_Frontend_SemanticStorage,
       RecomputesPersistentIdForChangedTypeDescription) {
  auto type = builder.type(integer);
  ASSERT_TRUE(type.persistentId);
  type.bitWidth = 64;
  auto wide = builder.internType(type);
  EXPECT_EQ(builder.persistentId(wide),
            sun::semantic_analysis::PersistentTypeId::primitive("i64"));
  EXPECT_NE(builder.persistentId(wide), builder.persistentId(integer));
  EXPECT_NO_THROW(builder.publish());
}

/** A completed record cannot replace the persistent identity used by recursive
 * references. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsPersistentIdRebinding) {
  using sun::semantic_analysis::PersistentDeclarationId;
  auto original = PersistentDeclarationId::original(std::string(64, 'a'), 2);
  auto declaration = builder.reserveDeclaration(original);
  auto record = createRecord();
  EXPECT_THROW(
      builder.bindPersistentId(declaration, PersistentDeclarationId::original(
                                                std::string(64, 'a'), 3)),
      SunError);
  EXPECT_EQ(builder.persistentId(declaration), original);
  builder.defineDeclaration(declaration, record);
  EXPECT_NO_THROW(builder.publish());
}

/** ID reads do not derive missing identities in a published local-only program.
 */
TEST_F(Tooling_Frontend_SemanticStorage,
       PersistentIdReadDoesNotAssignMissingIdentity) {
  auto generic = genericFunction();
  auto key = Specialization{generic, {}, {integer}, std::nullopt};
  auto instance = builder.reserveSpecialization(key);
  auto record = createFunction(integer);
  record.specialization = key;
  builder.defineDeclaration(instance, record);
  auto program = builder.publish();
  EXPECT_FALSE(program->declarations().getDefinedRecord(instance).persistentId);
  EXPECT_THROW(program->persistentId(instance), SunError);
  EXPECT_FALSE(program->declarations().getDefinedRecord(instance).persistentId);
}

/** Cyclic enclosing identities cannot be published as merely missing IDs. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsPersistentIdentityCycle) {
  auto generic = genericFunction();
  auto first = builder.reserveDeclaration();
  auto second = builder.reserveDeclaration();
  auto record = createFunction(integer);
  record.specialization =
      Specialization{generic, second, {integer}, std::nullopt};
  builder.defineDeclaration(first, record);
  record.specialization->enclosing = first;
  builder.defineDeclaration(second, record);
  EXPECT_THROW(builder.publish(), SunError);
}

}  // namespace

/** Construction queries return detached nodes and reject access after
 * publication. */
TEST_F(Tooling_Frontend_SemanticStorage, BuilderNodeQueriesAreDetached) {
  auto id = constant();
  auto detached = builder.getNode(id);
  const auto original = static_cast<const ConstantNode&>(*detached).spelling;
  static_cast<ConstantNode&>(*detached).spelling = "999";
  auto program = builder.publish();
  EXPECT_EQ(static_cast<const ConstantNode&>(program->tree().node(id)).spelling,
            original);
  EXPECT_THROW(builder.getNode(id), sun::support::SunError);
}

/** An assignment result aliases a checked operand rather than evaluating it
 * again. */
TEST_F(Tooling_Frontend_SemanticStorage, RetainsAssignmentResultAlias) {
  auto variable = builder.reserveDeclaration();
  builder.defineDeclaration(variable, createRecord());
  auto storage = builder.reserveNode();
  builder.complete(
      storage,
      StorageNode{integer, ValueCategory::Storage, {source, {}, {}}, variable});
  const auto value = constant();
  auto assignment = builder.reserveNode();
  builder.complete(assignment, AssignNode{integer,
                                          ValueCategory::Value,
                                          {source, {}, {}},
                                          storage,
                                          value,
                                          false,
                                          value});
  auto program = builder.publish();
  EXPECT_EQ(static_cast<const AssignNode&>(program->tree().node(assignment))
                .resultValue,
            value);
  EXPECT_EQ(program->tree().children(assignment),
            (std::vector<SemanticNodeId>{storage, value}));
}

/** Publication rejects unrelated expressions masquerading as an evaluated store
 * result. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsUnrelatedAssignmentResult) {
  auto variable = builder.reserveDeclaration();
  builder.defineDeclaration(variable, createRecord());
  auto storage = builder.reserveNode();
  builder.complete(
      storage,
      StorageNode{integer, ValueCategory::Storage, {source, {}, {}}, variable});
  const auto value = constant();
  const auto unrelated = constant();
  builder.complete(builder.reserveNode(), AssignNode{integer,
                                                     ValueCategory::Value,
                                                     {source, {}, {}},
                                                     storage,
                                                     value,
                                                     false,
                                                     unrelated});
  EXPECT_THROW(builder.publish(), SunError);
}

/** A producer cannot claim boolean coverage using only one literal value. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsIncompleteBooleanCoverage) {
  TypeRecord type;
  type.kind = TypeKind::Bool;
  auto boolean = builder.internType(type);
  ConstantNode literal{boolean, ValueCategory::Value, {source, {}, {}}};
  literal.constantEvalResult =
      ConstantEvalResult{boolean, ConstantEvalResultKind::Integer, 1};
  auto value = builder.reserveNode();
  builder.complete(value, literal);
  MatchArm arm{value, block()};
  builder.complete(builder.reserveNode(), MatchNode{voidType,
                                                    ValueCategory::Statement,
                                                    {source, {}, {}},
                                                    value,
                                                    {arm},
                                                    true});
  EXPECT_THROW(builder.publish(), SunError);
}

/** A storage dereference must receive a reference to its selected value type.
 */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsNonReferenceDereference) {
  builder.complete(builder.reserveNode(),
                   DereferenceNode{integer, {source, {}, {}}, constant()});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Target roots cannot authorize arbitrary operations outside executable
 * bodies. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsNonAssertionTargetRoot) {
  builder.addTargetAssertion(block());
  EXPECT_THROW(builder.publish(), SunError);
}

/** Transparent value wrappers do not turn an unsafe borrowed copy into a move.
 */
TEST_F(Tooling_Frontend_SemanticStorage,
       RawStorePreservesWrappedBorrowedStorage) {
  TypeRecord array;
  array.kind = TypeKind::Array;
  array.element = integer;
  array.dimensions = {2};
  auto arrayType = builder.internType(array);
  TypeRecord reference;
  reference.kind = TypeKind::Reference;
  reference.element = arrayType;
  auto referenceType = builder.internType(reference);
  auto borrowed = builder.reserveDeclaration();
  auto record = createRecord();
  record.type = referenceType;
  builder.defineDeclaration(borrowed, record);
  const SourceOrigin origin{source, {}, {}};
  auto storage = builder.reserveNode();
  builder.complete(storage, StorageNode{referenceType, ValueCategory::Storage,
                                        origin, borrowed});
  auto referenceValue = builder.reserveNode();
  builder.complete(referenceValue, LoadNode{referenceType, ValueCategory::Value,
                                            origin, storage});
  auto referent = builder.reserveNode();
  builder.complete(referent,
                   DereferenceNode{arrayType, origin, referenceValue});
  auto value = builder.reserveNode();
  builder.complete(value,
                   LoadNode{arrayType, ValueCategory::Value, origin, referent});
  auto wrapped = builder.reserveNode();
  builder.complete(wrapped,
                   BlockNode{arrayType, ValueCategory::Value, origin, {value}});
  auto evaluated = builder.reserveNode();
  builder.complete(evaluated, EvaluateNode{arrayType, origin, {}, {}, wrapped});

  TypeRecord pointer;
  pointer.kind = TypeKind::Pointer;
  pointer.element = arrayType;
  auto pointerType = builder.internType(pointer);
  auto destination = builder.reserveDeclaration();
  record.type = pointerType;
  builder.defineDeclaration(destination, record);
  auto pointerStorage = builder.reserveNode();
  builder.complete(
      pointerStorage,
      StorageNode{pointerType, ValueCategory::Storage, origin, destination});
  auto address = builder.reserveNode();
  builder.complete(address, LoadNode{pointerType, ValueCategory::Value, origin,
                                     pointerStorage});
  auto wide = builder.type(integer);
  wide.bitWidth = 64;
  auto offsetType = builder.internType(wide);
  auto offset = builder.reserveNode();
  builder.complete(offset,
                   ConstantNode{offsetType, ValueCategory::Value, origin, "0"});
  auto store = builder.reserveNode();
  builder.complete(store, RawMemoryNode{voidType, origin, arrayType, address,
                                        offset, evaluated});
  auto body = block({store});
  auto boundary = builder.reserveNode();
  builder.complete(
      boundary, UnsafeNode{voidType, ValueCategory::Statement, origin, body});
  auto program = builder.publish();
  EXPECT_FALSE(program->transfersOwnership(evaluated));
  EXPECT_FALSE(program->transfersOwnership(wrapped));
  EXPECT_FALSE(program->transfersOwnership(value));
}

/** Finishing a captured lambda initializes its environment before producing
 * the closure, including when another lambda is built between its two stages.
 */
TEST_F(Tooling_Frontend_SemanticStorage,
       BuilderRetainsNestedLambdaEnvironments) {
  const SourceOrigin origin{source, {}, {}};
  const auto local = builder.reserveDeclaration();
  builder.defineDeclaration(local, createRecord());
  const auto storage = builder.storage(local, integer, origin);
  TypeRecord signature;
  signature.kind = TypeKind::Lambda;
  signature.result = voidType;
  signature.hasRefEnvironment = true;
  LambdaDeclarationRecord outer;
  static_cast<CallableDeclarationRecord&>(outer) = createFunction(voidType);
  outer.definition = DefinitionKind::Executable;
  outer.type = builder.internType(signature);
  auto inner = outer;
  const auto outerId = builder.reserveDeclaration();
  const auto innerId = builder.reserveDeclaration();
  const auto outerConstruction = builder.beginLambdaConstruction(
      outerId, outer, {{local, integer, storage, CaptureMode::Borrow, true}},
      builder.reserveDeclaration());
  const auto innerConstruction = builder.beginLambdaConstruction(
      innerId, inner, {{local, integer, storage, CaptureMode::Move, false}},
      builder.reserveDeclaration());
  const auto innerValue =
      builder.finishLambdaConstruction(innerConstruction, inner, block());
  const auto outerValue =
      builder.finishLambdaConstruction(outerConstruction, outer, block());

  auto program = builder.publish();
  const auto& outerSequence =
      dynamic_cast<const EvaluateNode&>(program->tree().node(outerValue));
  const auto& innerSequence =
      dynamic_cast<const EvaluateNode&>(program->tree().node(innerValue));
  EXPECT_EQ(outerSequence.operation, outerConstruction.initialization);
  EXPECT_EQ(innerSequence.operation, innerConstruction.initialization);
  const auto& closure = dynamic_cast<const ClosureNode&>(
      program->tree().node(outerSequence.result));
  EXPECT_EQ(closure.environment, outerConstruction.environment);
  EXPECT_NE(closure.environment, innerConstruction.environment);
  ASSERT_EQ(closure.captures.size(), 1u);
  EXPECT_EQ(closure.captures.front().value, storage);
  EXPECT_EQ(closure.captures.front().mode, CaptureMode::Borrow);
  const auto& declaration =
      program->declarations().getDefinedRecord<LambdaDeclarationRecord>(
          outerId);
  ASSERT_EQ(declaration.captures.size(), 1u);
  const auto captureType = declaration.captures.front().type;
  EXPECT_EQ(program->types().getTypeRecord(captureType).kind,
            TypeKind::Reference);
  EXPECT_FALSE(program->types().getTypeRecord(captureType).isMutable);
}

/** A lambda without captures needs no environment initialization wrapper. */
TEST_F(Tooling_Frontend_SemanticStorage,
       BuilderFinishesCapturelessLambdaDirectly) {
  TypeRecord signature;
  signature.kind = TypeKind::Lambda;
  signature.result = voidType;
  LambdaDeclarationRecord record;
  static_cast<CallableDeclarationRecord&>(record) = createFunction(voidType);
  record.definition = DefinitionKind::Executable;
  record.type = builder.internType(signature);
  const auto id = builder.reserveDeclaration();
  const auto pending = builder.beginLambdaConstruction(id, record, {}, {});
  const auto value = builder.finishLambdaConstruction(pending, record, block());

  auto program = builder.publish();
  const auto& closure =
      dynamic_cast<const ClosureNode&>(program->tree().node(value));
  EXPECT_EQ(closure.function, id);
  EXPECT_FALSE(closure.environment);
  EXPECT_TRUE(closure.captures.empty());
}

/** Logical values retain the source signedness needed by later widening. */
TEST_F(Tooling_Frontend_SemanticStorage,
       BuilderWidensLogicalResultWithSourceSign) {
  TypeRecord boolean;
  boolean.kind = TypeKind::Bool;
  const auto type = builder.internType(boolean);
  const SourceOrigin origin{source, {}, {}};
  const auto value = builder.constant(type, origin, 1);
  builder.setBooleanSign(value, true);
  const auto widened = builder.convert(value, integer, origin);

  auto program = builder.publish();
  const auto& conversion =
      dynamic_cast<const ConvertNode&>(program->tree().node(widened));
  EXPECT_EQ(conversion.integerConversion, IntegerConversion::SignExtend);
  EXPECT_EQ(conversion.value, value);
}

/** Checked initializer roots stay with their original variable, not contract
 * copies, while retaining the assignment used by later compiler phases.
 */
TEST_F(Tooling_Frontend_SemanticStorage, BuilderRetainsVariableInitializer) {
  const SourceOrigin origin{source, {}, {}};
  const auto id = builder.reserveDeclaration();
  const auto value = builder.constant(integer, origin, 42);
  const auto initialization =
      builder.completeVariable(id, createRecord(), value, true);

  EXPECT_EQ(builder.getGlobalInitializer(id), initialization);
  const auto copy = builder.reserveDeclaration();
  builder.defineDeclaration(copy, *builder.getDeclaration(id));
  EXPECT_FALSE(builder.getGlobalInitializer(copy));

  auto program = builder.publish();
  EXPECT_EQ(program->getGlobalInitializer(id), initialization);
  EXPECT_FALSE(program->getGlobalInitializer(copy));
  const auto& body =
      dynamic_cast<const BlockNode&>(program->tree().node(initialization));
  ASSERT_EQ(body.operations.size(), 1u);
  const auto& assignment = dynamic_cast<const AssignNode&>(
      program->tree().node(body.operations.front()));
  EXPECT_TRUE(assignment.initializes);
  EXPECT_EQ(assignment.value, value);
  const auto& target = dynamic_cast<const StorageNode&>(
      program->tree().node(assignment.storage));
  EXPECT_EQ(target.declaration, id);
}

/** Initializer queries reject unknown identities and non-variable contracts. */
TEST_F(Tooling_Frontend_SemanticStorage,
       RejectsInvalidGlobalInitializerLookup) {
  const auto function = builder.reserveDeclaration();
  builder.defineDeclaration(function, createFunction(voidType));
  SemanticUnitBuilder other;
  const auto foreign = other.reserveDeclaration();
  EXPECT_THROW(builder.getGlobalInitializer(function), SunError);
  EXPECT_THROW(builder.getGlobalInitializer(foreign), SunError);
  const auto program = builder.publish();
  EXPECT_THROW(program->getGlobalInitializer(function), SunError);
  EXPECT_THROW(program->getGlobalInitializer(foreign), SunError);
}

/** Interrupted analysis preserves checked global roots without pending work. */
TEST_F(Tooling_Frontend_SemanticStorage, SnapshotRetainsGlobalInitializer) {
  const SourceOrigin origin{source, {}, {}};
  const auto ready = builder.reserveDeclaration();
  const auto initialization = builder.completeVariable(
      ready, createRecord(), builder.constant(integer, origin, 42), true);
  const auto pending = builder.reserveDeclaration();
  const auto snapshot = builder.takeSnapshot();
  EXPECT_EQ(snapshot->getGlobalInitializer(ready), initialization);
  EXPECT_FALSE(snapshot->getGlobalInitializer(pending));
  EXPECT_FALSE(snapshot->getGlobalInitializer({}));
  SemanticUnitBuilder other;
  EXPECT_THROW(snapshot->getGlobalInitializer(other.reserveDeclaration()),
               SunError);
}

/** Ownership queries use table order even when local IDs were reserved in
 * another order. */
TEST_F(Tooling_Frontend_SemanticStorage,
       PublishedOwnershipIndexPreservesTableOrder) {
  const auto owner = builder.reserveDeclaration();
  builder.defineDeclaration(owner, createFunction(voidType));
  const auto earlierId = sun::semantic_analysis::createDeclarationId();
  const auto laterId = sun::semantic_analysis::createDeclarationId();
  builder.reserveDeclaration(laterId);
  builder.reserveDeclaration(earlierId);
  auto local = createRecord();
  local.owner = owner;
  builder.defineDeclaration(earlierId, local);
  builder.defineDeclaration(laterId, local);
  auto program = builder.publish();
  const auto& table = program->declarations();
  auto children = table.ownedBy(owner);
  ASSERT_EQ(children.size(), 2u);
  EXPECT_EQ(children[0], laterId);
  EXPECT_EQ(children[1], earlierId);
  EXPECT_LT(table.allocationPosition(laterId),
            table.allocationPosition(earlierId));
  EXPECT_EQ(table.maximumLocalId(), laterId.index());
  auto roots = table.ownedBy({});
  ASSERT_EQ(roots.size(), 1u);
  EXPECT_EQ(roots[0], owner);
  EXPECT_TRUE(table.ownedBy(earlierId).empty());
}

/** Published indexes reject owners and positions belonging to another unit. */
TEST_F(Tooling_Frontend_SemanticStorage,
       PublishedOwnershipIndexRejectsForeignIds) {
  SemanticUnitBuilder other;
  const auto foreign = other.reserveDeclaration();
  auto program = builder.publish();
  EXPECT_THROW(program->declarations().ownedBy(foreign), SunError);
  EXPECT_THROW(program->declarations().allocationPosition(foreign), SunError);
  EXPECT_TRUE(program->declarations().ownedBy({}).empty());
  EXPECT_EQ(program->declarations().maximumLocalId(), 0u);
}

/** Published type lookup excludes contracts for unselected declarations. */
TEST(Tooling_Frontend_DeclarationRegistry, TypeLookupRespectsPublishedSelection) {
  sun::semantic_analysis::DeclarationRegistry declarations;
  const auto unused =
      declarations.registerDeclaration(DeclarationKind::Class, "Unused");
  SemanticUnitBuilder builder(declarations);
  TypeRecord nominal;
  nominal.kind = TypeKind::Nominal;
  nominal.declaration = unused;
  const auto nominalId = builder.internType(nominal);
  TypeRecord pointer;
  pointer.kind = TypeKind::Pointer;
  pointer.element = nominalId;
  const auto pointerId = builder.internType(pointer);
  const auto voidId = builder.internType(TypeRecord{});
  auto unit = builder.publish();
  EXPECT_FALSE(unit->types().contains(nominalId));
  EXPECT_FALSE(unit->types().contains(pointerId));
  EXPECT_FALSE(unit->types().findType(nominal));
  EXPECT_FALSE(unit->types().findType(pointer));
  EXPECT_EQ(unit->types().findType(TypeRecord{}), voidId);
  auto copy = unit->types().copyRecords(declarations);
  EXPECT_FALSE(copy->findType(nominal));
  EXPECT_FALSE(copy->findType(pointer));
  EXPECT_EQ(copy->internType(TypeRecord{}), voidId);
  const auto replacement = copy->internType(nominal);
  EXPECT_NE(replacement, nominalId);
  EXPECT_EQ(copy->findType(nominal), replacement);
  EXPECT_FALSE(unit->types().findType(nominal));
}

/** Registered metadata does not make a declaration ready for publication. */
TEST(Tooling_Frontend_DeclarationRegistry,
     RegistrationAndDefinitionAreDistinct) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry registry;
  const auto id =
      registry.registerDeclaration(DeclarationKind::Variable, "value");
  const auto* registered = &registry.getDeclarationRecord(id);
  ASSERT_NE(dynamic_cast<const VariableDeclarationRecord*>(registered),
            nullptr);
  EXPECT_EQ(registry.getDeclarationState(id), DeclarationState::Registered);
  EXPECT_THROW(registry.getDefinedRecord(id), sun::support::SunError);
  EXPECT_FALSE(registry.isDeclarationDeclared(id));
  EXPECT_THROW(registry.getDeclarationRecord(id, DeclarationState::Declared),
               sun::support::SunError);
  registry.setDeclarationState(id, DeclarationState::Declared);
  EXPECT_TRUE(registry.isDeclarationDeclared(id));
  EXPECT_EQ(&registry.getDeclaredRecord(id), registered);
  EXPECT_EQ(&registry.getDeclarationRecord(id, DeclarationState::Declared),
            registered);
  EXPECT_THROW(registry.getDefinedRecord(id), sun::support::SunError);
  SemanticUnitBuilder builder(registry);
  builder.reserveDeclaration(id);
  EXPECT_THROW(builder.publish(), sun::support::SunError);
  const auto syntax = builder.addSyntax(sourceRange("test.sun", 0, 1));
  TypeRecord number;
  number.kind = TypeKind::Integer;
  number.name = "i32";
  number.bitWidth = 32;
  number.isSigned = true;
  VariableDeclarationRecord record;
  record.name = "value";
  record.type = builder.internType(number);
  record.origins.push_back({syntax, {}, {}});
  const std::string artifact(64, 'a');
  registry.bindSourceIdentity(id, artifact, 1);
  registry.setDeclarationState(id, DeclarationState::Defining);
  EXPECT_TRUE(registry.isDeclarationDeclared(id));
  EXPECT_EQ(&registry.getDeclaredRecord(id), registered);
  EXPECT_THROW(registry.getDefinedRecord(id), sun::support::SunError);
  builder.defineDeclaration(id, record);
  EXPECT_TRUE(registry.isDeclarationDeclared(id));
  EXPECT_EQ(&registry.getDeclaredRecord(id), registered);
  EXPECT_EQ(registry.getDeclarationRecord(id).bundleHash, artifact);
  EXPECT_EQ(&registry.getDeclarationRecord(id), registered);
  EXPECT_EQ(registry.getDeclarationState(id), DeclarationState::Defined);
  EXPECT_EQ(&registry.getDefinedRecord<VariableDeclarationRecord>(id),
            registered);
  EXPECT_EQ(registry.getDefinedRecord<VariableDeclarationRecord>(id).type,
            record.type);
  const auto unused =
      registry.registerDeclaration(DeclarationKind::Function, "unused");
  auto unit = builder.publish();
  EXPECT_FALSE(unit->declarations().contains(unused));
  EXPECT_EQ(unit->declarations().getDefinedRecord(id).bundleHash, artifact);
  EXPECT_NE(&unit->declarations().getDefinedRecord(id), registered);
  EXPECT_EQ(
      unit->declarations().getDefinedRecord<VariableDeclarationRecord>(id).type,
      record.type);
}

/** Metadata remains inspectable while usable declaration reads reject
 * unfinished work. */
TEST(Tooling_Frontend_DeclarationRegistry, RejectsUnreadyContracts) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry registry;
  const auto id =
      registry.registerDeclaration(DeclarationKind::Function, "value");
  for (const auto state :
       {DeclarationState::Registered, DeclarationState::Pending,
        DeclarationState::Resolving, DeclarationState::Failed}) {
    SCOPED_TRACE(static_cast<int>(state));
    if (state != DeclarationState::Registered) {
      registry.setDeclarationState(id, state);
    }
    EXPECT_EQ(registry.getDeclarationRecord(id).name, "value");
    EXPECT_EQ(&registry.getDeclarationRecord(id),
              &registry.getDeclarationRecord(id, DeclarationState::Registered));
    EXPECT_THROW(registry.getDeclaredRecord(id), sun::support::SunError);
    EXPECT_THROW(registry.getDefinedRecord(id), sun::support::SunError);
  }
}

/** Transient and failed states cannot be requested as readiness requirements.
 */
TEST(Tooling_Frontend_DeclarationRegistry, RejectsInvalidReadRequirements) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry registry;
  const auto id =
      registry.registerDeclaration(DeclarationKind::Function, "value");
  registry.setDeclarationState(id, DeclarationState::Declared);
  for (const auto state :
       {DeclarationState::Pending, DeclarationState::Resolving,
        DeclarationState::Defining, DeclarationState::Failed}) {
    SCOPED_TRACE(static_cast<int>(state));
    EXPECT_THROW(registry.getDeclarationRecord(id, state),
                 sun::support::SunError);
  }
}

/** Declaration reads reject absent local IDs and IDs from another registry. */
TEST(Tooling_Frontend_DeclarationRegistry, RejectsUnknownDeclarationReads) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry registry;
  DeclarationRegistry other;
  const auto foreign =
      other.registerDeclaration(DeclarationKind::Variable, "other");
  EXPECT_THROW(registry.getDeclaredRecord(foreign), sun::support::SunError);
  EXPECT_THROW(registry.getDeclaredRecord({}), sun::support::SunError);
}

/** Published definitions and keys survive both their builder and session. */
TEST(Tooling_Frontend_DeclarationRegistry,
     PublicationOwnsRecordsAndIdentities) {
  using namespace sun::semantic_analysis;
  std::unique_ptr<const SemanticUnit> unit;
  DeclarationId id;
  const auto key = PersistentDeclarationId::original(std::string(64, 'a'), 1);
  {
    DeclarationRegistry registry;
    id = registry.importPersistentIdentity(key);
    registry.importLibraryDeclaration(key, DeclarationKind::Module, "module",
                                      {}, {});
    SemanticUnitBuilder builder(registry);
    builder.reserveDeclaration(id);
    ModuleDeclarationRecord record;
    record.name = "module";
    record.definition = DefinitionKind::Imported;
    builder.defineDeclaration(id, record);
    unit = builder.publish();
    EXPECT_EQ(unit->declarations().findDeclarationByPersistentId(key), id);
    record.name = "changed";
    SemanticUnitBuilder later(registry);
    later.reserveDeclaration(id);
    later.defineDeclaration(id, record);
    EXPECT_EQ(registry.getDeclarationRecord(id).name, "changed");
    EXPECT_EQ(unit->declarations().getDefinedRecord(id).name, "module");
  }
  EXPECT_EQ(unit->declarations().requirePersistentId(id), key);
  EXPECT_EQ(unit->declarations().getDefinedRecord(id).name, "module");
}

/** Reference registration keeps its library role while sharing variable
 * storage. */
TEST(Tooling_Frontend_DeclarationRegistry,
     RegistrationKeepsReferenceSourceRole) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry registry;
  const auto id =
      registry.registerDeclaration(DeclarationKind::Reference, "reference");
  EXPECT_EQ(registry.getSourceKind(id), DeclarationKind::Reference);
  EXPECT_EQ(registry.getDeclarationRecord(id).getKind(),
            DeclarationKind::Variable);
  const auto key = PersistentDeclarationId::original(std::string(64, 'a'), 1);
  registry.bindPersistentId(id, key);
  EXPECT_EQ(registry.importLibraryDeclaration(key, DeclarationKind::Reference,
                                              "reference", {}, {}),
            id);
  EXPECT_THROW(registry.importLibraryDeclaration(key, DeclarationKind::Variable,
                                                 "reference", {}, {}),
               sun::support::SunError);
  VariableDeclarationRecord definition;
  definition.name = "reference";
  SemanticUnitBuilder builder(registry);
  builder.reserveDeclaration(id);
  builder.defineDeclaration(id, definition);
  EXPECT_EQ(registry.getSourceKind(id), DeclarationKind::Reference);
}

/** Catch definitions preserve the binding kind assigned during registration. */
TEST(Tooling_Frontend_DeclarationRegistry,
     CatchDefinitionKeepsRegisteredBinding) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry registry;
  const auto id =
      registry.registerDeclaration(DeclarationKind::Binding, "error");
  SemanticUnitBuilder builder(registry);
  builder.reserveDeclaration(id);
  const auto syntax = builder.addSyntax(sourceRange("test.sun", 0, 1));
  TypeRecord number;
  number.kind = TypeKind::Integer;
  number.name = "i32";
  number.bitWidth = 32;
  number.isSigned = true;
  BindingDeclarationRecord record;
  record.name = "error";
  record.type = builder.internType(number);
  record.origins.push_back({syntax, {}, {}});
  builder.defineDeclaration(id, record);
  EXPECT_EQ(registry.getSourceKind(id), DeclarationKind::Binding);
  EXPECT_EQ(registry.getDefinedRecord<BindingDeclarationRecord>(id).getKind(),
            DeclarationKind::Binding);
  auto snapshot = builder.takeSnapshot();
  ASSERT_NE(snapshot->declaration(id), nullptr);
  EXPECT_EQ(snapshot->declaration(id)->getKind(), DeclarationKind::Binding);
  EXPECT_EQ(snapshot->declaration(id)->getSourceKind(),
            DeclarationKind::Binding);
}

/** Signed byte offsets must still form a valid semantic source range. */
TEST(Tooling_Frontend_SemanticSources, RejectsInvalidOffsets) {
  SemanticUnitBuilder builder;
  EXPECT_THROW(builder.addSyntax(sourceRange("file.sun", -1, 2)), SunError);
  EXPECT_THROW(builder.addSyntax(sourceRange("file.sun", 5, 2)), SunError);
  EXPECT_THROW(builder.addSyntax(sourceRange("", 0, 2)), SunError);
}

/** Published provenance survives destruction of its construction registry. */
TEST(Tooling_Frontend_DeclarationRegistry,
     PublishedGeneratedProvenanceSurvivesFrontendDestruction) {
  using namespace sun::semantic_analysis;
  std::unique_ptr<const SemanticUnit> unit;
  DeclarationId generated;
  DeclarationId origin;
  {
    DeclarationRegistry registry;
    origin = registry.registerDeclaration(DeclarationKind::Module, "original");
    registry.bindSourceIdentity(origin, std::string(64, 'b'), 1);
    generated = registry.registerDeclaration(DeclarationKind::Module,
                                             "generated", origin, origin, {},
                                             origin, "generated_module", 2);
    SemanticUnitBuilder builder(registry);
    for (const auto id : {origin, generated}) {
      builder.reserveDeclaration(id);
      ModuleDeclarationRecord record;
      record.name = registry.getDeclarationRecord(id).name;
      record.owner = registry.getDeclarationRecord(id).owner;
      record.module = registry.getDeclarationRecord(id).module;
      record.definition = DefinitionKind::Imported;
      builder.defineDeclaration(id, record);
    }
    unit = builder.publish();
  }
  const auto& metadata = unit->declarations().getDeclarationRecord(generated);
  EXPECT_EQ(metadata.generatedOrigin, origin);
  EXPECT_EQ(metadata.generatedRole, "generated_module");
  EXPECT_EQ(metadata.generatedSlot, 2u);
  EXPECT_EQ(unit->declarations().getSourceKind(generated),
            DeclarationKind::Module);
  EXPECT_TRUE(unit->declarations().getPersistentId(generated));
}
