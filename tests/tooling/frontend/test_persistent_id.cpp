#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declarations/definition_kind.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/declarations/records/field_declaration_record.h"
#include "semantic_analysis/declarations/records/module_declaration_record.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/semantic_analysis_state.h"
#include "semantic_analysis/type_registry.h"
#include "support/error.h"
#include "types/function_type.h"
#include "types/lambda_type.h"
#include "types/reference_type.h"
#include "types/type.h"
#include "types/type_factory.h"

using sun::semantic_analysis::DeclarationKind;
using sun::semantic_analysis::DeclarationRegistry;
using sun::semantic_analysis::SemanticAnalysisState;
using sun::semantic_analysis::TypeRegistry;
using sun::types::TypePtr;
using sun::types::Types;

/** Keeps test fixtures and helpers local to this source file. */
namespace {
using sun::semantic_analysis::PersistentDeclarationId;
using sun::semantic_analysis::PersistentTypeId;

/** A fixed artifact identity for persistent encoding regression tests. */
const std::string bundle(64, 'a');
}  // namespace

TEST(Tooling_Frontend_PersistentIdentity, symbols_have_a_frozen_encoding) {
  auto key = PersistentDeclarationId::original(bundle, 6);
  EXPECT_EQ(
      key.symbol("function"),
      "_SUN2_532f89bcc24369a91597d73592397013b4bc95c4ab42ba2accb6d2c682c04183");
  EXPECT_NE(key.symbol("function"), key.symbol("type"));
  EXPECT_EQ(key, PersistentDeclarationId::original(bundle, 6));
}

TEST(Tooling_Frontend_PersistentIdentity,
     artifact_and_declaration_both_matter) {
  auto key = PersistentDeclarationId::original(bundle, 6);
  EXPECT_NE(key.symbol("function"),
            PersistentDeclarationId::original(bundle, 7).symbol("function"));
  EXPECT_NE(key.symbol("function"),
            PersistentDeclarationId::original(std::string(64, 'b'), 6)
                .symbol("function"));
  EXPECT_ANY_THROW(PersistentDeclarationId::original("short", 6));
  EXPECT_ANY_THROW(PersistentDeclarationId::original(bundle, 0));
  EXPECT_ANY_THROW(PersistentDeclarationId().symbol("function"));
}

TEST(Tooling_Frontend_PersistentIdentity,
     instances_use_structural_type_arguments) {
  auto origin = PersistentDeclarationId::original(bundle, 6);
  auto i32 = PersistentTypeId::primitive("i32");
  auto boolean = PersistentTypeId::primitive("bool");
  auto a = PersistentDeclarationId::specialization(origin, {i32});
  auto b = PersistentDeclarationId::specialization(origin, {boolean});
  EXPECT_NE(a.symbol("function"), b.symbol("function"));
  EXPECT_EQ(a, PersistentDeclarationId::specialization(origin, {i32}));
  EXPECT_NE(PersistentDeclarationId::specialization(
                origin, {i32}, std::vector<PersistentTypeId>{boolean})
                .symbol("function"),
            PersistentDeclarationId::specialization(origin, {i32, boolean})
                .symbol("function"));
  auto local = PersistentDeclarationId::original(bundle, 8);
  EXPECT_NE(PersistentDeclarationId::inInstance(local, a).symbol("type"),
            PersistentDeclarationId::inInstance(local, b).symbol("type"));
}

TEST(Tooling_Frontend_PersistentIdentity,
     type_properties_cannot_be_lost_in_spelling) {
  auto i32 = PersistentTypeId::primitive("i32");
  EXPECT_FALSE(PersistentTypeId::reference(i32, true) ==
               PersistentTypeId::reference(i32, false));
  EXPECT_FALSE(PersistentTypeId::pointer(i32, true) ==
               PersistentTypeId::pointer(i32, false));
  EXPECT_FALSE(PersistentTypeId::array(i32, {3}) ==
               PersistentTypeId::array(i32, {5}));
  EXPECT_FALSE(PersistentTypeId::array(i32, {2, 3}) ==
               PersistentTypeId::array(i32, {23}));
  EXPECT_FALSE(PersistentTypeId::function(i32, {i32}, true) ==
               PersistentTypeId::function(i32, {i32}, false));
  EXPECT_FALSE(
      PersistentTypeId::nominal(PersistentDeclarationId::original(bundle, 2)) ==
      PersistentTypeId::nominal(PersistentDeclarationId::original(bundle, 3)));
  EXPECT_ANY_THROW(PersistentTypeId::primitive("Point"));
}

TEST(Tooling_Frontend_PersistentIdentity,
     generated_keys_delimit_role_and_slot) {
  auto origin = PersistentDeclarationId::original(bundle, 6);
  EXPECT_NE(PersistentDeclarationId::generated(origin, "wrapper", 12)
                .symbol("function"),
            PersistentDeclarationId::generated(origin, "wrapper1", 2)
                .symbol("function"));
  EXPECT_ANY_THROW(PersistentDeclarationId::generated(origin, "", 1));
}

