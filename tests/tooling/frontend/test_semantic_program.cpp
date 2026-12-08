/** @file Tests ownership and publication boundaries of semantic storage. */
#include <gtest/gtest.h>

#include <future>
#include <set>
#include <vector>

#include "semantic_analysis/program/semantic_program_builder.h"
#include "support/error.h"

/** Keeps program fixtures independent of the legacy analyzer. */
namespace {
using namespace sun::semantic_analysis::program;
using sun::support::SunError;

/** Supplies a source origin and completed primitive types for storage tests. */
class Tooling_Frontend_SemanticStorage : public testing::Test {
 protected:
  SemanticProgramBuilder builder;
  SyntaxId source = builder.addSyntax({"test.sun", 0, 20});
  TypeId integer = builder.reserveType();
  TypeId voidType = builder.reserveType();

  /** Complete primitive records before each test constructs its own graph. */
  void SetUp() override {
    TypeRecord number;
    number.kind = TypeKind::Integer;
    number.name = "i32";
    builder.complete(integer, number);
    builder.complete(voidType, TypeRecord{});
  }

  /** Add a literal with a known source and integer type. */
  NodeId constant() {
    auto id = builder.reserveNode();
    builder.complete(
        id, ConstantNode{integer, ValueCategory::Value, {source, {}, {}}, "1"});
    return id;
  }

  /** Create a structured body with explicitly ordered operations. */
  NodeId block(std::vector<NodeId> operations = {}) {
    auto id = builder.reserveNode();
    builder.complete(
        id,
        BlockNode{
            voidType, ValueCategory::Statement, {source, {}, {}}, operations});
    return id;
  }