TEST(Tooling_Frontend_PersistentIdentity,
     one_persistent_id_has_one_session_identity) {
  auto key = PersistentDeclarationId::original(bundle, 6);
  DeclarationRegistry table;
  auto first = table.registerDeclaration(DeclarationKind::Function, "first");
  auto second = table.registerDeclaration(DeclarationKind::Function, "second");
  table.bindPersistentId(first, key);
  EXPECT_EQ(table.findDeclarationByPersistentId(key), first);
  EXPECT_NO_THROW(table.bindPersistentId(first, key));
  EXPECT_ANY_THROW(table.bindPersistentId(second, key));
  EXPECT_ANY_THROW(table.bindPersistentId(
      first, PersistentDeclarationId::original(bundle, 7)));
  EXPECT_FALSE(table.getPersistentId(second));
  DeclarationRegistry another;
  another.registerDeclaration(DeclarationKind::Variable, "unrelated");
  auto imported =
      another.registerDeclaration(DeclarationKind::Function, "first");
  another.bindPersistentId(imported, key);
  EXPECT_NE(first, imported);
  EXPECT_EQ(table.getPersistentId(first), another.getPersistentId(imported));
}

TEST(Tooling_Frontend_PersistentIdentity,
     semantic_instances_ignore_allocation_order) {
  auto make = [&](bool reverse) {
    SemanticAnalysisState registryResults;
    TypeRegistry& registry = *registryResults.types;
    auto& table = registryResults.declarationRegistry;
    if (reverse) {
      table.registerDeclaration(DeclarationKind::Variable, "unrelated");
    }
    auto source = table.registerDeclaration(DeclarationKind::Class, "Box");
    auto argument =
        table.registerDeclaration(DeclarationKind::Class, "Private");
    table.bindPersistentId(source,
                           PersistentDeclarationId::original(bundle, 1));
    table.bindPersistentId(argument,
                           PersistentDeclarationId::original(bundle, 2));
    auto nominal = registry.getClass(argument);
    nominal->addField("recursive", Types::RawPointer(nominal));
    if (reverse) {
      registry.specialize({source, {}, {Types::Bool()}, std::nullopt});
    }
    auto instance = registry.specialize({source, {}, {nominal}, std::nullopt});
    return PersistentDeclarationId::fromDeclaration(instance, table);
  };
  EXPECT_EQ(make(false), make(true));
}

TEST(Tooling_Frontend_PersistentIdentity,
     semantic_packs_and_enclosing_owners_are_distinct) {
  SemanticAnalysisState registryResults;
  TypeRegistry& registry = *registryResults.types;
  auto& table = registryResults.declarationRegistry;
  auto source = table.registerDeclaration(DeclarationKind::Function, "apply");
  auto owner = table.registerDeclaration(DeclarationKind::Class, "Owner");
  table.bindPersistentId(source, PersistentDeclarationId::original(bundle, 1));
  table.bindPersistentId(owner, PersistentDeclarationId::original(bundle, 2));
  auto absent = registry.specialize({source, {}, {}, std::nullopt});
  auto empty = registry.specialize({source, {}, {}, std::vector<TypePtr>{}});
  auto enclosed = registry.specialize({source, owner, {}, std::nullopt});
  auto key = [&](sun::semantic_analysis::DeclarationId id) {
    return PersistentDeclarationId::fromDeclaration(id, table).symbol(
        "function");
  };
  EXPECT_NE(key(absent), key(empty));
  EXPECT_NE(key(absent), key(enclosed));
  auto parameter =
      table.registerDeclaration(DeclarationKind::Parameter, "args", source);
  table.bindPersistentId(parameter,
                         PersistentDeclarationId::original(bundle, 3));
  auto first =
      table.registerDeclaration(DeclarationKind::Parameter, "args.0", enclosed,
                                {}, {}, parameter, "variadic-element", 0);
  auto second =
      table.registerDeclaration(DeclarationKind::Parameter, "args.1", enclosed,
                                {}, {}, parameter, "variadic-element", 1);
  EXPECT_NE(key(first), key(second));
}

TEST(Tooling_Frontend_PersistentIdentity,
     semantic_type_encoding_matches_identity) {
  DeclarationRegistry table;
  auto i32 = Types::Int32();
  auto lambda =
      std::make_shared<sun::types::LambdaType>(i32, std::vector<TypePtr>{i32});
  auto borrowed =
      std::make_shared<sun::types::LambdaType>(i32, std::vector<TypePtr>{i32});
  borrowed->setHasRefCaptures(true);
  std::vector<TypePtr> types{i32,
                             Types::Bool(),
                             Types::Slice(),
                             Types::NullPointer(),
                             Types::RawPointer(i32),
                             Types::StaticPointer(i32),
                             Types::Reference(i32),
                             Types::Reference(i32, false),
                             Types::Array(i32, {}),
                             Types::Array(i32, {2, 3}),
                             Types::Array(i32, {3, 2}),
                             Types::Array(Types::RawPointer(i32), {2}),
                             Types::Array(Types::StaticPointer(i32), {2}),
                             Types::Reference(Types::RawPointer(i32)),
                             Types::Reference(Types::StaticPointer(i32)),
                             std::make_shared<sun::types::FunctionType>(
                                 i32, std::vector<TypePtr>{i32}),
                             std::make_shared<sun::types::FunctionType>(
                                 i32, std::vector<TypePtr>{i32}, true),
                             std::make_shared<sun::types::FunctionType>(
                                 i32, std::vector<TypePtr>{i32}, false, true),
                             lambda,
                             borrowed};
  for (size_t i = 0; i < types.size(); ++i) {
    for (size_t j = 0; j < types.size(); ++j) {
      SCOPED_TRACE(std::to_string(i) + "," + std::to_string(j));
      sun::semantic_analysis::SpecializationKey left{
          {}, {}, {types[i]}, std::nullopt};
      sun::semantic_analysis::SpecializationKey right{
          {}, {}, {types[j]}, std::nullopt};
      EXPECT_EQ(left == right,
                PersistentTypeId::fromType(*types[i], table) ==
                    PersistentTypeId::fromType(*types[j], table));
    }
  }
  auto lifetime = PersistentTypeId::fromType(*borrowed, table);
  borrowed->setLifetimeName("renamed");
  EXPECT_EQ(lifetime, PersistentTypeId::fromType(*borrowed, table));
  auto reference = std::make_shared<sun::types::ReferenceType>(i32);
  auto refKey = PersistentTypeId::fromType(*reference, table);
  reference->setLifetimeName("different");
  reference->setClassLifetimeArgs({"a", "b"});
  EXPECT_EQ(refKey, PersistentTypeId::fromType(*reference, table));
}

TEST(Tooling_Frontend_PersistentIdentity,
     semantic_conversion_rejects_missing_and_foreign_identity) {
  SemanticAnalysisState registryResults;
  TypeRegistry& registry = *registryResults.types;
  auto& table = registryResults.declarationRegistry;
  auto id = table.registerDeclaration(DeclarationKind::Class, "Private");
  auto type = registry.getClass(id);
  EXPECT_ANY_THROW(PersistentTypeId::fromType(*type, table));
  table.bindPersistentId(id, PersistentDeclarationId::original(bundle, 1));
  EXPECT_NO_THROW(PersistentTypeId::fromType(*type, table));
  SemanticAnalysisState otherResults;
  TypeRegistry& other = *otherResults.types;
  auto otherId = otherResults.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Private");
  EXPECT_NE(id, otherId);
  otherResults.declarationRegistry.bindPersistentId(
      otherId, PersistentDeclarationId::original(bundle, 1));
  EXPECT_ANY_THROW(
      PersistentTypeId::fromType(*type, otherResults.declarationRegistry));
  EXPECT_ANY_THROW(
      PersistentTypeId::fromType(*Types::TypeParameter("T"), table));
}

TEST(Tooling_Frontend_PersistentIdentity,
     pack_presence_and_unsafe_symbols_are_frozen) {
  auto origin = PersistentDeclarationId::original(bundle, 6);
  auto i32 = PersistentTypeId::primitive("i32");
  EXPECT_EQ(
      PersistentDeclarationId::specialization(origin, {i32}).symbol("function"),
      "_SUN2_0e224728710e10bd1f2e841c767ccc5f273831270fa00834de6fe0e5e8b84309");
  EXPECT_EQ(
      PersistentDeclarationId::specialization(origin, {i32},
                                              std::vector<PersistentTypeId>{})
          .symbol("function"),
      "_SUN2_d122177129d15736d046d25a289705eb1fa48c913845c3de747dddd7c70529c8");
  auto callable =
      PersistentTypeId::function(i32, {i32}, false, false, false, true);
  EXPECT_EQ(
      PersistentDeclarationId::specialization(origin, {callable})
          .symbol("function"),
      "_SUN2_993319d1140aedadeeb60e0e17b7eb5be858bc35960784b6929fd5607a966e77");
}

TEST(Tooling_Frontend_PersistentIdentity,
     interned_instances_preserve_nested_pointer_layouts) {
  SemanticAnalysisState registryResults;
  TypeRegistry& registry = *registryResults.types;
  auto source = registryResults.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Box");
  auto raw = Types::Array(Types::RawPointer(Types::Int32()), {2});
  auto immortal = Types::Array(Types::StaticPointer(Types::Int32()), {2});
  auto first = registry.specialize({source, {}, {raw}, std::nullopt});
  auto second = registry.specialize({source, {}, {immortal}, std::nullopt});
  EXPECT_NE(first, second);
  EXPECT_EQ(first, registry.specialize({source, {}, {raw}, std::nullopt}));
  EXPECT_EQ(second,
            registry.specialize({source, {}, {immortal}, std::nullopt}));
}

/** Identifier spelling does not encode declaration semantics. */
TEST(Tooling_Frontend_PersistentIdentity, keys_are_opaque) {
  for (const auto* value :
       {"arbitrary identifier", "$hash$_0", "01", "specialization"}) {
    EXPECT_EQ(PersistentDeclarationId::fromString(value).encoding(), value);
  }
  EXPECT_ANY_THROW(PersistentDeclarationId::fromString(""));
}