  /** Describe a source global without publishing caller-owned references. */
  DeclarationRecord variable() {
    DeclarationRecord record;
    record.name = "x";
    record.type = integer;
    record.origins.push_back({source, {}, {}});
    return record;
  }
};

/** Equal numeric indices in different programs must not compare equal. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsForeignProgramIdentity) {
  SemanticProgramBuilder other;
  auto foreign = other.reserveType();
  EXPECT_EQ(integer.index(), foreign.index());
  EXPECT_NE(integer, foreign);
  EXPECT_THROW(builder.complete(foreign, TypeRecord{}), SunError);
  auto program = builder.publish();
  EXPECT_THROW(program->types().get(foreign), SunError);
  EXPECT_THROW(program->types().get({}), SunError);
}

/** Publication validates foreign references nested inside completed records. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsForeignReferenceOnPublication) {
  SemanticProgramBuilder other;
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
  static_assert(std::is_same_v<decltype(program->types().get(integer)),
                               const TypeRecord&>);
  EXPECT_EQ(program->types().get(integer).name, "i32");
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
  EXPECT_THROW(builder.complete(reserved, variable()), SunError);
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
  auto record = variable();
  builder.complete(id, record);
  record.name = "changed";
  record.origins.clear();
  auto program = builder.publish();
  EXPECT_EQ(program->declarations().get(id).name, "x");
  EXPECT_EQ(program->declarations().get(id).origins.size(), 1u);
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
  type.members.push_back(field);
  builder.complete(nominal, type);
  auto member = variable();
  member.kind = DeclarationKind::Field;
  member.owner = declaration;
  member.type = reference;
  builder.complete(field, member);
  auto record = variable();
  record.kind = DeclarationKind::Class;
  record.type = nominal;
  builder.complete(declaration, record);
  auto program = builder.publish();
  EXPECT_EQ(
      program->types().get(program->declarations().get(field).type).element,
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
  auto record = variable();
  record.kind = DeclarationKind::Function;
  record.definition = DefinitionKind::Executable;
  record.type = signature;
  record.body = block({firstCall});
  builder.complete(first, record);
  record.name = "second";
  record.body = block({secondCall});
  builder.complete(second, record);
  auto program = builder.publish();
  const auto& tree = program->tree();
  EXPECT_EQ(tree.children(program->declarations().get(first).body),
            std::vector<NodeId>{firstCall});
  EXPECT_EQ(tree.children(program->declarations().get(second).body),
            std::vector<NodeId>{secondCall});
  EXPECT_TRUE(tree.children(firstCall).empty());
  EXPECT_TRUE(tree.children(secondCall).empty());
}

/** Multiple file fragments contribute to one logical module. */
TEST_F(Tooling_Frontend_SemanticStorage, ReopenedModulesShareDeclaration) {
  auto another = builder.addSyntax({"other.sun", 10, 30});
  auto first = builder.module("shared", {}, {source, {}, {}});
  auto second = builder.module("shared", {}, {another, {}, {}});
  EXPECT_EQ(first, second);
  auto program = builder.publish();
  EXPECT_EQ(program->declarations().size(), 1u);
  EXPECT_EQ(program->declarationsFor(another),
            std::vector<DeclarationId>{first});
  EXPECT_EQ(program->declarations().get(first).origins.size(), 2u);
}

/** Source queries retain each operation instance and its reverse source
 * mapping. */
TEST_F(Tooling_Frontend_SemanticStorage,
       SourceMapsToMultipleSemanticInstances) {
  auto first = constant();
  auto second = constant();
  auto program = builder.publish();
  EXPECT_EQ(program->instances(source), (std::vector<NodeId>{first, second}));
  EXPECT_EQ(program->tree().node(second).origin.syntax, source);
  EXPECT_EQ(program->source(source).file, "test.sun");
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
  auto record = variable();
  record.kind = DeclarationKind::Function;
  record.type = signature;
  record.definition = DefinitionKind::Executable;
  builder.complete(id, record);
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
  auto record = variable();
  record.kind = DeclarationKind::Function;
  record.type = signature;
  record.definition = DefinitionKind::Imported;
  record.origins.clear();
  builder.complete(id, record);
  EXPECT_NO_THROW(builder.publish());
}

/** Loads explicitly bridge storage and value categories. */
TEST_F(Tooling_Frontend_SemanticStorage, LoadsResolvedStorage) {
  auto variableId = builder.reserveDeclaration();
  builder.complete(variableId, variable());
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

/** Computed values cannot be treated as assignable locations. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsLoadFromValue) {
  auto value = constant();
  auto load = builder.reserveNode();
  builder.complete(
      load, LoadNode{integer, ValueCategory::Value, {source, {}, {}}, value});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Duplicate portable keys cannot silently change artifact ownership. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsDuplicatePortableIdentity) {
  auto record = variable();
  record.portableKey = sun::semantic_analysis::PortableDeclarationKey::original(
      std::string(64, 'a'), 1);
  builder.complete(builder.reserveDeclaration(), record);
  builder.complete(builder.reserveDeclaration(), record);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Startup ordering is stored explicitly and does not depend on table order. */
TEST_F(Tooling_Frontend_SemanticStorage, PreservesInitializationOrder) {
  auto first = builder.reserveDeclaration();
  auto second = builder.reserveDeclaration();
  builder.complete(first, variable());
  builder.complete(second, variable());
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
  builder.complete(global, variable());
  auto body = block();
  builder.addInitialization({global, body, {}});
  builder.addInitialization({global, body, {}});
  EXPECT_THROW(builder.publish(), SunError);
}

/** Declaration ownership must remain a tree even when types are recursive. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsCyclicDeclarationOwnership) {
  auto first = builder.reserveDeclaration();
  auto second = builder.reserveDeclaration();
  auto record = variable();
  record.owner = second;
  builder.complete(first, record);
  record.owner = first;
  builder.complete(second, record);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Complete structural types reuse a canonical identity for specialization
 * keys. */
TEST_F(Tooling_Frontend_SemanticStorage, InternsEqualTypes) {
  auto record = builder.type(integer);
  EXPECT_EQ(builder.internType(record), integer);
  record.name = "i64";
  EXPECT_NE(builder.internType(record), integer);
  EXPECT_NO_THROW(builder.publish());
}

/** A builder query returns a copy, so retained edits cannot change storage. */
TEST_F(Tooling_Frontend_SemanticStorage, BuilderQueriesAreDetached) {
  auto record = builder.type(integer);
  record.name = "changed";
  EXPECT_EQ(builder.type(integer).name, "i32");
}

/** Repeated reservations cannot introduce aliases for canonical type
 * identities. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsDuplicateTypes) {
  auto duplicate = builder.reserveType();
  builder.complete(duplicate, builder.type(integer));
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
  auto record = variable();
  record.kind = DeclarationKind::Function;
  record.type = signature;
  record.definition = DefinitionKind::Imported;
  builder.complete(callee, record);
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
  builder.complete(first, variable());
  builder.complete(second, variable());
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
  auto record = variable();
  record.kind = DeclarationKind::Function;
  record.type = {};
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{"serialized-template", {}};
  builder.complete(generic, record);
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
  record.body = body;
  record.specialization = Specialization{generic, {}, {integer}, std::nullopt};
  builder.complete(concrete, record);
  EXPECT_EQ(builder.findSpecialization(*record.specialization), concrete);
  auto emptyPack = *record.specialization;
  emptyPack.variadic = std::vector<TypeId>{};
  EXPECT_FALSE(builder.findSpecialization(emptyPack));
  auto program = builder.publish();
  EXPECT_EQ(program->tree().node(body).origin.instance, concrete);
  EXPECT_EQ(program->declarations().get(concrete).specialization->origin,
            generic);
}

/** Two declarations cannot publish the same concrete specialization. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsDuplicateSpecialization) {
  auto generic = builder.reserveDeclaration();
  auto record = variable();
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{"serialized-template", {}};
  builder.complete(generic, record);
  record.definition = DefinitionKind::Data;
  record.generic.reset();
  record.specialization = Specialization{generic, {}, {integer}, std::nullopt};
  builder.complete(builder.reserveDeclaration(), record);
  builder.complete(builder.reserveDeclaration(), record);
  EXPECT_THROW(builder.publish(), SunError);
}

/** Program IDs are never reused, even after their storage is gone.
 */
TEST_F(Tooling_Frontend_SemanticStorage, DestroyedProgramIdsCannotBeReused) {
  TypeId stale;
  {
    SemanticProgramBuilder previous;
    stale = previous.internType(TypeRecord{});
    auto published = previous.publish();
  }
  EXPECT_EQ(stale.index(), integer.index());
  EXPECT_NE(stale, integer);
  auto program = builder.publish();
  EXPECT_THROW(program->types().get(stale), SunError);
}

/** Traversal follows operand order even when nodes were allocated differently.
 */
TEST_F(Tooling_Frontend_SemanticStorage, TreePreservesChildOrder) {
  auto first = constant();
  auto second = constant();
  auto body = block({second, first});
  auto program = builder.publish();
  EXPECT_EQ(program->tree().children(body),
            (std::vector<NodeId>{second, first}));
  EXPECT_TRUE(program->tree().children(first).empty());
}

/** Tree lookup and traversal reject IDs from another program. */
TEST_F(Tooling_Frontend_SemanticStorage, TreeRejectsForeignNodes) {
  SemanticProgramBuilder other;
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
  EXPECT_EQ(program->tree().children(id), std::vector<NodeId>{value});
}

/** An explicit walk selects handlers by kind and follows block operands. */
TEST_F(Tooling_Frontend_SemanticStorage, WalksTreeByNodeKind) {
  auto value = constant();
  auto body = block({value});
  auto program = builder.publish();
  std::vector<NodeId> visited;
  const auto walk = [&](const auto& self, NodeId id) -> void {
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
  EXPECT_EQ(visited, (std::vector<NodeId>{body, value}));
}

/** An ordinary top-level function is not a constructor for a primitive type. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsUnownedConstructor) {
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = integer;
  auto function = variable();
  function.kind = DeclarationKind::Function;
  function.definition = DefinitionKind::Imported;
  function.type = builder.internType(signature);
  auto callee = builder.reserveDeclaration();
  builder.complete(callee, function);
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
  auto function = variable();
  function.kind = DeclarationKind::Function;
  function.definition = DefinitionKind::Imported;
  function.type = builder.internType(signature);
  auto callee = builder.reserveDeclaration();
  builder.complete(callee, function);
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
  auto record = variable();
  record.kind = DeclarationKind::Function;
  record.type = {};
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{"serialized-template", {}};
  builder.complete(generic, record);
  auto instance = variable();
  instance.specialization =
      Specialization{generic, {}, {integer}, std::nullopt};
  builder.complete(builder.reserveDeclaration(), instance);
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
  type.members = {constructor};
  builder.complete(nominal, type);
  auto record = variable();
  record.kind = DeclarationKind::Class;
  record.type = nominal;
  builder.complete(owner, record);
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.result = voidType;
  record.kind = DeclarationKind::Function;
  record.owner = owner;
  record.type = builder.internType(signature);
  record.definition = DefinitionKind::Imported;
  builder.complete(constructor, record);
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
  auto function = variable();
  function.kind = DeclarationKind::Function;
  function.definition = DefinitionKind::Imported;
  function.type = builder.internType(signature);
  auto callee = builder.reserveDeclaration();
  builder.complete(callee, function);
  builder.complete(
      builder.reserveNode(),
      ClosureNode{
          function.type, ValueCategory::Value, {source, {}, {}}, callee});
  EXPECT_NO_THROW(builder.publish());
}

/** A generic origin must be a separate declaration from its instance. */
TEST_F(Tooling_Frontend_SemanticStorage, RejectsSelfSpecialization) {
  auto generic = builder.reserveDeclaration();
  auto record = variable();
  record.definition = DefinitionKind::Template;
  record.generic = TemplateRecord{"serialized-template", {}};
  record.specialization = Specialization{generic, {}, {integer}, std::nullopt};
  builder.complete(generic, record);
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
  EXPECT_EQ(branch.children(), (std::vector<NodeId>{condition, thenBlock}));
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
  NodeId node;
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

}  // namespace