TEST(Tooling_Frontend_PersistentIdentity, imported_ownership_is_interned_once) {
  auto owner = PersistentDeclarationId::original(bundle, 1).encoding();
  auto child = PersistentDeclarationId::original(bundle, 2).encoding();
  std::vector<sun::semantic_analysis::LibraryDeclarationRecord> records{
      {owner, static_cast<uint32_t>(DeclarationKind::Module), "lib", {}, {}},
      {child, static_cast<uint32_t>(DeclarationKind::Function), "read", owner,
       owner}};
  DeclarationRegistry first, second;
  second.registerDeclaration(DeclarationKind::Variable, "unrelated");
  first.importLibraryDeclarationRecords(records);
  second.importLibraryDeclarationRecords(records);
  auto firstId = first.findDeclarationByPersistentId(
      PersistentDeclarationId::fromString(child));
  auto secondId = second.findDeclarationByPersistentId(
      PersistentDeclarationId::fromString(child));
  EXPECT_NE(firstId, secondId);
  EXPECT_EQ(PersistentDeclarationId::fromDeclaration(firstId, first),
            PersistentDeclarationId::fromDeclaration(secondId, second));
  auto size = first.getDeclarationCount();
  first.importLibraryDeclarationRecords(records);
  EXPECT_EQ(first.getDeclarationCount(), size);
  records[1].name = "conflicting";
  EXPECT_ANY_THROW(first.importLibraryDeclarationRecords(records));
  records[1].name = "read";
  records[1].owner = PersistentDeclarationId::original(bundle, 9).encoding();
  EXPECT_ANY_THROW(first.importLibraryDeclarationRecords(records));
}

/** Derived identities remain deterministic without a category suffix. */
TEST(Tooling_Frontend_PersistentIdentity, derived_keys_are_opaque_hashes) {
  auto source = PersistentDeclarationId::fromString("template");
  auto instance = PersistentDeclarationId::specialization(source, {});
  EXPECT_EQ(PersistentDeclarationId::fromString(instance.encoding()), instance);
  EXPECT_EQ(instance.encoding().size(), 65);
  EXPECT_EQ(instance.encoding().find("$_"), std::string::npos);
  EXPECT_EQ(instance, PersistentDeclarationId::specialization(source, {}));
  EXPECT_NE(instance, PersistentDeclarationId::inInstance(source, source));
  EXPECT_NE(instance,
            PersistentDeclarationId::generated(source, "instance", 0));
}

/** Import order follows explicit links even when key and input order disagree.
 */
TEST(Tooling_Frontend_PersistentIdentity, opaque_records_restore_ownership) {
  using Record = sun::semantic_analysis::LibraryDeclarationRecord;
  const auto module = static_cast<uint32_t>(DeclarationKind::Module);
  const auto function = static_cast<uint32_t>(DeclarationKind::Function);
  std::vector<Record> records{
      {"first", function, "read", "last", "last", "artifact"},
      {"last", module, "lib", {}, {}, "artifact"}};
  DeclarationRegistry table;
  table.importLibraryDeclarationRecords(records);
  const auto child = table.findDeclarationByPersistentId(
      PersistentDeclarationId::fromString("first"));
  const auto owner = table.findDeclarationByPersistentId(
      PersistentDeclarationId::fromString("last"));
  EXPECT_EQ(table.getDeclarationRecord(child).owner, owner);
  EXPECT_EQ(table.getDeclarationRecord(child).module, owner);
  EXPECT_EQ(table.getDeclarationRecord(child).bundleHash, "artifact");
  EXPECT_NO_THROW(table.importLibraryDeclarationRecords(records));
  EXPECT_EQ(table.resolveImportedSyntaxDeclaration(
                "first", DeclarationKind::Function, "read"),
            child);
  EXPECT_ANY_THROW(table.resolveImportedSyntaxDeclaration(
      "first", DeclarationKind::Class, "read"));
  records[0].bundleHash = "different artifact";
  EXPECT_ANY_THROW(table.importLibraryDeclarationRecords(records));
}

/** Missing and cyclic ownership links are invalid regardless of key spelling.
 */
TEST(Tooling_Frontend_PersistentIdentity,
     invalid_ownership_graphs_are_rejected) {
  const auto kind = static_cast<uint32_t>(DeclarationKind::Module);
  DeclarationRegistry missing, cyclic, self;
  EXPECT_ANY_THROW(missing.importLibraryDeclarationRecords(
      {{"child", kind, "child", "absent", {}}}));
  EXPECT_ANY_THROW(cyclic.importLibraryDeclarationRecords(
      {{"a", kind, "a", "b", {}}, {"b", kind, "b", "a", {}}}));
  EXPECT_ANY_THROW(
      self.importLibraryDeclarationRecords({{"a", kind, "a", "a", {}}}));
}

/** A cyclic batch does not register even its independent declarations. */
TEST(Tooling_Frontend_PersistentIdentity,
     cyclic_batch_does_not_register_independent_records) {
  const auto kind = static_cast<uint32_t>(DeclarationKind::Module);
  DeclarationRegistry registry;
  EXPECT_THROW(
      registry.importLibraryDeclarationRecords({{"root", kind, "root", {}, {}},
                                                {"a", kind, "a", "b", {}},
                                                {"b", kind, "b", "a", {}}}),
      sun::support::SunError);
  EXPECT_EQ(registry.getDeclarationCount(), 0u);
}

/** Required identities are validated before any records in a batch are stored.
 */
TEST(Tooling_Frontend_PersistentIdentity,
     empty_identity_does_not_register_earlier_records) {
  const auto kind = static_cast<uint32_t>(DeclarationKind::Module);
  DeclarationRegistry registry;
  EXPECT_THROW(
      registry.importLibraryDeclarationRecords(
          {{"root", kind, "root", {}, {}}, {"", kind, "invalid", {}, {}}}),
      sun::support::SunError);
  EXPECT_EQ(registry.getDeclarationCount(), 0u);
}

/** Production specializations receive an ID as soon as the instance is
 * interned. */
TEST(Tooling_Frontend_PersistentIdentity,
     assigns_instance_id_before_body_analysis) {
  SemanticAnalysisState results;
  auto& table = results.declarationRegistry;
  auto generic =
      table.registerDeclaration(DeclarationKind::Function, "identity");
  auto source = PersistentDeclarationId::original(bundle, 2);
  table.bindPersistentId(generic, source);
  auto instance =
      results.types->specialize({generic, {}, {Types::Int32()}, std::nullopt});
  ASSERT_TRUE(table.getPersistentId(instance));
  EXPECT_EQ(*table.getPersistentId(instance),
            PersistentDeclarationId::specialization(
                source, {PersistentTypeId::primitive("i32")}));
}

/** Releasing frontend arguments preserves an instance's registry identity. */
TEST(Tooling_Frontend_PersistentIdentity,
     instance_identity_survives_frontend_release) {
  SemanticAnalysisState results;
  auto& registry = results.declarationRegistry;
  const auto source =
      registry.registerDeclaration(DeclarationKind::Function, "identity");
  registry.bindPersistentId(source,
                            PersistentDeclarationId::original(bundle, 2));
  const auto instance =
      results.specialize({source, {}, {Types::Int32()}, std::nullopt});
  const auto identity = registry.getPersistentId(instance);
  ASSERT_TRUE(identity);
  ASSERT_TRUE(results.getDeclarationConstruction(instance).specialization);

  results.declarations.clear();
  results.types->clear();

  EXPECT_EQ(registry.getSpecializationOrigin(instance), source);
  EXPECT_EQ(registry.getPersistentId(instance), identity);
  EXPECT_EQ(results.specialize({source, {}, {Types::Int32()}, std::nullopt}),
            instance);
}

/** Assigning original IDs wakes already-reserved instances and their generated
 * members. */
TEST(Tooling_Frontend_PersistentIdentity,
     source_assignment_wakes_generated_declarations) {
  SemanticAnalysisState results;
  auto& table = results.declarationRegistry;
  auto generic = table.registerDeclaration(DeclarationKind::Class, "Box");
  auto fieldOrigin =
      table.registerDeclaration(DeclarationKind::Field, "value", generic);
  auto instance =
      results.types->specialize({generic, {}, {Types::Int32()}, std::nullopt});
  auto field = table.registerDeclaration(DeclarationKind::Field, "value",
                                         instance, {}, {}, fieldOrigin);
  EXPECT_FALSE(table.getPersistentId(instance));
  EXPECT_FALSE(table.getPersistentId(field));
  sun::semantic_analysis::program::SemanticUnitBuilder builder(table);
  builder.reserveDeclaration(field);
  sun::semantic_analysis::FieldDeclarationRecord definition;
  definition.name = "value";
  definition.owner = instance;
  builder.defineDeclaration(field, definition);
  table.bindPersistentId(generic, PersistentDeclarationId::original(bundle, 2));
  ASSERT_TRUE(table.getPersistentId(instance));
  EXPECT_FALSE(table.getPersistentId(field));
  auto source = PersistentDeclarationId::original(bundle, 3);
  table.bindPersistentId(fieldOrigin, source);
  ASSERT_TRUE(table.getPersistentId(field));
  EXPECT_EQ(*table.getPersistentId(field),
            PersistentDeclarationId::inInstance(
                source, *table.getPersistentId(instance)));
}

/** A caller cannot supply an unrelated ID while an instance waits for its
 * source. */
TEST(Tooling_Frontend_PersistentIdentity, cannot_override_waiting_instance_id) {
  SemanticAnalysisState results;
  auto& table = results.declarationRegistry;
  auto generic =
      table.registerDeclaration(DeclarationKind::Function, "identity");
  auto instance =
      results.types->specialize({generic, {}, {Types::Int32()}, std::nullopt});
  EXPECT_ANY_THROW(table.bindPersistentId(
      instance, PersistentDeclarationId::original(bundle, 9)));
  EXPECT_FALSE(table.getPersistentId(instance));
  table.bindPersistentId(generic, PersistentDeclarationId::original(bundle, 2));
  ASSERT_TRUE(table.getPersistentId(instance));
}

/** Repeated preparation of a generic member must reuse its original binder ID.
 */
TEST(Tooling_Frontend_PersistentIdentity,
     reuses_generated_binders_before_id_assignment) {
  DeclarationRegistry table;
  auto owner = table.registerDeclaration(DeclarationKind::Function, "method");
  auto origin = table.registerDeclaration(DeclarationKind::TypeParameter, "T");
  auto first = table.registerDeclaration(DeclarationKind::TypeParameter, "T",
                                         owner, {}, {}, origin);
  auto second = table.registerDeclaration(DeclarationKind::TypeParameter, "T",
                                          owner, {}, {}, origin);
  EXPECT_EQ(first, second);
  EXPECT_FALSE(table.getPersistentId(first));
  table.bindPersistentId(owner, PersistentDeclarationId::original(bundle, 2));
  table.bindPersistentId(origin, PersistentDeclarationId::original(bundle, 3));
  ASSERT_TRUE(table.getPersistentId(first));
  EXPECT_EQ(table.findDeclarationByPersistentId(*table.getPersistentId(first)),
            first);
}

/** Regenerating an exported default reuses the declaration restored from its
 * bundle. */
TEST(Tooling_Frontend_PersistentIdentity,
     reuses_imported_generated_declaration) {
  DeclarationRegistry table;
  auto owner = table.registerDeclaration(DeclarationKind::Class, "Owner");
  auto origin = table.registerDeclaration(DeclarationKind::Function, "read");
  auto ownerId = PersistentDeclarationId::original(bundle, 2);
  auto originId = PersistentDeclarationId::original(bundle, 3);
  table.bindPersistentId(owner, ownerId);
  table.bindPersistentId(origin, originId);
  auto persistentId = PersistentDeclarationId::inInstance(originId, ownerId);
  auto imported = table.importLibraryDeclaration(
      persistentId, DeclarationKind::Function, "read", owner, {}, bundle);
  auto count = table.getDeclarationCount();
  auto generated = table.registerDeclaration(DeclarationKind::Function, "read",
                                             owner, {}, {}, origin);
  EXPECT_EQ(generated, imported);
  EXPECT_EQ(table.getDeclarationCount(), count);
  EXPECT_EQ(table.getDeclarationRecord(generated).generatedOrigin, origin);
  EXPECT_EQ(table.getDeclarationRecord(generated).bundleHash, bundle);
  EXPECT_EQ(table.registerDeclaration(DeclarationKind::Function, "read", owner,
                                      {}, {}, origin),
            imported);
}

/** Repeated artifact imports return the handle already used by the session. */
TEST(Tooling_Frontend_DeclarationRegistry, ReusesImportedIdentity) {
  sun::semantic_analysis::DeclarationRegistry registry;
  auto key = PersistentDeclarationId::original(bundle, 2);
  auto first = registry.importPersistentIdentity(key);
  EXPECT_EQ(registry.importPersistentIdentity(key), first);
  EXPECT_EQ(registry.findDeclarationByPersistentId(key), first);
}

/** Later assignments cannot change a previously published declaration. */
TEST(Tooling_Frontend_DeclarationRegistry,
     PublicationDoesNotObserveLaterAssignments) {
  namespace program = sun::semantic_analysis::program;
  DeclarationRegistry registry;
  auto id = registry.getOrCreateModule("example");
  program::SemanticUnitBuilder builder(registry);
  builder.reserveDeclaration(id);
  sun::semantic_analysis::ModuleDeclarationRecord record;
  record.name = "example";
  record.definition = sun::semantic_analysis::DefinitionKind::Imported;
  builder.defineDeclaration(id, record);
  auto published = builder.publish();
  registry.bindSourceIdentity(id, bundle, 2);
  EXPECT_FALSE(published->declarations().get(id).persistentId);
  EXPECT_TRUE(registry.getPersistentId(id));
}

/** Interrupted editor results retain declaration keys independently of the
 * registry. */
TEST(Tooling_Frontend_DeclarationRegistry, EditorSnapshotOwnsDeclarationKeys) {
  namespace program = sun::semantic_analysis::program;
  std::unique_ptr<const program::SemanticSnapshot> snapshot;
  sun::semantic_analysis::DeclarationId id;
  auto key = PersistentDeclarationId::original(bundle, 2);
  {
    DeclarationRegistry registry;
    id = registry.getOrCreateModule("example");
    registry.bindPersistentId(id, key);
    program::SemanticUnitBuilder builder(registry);
    builder.reserveDeclaration(id);
    sun::semantic_analysis::ModuleDeclarationRecord record;
    record.definition = sun::semantic_analysis::DefinitionKind::Imported;
    builder.defineDeclaration(id, record);
    snapshot = builder.takeSnapshot();
  }
  ASSERT_NE(snapshot->declaration(id), nullptr);
  EXPECT_EQ(snapshot->declaration(id)->persistentId, key);
}

/** A nested reference recipe waits for the nominal argument's artifact key. */
TEST(Tooling_Frontend_DeclarationRegistry, ResolvesNestedNominalArgument) {
  using sun::semantic_analysis::IdentityType;
  sun::semantic_analysis::DeclarationRegistry registry;
  auto origin = registry.allocateDeclarationId();
  auto nominal = registry.allocateDeclarationId();
  auto instance = registry.allocateDeclarationId();
  IdentityType argument;
  argument.kind = IdentityType::Kind::Reference;
  argument.children.emplace_back();
  argument.children.back().kind = IdentityType::Kind::Nominal;
  argument.children.back().declaration = nominal;
  registry.registerSpecialization(instance, origin, {}, {argument});
  EXPECT_TRUE(registry.isSpecialization(instance));
  EXPECT_EQ(registry.getSpecializationOrigin(instance), origin);
  registry.bindSourceIdentity(origin, bundle, 2);
  EXPECT_FALSE(registry.getPersistentId(instance));
  registry.bindSourceIdentity(nominal, bundle, 3);
  EXPECT_EQ(
      registry.requirePersistentId(instance),
      PersistentDeclarationId::specialization(
          registry.requirePersistentId(origin),
          {PersistentTypeId::reference(
              PersistentTypeId::nominal(registry.requirePersistentId(nominal)),
              false)}));
}

/** Semantic publication retains registry identities without retaining analysis.
 */
TEST(Tooling_Frontend_DeclarationRegistry, FrontendAndBuilderShareIdentity) {
  namespace program = sun::semantic_analysis::program;
  std::unique_ptr<const program::SemanticUnit> published;
  sun::semantic_analysis::DeclarationId id;
  {
    SemanticAnalysisState results;
    id = results.declarationRegistry.getOrCreateModule("example");
    program::SemanticUnitBuilder builder(results.declarationRegistry);
    EXPECT_EQ(builder.reserveDeclaration(id), id);
    sun::semantic_analysis::ModuleDeclarationRecord record;
    record.name = "example";
    record.definition = sun::semantic_analysis::DefinitionKind::Imported;
    builder.defineDeclaration(id, record);
    results.declarationRegistry.bindSourceIdentity(id, bundle, 2);
    EXPECT_EQ(builder.declarationRegistry().getPersistentId(id),
              results.declarationRegistry.getPersistentId(id));
    published = builder.publish();
  }
  EXPECT_EQ(published->persistentId(id),
            PersistentDeclarationId::original(bundle, 2));
  EXPECT_EQ(published->declarations().get(id).name, "example");
  EXPECT_EQ(published->linkerSymbol(id, "module"),
            PersistentDeclarationId::original(bundle, 2).symbol("module"));
}

/** A previously assigned original key cannot masquerade as an unresolved
 * instance. */
TEST(Tooling_Frontend_DeclarationRegistry,
     RejectsOriginalKeyForWaitingInstance) {
  sun::semantic_analysis::DeclarationRegistry registry;
  auto origin = registry.allocateDeclarationId();
  auto instance = registry.importPersistentIdentity(
      PersistentDeclarationId::original(bundle, 2));
  EXPECT_ANY_THROW(registry.registerSpecialization(instance, origin, {}, {}));
  EXPECT_FALSE(registry.hasPersistentIdentityInputs(instance));
}

/** Publication refreshes nominal type encodings after frontend key assignment.
 */
TEST(Tooling_Frontend_DeclarationRegistry,
     FrontendAssignmentReachesPublishedTypes) {
  namespace program = sun::semantic_analysis::program;
  SemanticAnalysisState results;
  auto id = results.declarationRegistry.registerDeclaration(
      DeclarationKind::Class, "Person");
  program::SemanticUnitBuilder builder(results.declarationRegistry);
  builder.reserveDeclaration(id);
  program::TypeRecord nominal;
  nominal.kind = program::TypeKind::Nominal;
  nominal.declaration = id;
  auto type = builder.internType(nominal);
  program::TypeRecord reference;
  reference.kind = program::TypeKind::Reference;
  reference.element = type;
  auto ref = builder.internType(reference);
  sun::semantic_analysis::ClassDeclarationRecord record;
  record.name = "Person";
  record.definition = sun::semantic_analysis::DefinitionKind::Imported;
  record.type = type;
  builder.defineDeclaration(id, record);
  results.declarationRegistry.bindSourceIdentity(id, bundle, 2);
  auto published = builder.publish();
  EXPECT_EQ(published->persistentId(ref),
            PersistentTypeId::reference(
                PersistentTypeId::nominal(
                    results.declarationRegistry.requirePersistentId(id)),
                false));
}

/** Completed records cannot inject artifact keys outside registry assignment.
 */
TEST(Tooling_Frontend_DeclarationRegistry, PublicationUsesRegistryKey) {
  namespace program = sun::semantic_analysis::program;
  DeclarationRegistry registry;
  auto id = registry.getOrCreateModule("example");
  registry.bindSourceIdentity(id, bundle, 2);
  program::SemanticUnitBuilder builder(registry);
  builder.reserveDeclaration(id);
  sun::semantic_analysis::ModuleDeclarationRecord record;
  record.definition = sun::semantic_analysis::DefinitionKind::Imported;
  record.persistentId = PersistentDeclarationId::original(bundle, 3);
  builder.defineDeclaration(id, record);
  auto published = builder.publish();
  EXPECT_EQ(published->persistentId(id), registry.requirePersistentId(id));
}

/** Sharing an existing key with the builder preserves its artifact ownership.
 */
TEST(Tooling_Frontend_DeclarationRegistry, RebindingPreservesBundleOwnership) {
  DeclarationRegistry registry;
  auto id = registry.getOrCreateModule("example");
  registry.bindSourceIdentity(id, bundle, 2);
  sun::semantic_analysis::program::SemanticUnitBuilder builder(registry);
  EXPECT_NO_THROW(
      builder.reserveDeclaration(id, registry.requirePersistentId(id)));
  EXPECT_EQ(registry.getDeclarationRecord(id).bundleHash, bundle);
  EXPECT_ANY_THROW(registry.bindPersistentId(
      id, registry.requirePersistentId(id), std::string(64, 'b')));
}

/** An imported handle can acquire its source record without allocating a new
 * ID. */
TEST(Tooling_Frontend_DeclarationRegistry,
     AttachesImportedSourceToReservedIdentity) {
  DeclarationRegistry registry;
  auto key = PersistentDeclarationId::original(bundle, 2);
  auto id = registry.importPersistentIdentity(key);
  EXPECT_EQ(registry.importLibraryDeclaration(key, DeclarationKind::Function,
                                              "read", {}, {}, bundle),
            id);
  EXPECT_EQ(registry.getDeclarationRecord(id).name, "read");
  EXPECT_EQ(registry.getDeclarationRecord(id).bundleHash, bundle);
  EXPECT_EQ(registry.getDeclarationCount(), 1u);
}

/** Regenerated members attach to an already reserved artifact identity. */
TEST(Tooling_Frontend_DeclarationRegistry,
     AttachesGeneratedSourceToReservedIdentity) {
  DeclarationRegistry registry;
  auto owner = registry.registerDeclaration(DeclarationKind::Class, "Owner");
  auto origin = registry.registerDeclaration(DeclarationKind::Function, "read");
  registry.bindSourceIdentity(owner, bundle, 2);
  registry.bindSourceIdentity(origin, bundle, 3);
  auto key =
      PersistentDeclarationId::inInstance(registry.requirePersistentId(origin),
                                          registry.requirePersistentId(owner));
  auto id = registry.importPersistentIdentity(key);
  EXPECT_EQ(registry.registerDeclaration(DeclarationKind::Function, "read",
                                         owner, {}, {}, origin),
            id);
  EXPECT_EQ(registry.getDeclarationRecord(id).generatedOrigin, origin);
  EXPECT_EQ(registry.getDeclarationCount(), 3u);
}

/** A module restored onto a reserved identity remains reusable by source
 * lookup. */
TEST(Tooling_Frontend_DeclarationRegistry, ReopensModuleWithReservedIdentity) {
  DeclarationRegistry registry;
  auto key = PersistentDeclarationId::original(bundle, 2);
  auto id = registry.importPersistentIdentity(key);
  registry.importLibraryDeclaration(key, DeclarationKind::Module, "example", {},
                                    {}, bundle);
  EXPECT_EQ(registry.getOrCreateModule("example"), id);
  EXPECT_EQ(registry.getDeclarationCount(), 1u);
}

/** Reservation inputs move onto the record and still resolve when dependencies
 * arrive. */
TEST(Tooling_Frontend_DeclarationRegistry,
     ReservedIdentityInputsSurviveRecordDefinition) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry registry;
  const auto origin =
      registry.registerDeclaration(DeclarationKind::Class, "Box");
  const auto argument =
      registry.registerDeclaration(DeclarationKind::Class, "Value");
  const auto instance = registry.allocateDeclarationId();
  IdentityType argumentIdentity;
  argumentIdentity.kind = IdentityType::Kind::Nominal;
  argumentIdentity.declaration = argument;
  registry.registerSpecialization(instance, origin, {}, {argumentIdentity});

  program::SemanticUnitBuilder builder(registry);
  builder.reserveDeclaration(instance);
  ClassDeclarationRecord record;
  record.name = "Box";
  record.definition = DefinitionKind::Imported;
  builder.defineDeclaration(instance, record);
  const auto& canonical = registry.getDeclarationRecord(instance);
  ASSERT_TRUE(canonical.getSpecializationIdentity());
  EXPECT_EQ(canonical.getSpecializationIdentity()->source, origin);
  EXPECT_FALSE(registry.getPersistentId(instance));

  registry.bindSourceIdentity(origin, bundle, 2);
  EXPECT_FALSE(registry.getPersistentId(instance));
  registry.bindSourceIdentity(argument, bundle, 3);
  EXPECT_EQ(
      registry.requirePersistentId(instance),
      PersistentDeclarationId::specialization(
          registry.requirePersistentId(origin),
          {PersistentTypeId::nominal(registry.requirePersistentId(argument))}));
  auto snapshot = builder.takeSnapshot();
  ASSERT_NE(snapshot->declaration(instance), nullptr);
  ASSERT_TRUE(snapshot->declaration(instance)->getSpecializationIdentity());
  EXPECT_EQ(*snapshot->declaration(instance)->getSpecializationIdentity(),
            *canonical.getSpecializationIdentity());
}
