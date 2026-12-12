#include <gtest/gtest.h>

#include "semantic_analysis/analysis_results.h"
#include "semantic_analysis/declaration_table.h"
#include "semantic_analysis/persistent_id.h"
#include "types/types.h"

using sun::semantic_analysis::AnalysisResults;
using sun::semantic_analysis::DeclarationKind;
using sun::semantic_analysis::DeclarationTable;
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
  DeclarationTable table;
  auto first = table.add(DeclarationKind::Function, "first");
  auto second = table.add(DeclarationKind::Function, "second");
  table.bindPersistentId(first, key);
  EXPECT_EQ(table.findPersistentId(key), first);
  EXPECT_NO_THROW(table.bindPersistentId(first, key));
  EXPECT_ANY_THROW(table.bindPersistentId(second, key));
  EXPECT_ANY_THROW(table.bindPersistentId(
      first, PersistentDeclarationId::original(bundle, 7)));
  EXPECT_FALSE(table.get(second).persistentId);
  DeclarationTable another;
  another.add(DeclarationKind::Variable, "unrelated");
  auto imported = another.add(DeclarationKind::Function, "first");
  another.bindPersistentId(imported, key);
  EXPECT_NE(first, imported);
  EXPECT_EQ(table.get(first).persistentId, another.get(imported).persistentId);
}

TEST(Tooling_Frontend_PersistentIdentity,
     semantic_instances_ignore_allocation_order) {
  auto make = [&](bool reverse) {
    AnalysisResults registryResults;
    TypeRegistry& registry = *registryResults.types;
    auto& table = registryResults.declarations;
    if (reverse) {
      table.add(DeclarationKind::Variable, "unrelated");
    }
    auto source = table.add(DeclarationKind::Class, "Box");
    auto argument = table.add(DeclarationKind::Class, "Private");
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
  AnalysisResults registryResults;
  TypeRegistry& registry = *registryResults.types;
  auto& table = registryResults.declarations;
  auto source = table.add(DeclarationKind::Function, "apply");
  auto owner = table.add(DeclarationKind::Class, "Owner");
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
  auto parameter = table.add(DeclarationKind::Parameter, "args", source);
  table.bindPersistentId(parameter,
                         PersistentDeclarationId::original(bundle, 3));
  auto first = table.add(DeclarationKind::Parameter, "args.0", enclosed, {}, {},
                         parameter, "variadic-element", 0);
  auto second = table.add(DeclarationKind::Parameter, "args.1", enclosed, {},
                          {}, parameter, "variadic-element", 1);
  EXPECT_NE(key(first), key(second));
}

TEST(Tooling_Frontend_PersistentIdentity,
     semantic_type_encoding_matches_identity) {
  DeclarationTable table;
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
  AnalysisResults registryResults;
  TypeRegistry& registry = *registryResults.types;
  auto& table = registryResults.declarations;
  auto id = table.add(DeclarationKind::Class, "Private");
  auto type = registry.getClass(id);
  EXPECT_ANY_THROW(PersistentTypeId::fromType(*type, table));
  table.bindPersistentId(id, PersistentDeclarationId::original(bundle, 1));
  EXPECT_NO_THROW(PersistentTypeId::fromType(*type, table));
  AnalysisResults otherResults;
  TypeRegistry& other = *otherResults.types;
  auto otherId =
      otherResults.declarations.add(DeclarationKind::Class, "Private");
  EXPECT_EQ(id, otherId);
  otherResults.declarations.bindPersistentId(
      otherId, PersistentDeclarationId::original(bundle, 1));
  EXPECT_ANY_THROW(
      PersistentTypeId::fromType(*type, otherResults.declarations));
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
  AnalysisResults registryResults;
  TypeRegistry& registry = *registryResults.types;
  auto source = registryResults.declarations.add(DeclarationKind::Class, "Box");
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
  DeclarationTable first, second;
  second.add(DeclarationKind::Variable, "unrelated");
  first.importLibraryDeclarationRecords(records);
  second.importLibraryDeclarationRecords(records);
  auto firstId =
      first.findPersistentId(PersistentDeclarationId::fromString(child));
  auto secondId =
      second.findPersistentId(PersistentDeclarationId::fromString(child));
  EXPECT_NE(firstId, secondId);
  EXPECT_EQ(PersistentDeclarationId::fromDeclaration(firstId, first),
            PersistentDeclarationId::fromDeclaration(secondId, second));
  auto size = first.size();
  first.importLibraryDeclarationRecords(records);
  EXPECT_EQ(first.size(), size);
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
  DeclarationTable table;
  table.importLibraryDeclarationRecords(records);
  const auto child =
      table.findPersistentId(PersistentDeclarationId::fromString("first"));
  const auto owner =
      table.findPersistentId(PersistentDeclarationId::fromString("last"));
  EXPECT_EQ(table.get(child).owner, owner);
  EXPECT_EQ(table.get(child).module, owner);
  EXPECT_EQ(table.get(child).bundleHash, "artifact");
  EXPECT_NO_THROW(table.importLibraryDeclarationRecords(records));
  EXPECT_EQ(table.importedSyntax("first", DeclarationKind::Function, "read"),
            child);
  EXPECT_ANY_THROW(
      table.importedSyntax("first", DeclarationKind::Class, "read"));
  records[0].bundleHash = "different artifact";
  EXPECT_ANY_THROW(table.importLibraryDeclarationRecords(records));
}

/** Missing and cyclic ownership links are invalid regardless of key spelling.
 */
TEST(Tooling_Frontend_PersistentIdentity,
     invalid_ownership_graphs_are_rejected) {
  const auto kind = static_cast<uint32_t>(DeclarationKind::Module);
  DeclarationTable missing, cyclic, self;
  EXPECT_ANY_THROW(missing.importLibraryDeclarationRecords(
      {{"child", kind, "child", "absent", {}}}));
  EXPECT_ANY_THROW(cyclic.importLibraryDeclarationRecords(
      {{"a", kind, "a", "b", {}}, {"b", kind, "b", "a", {}}}));
  EXPECT_ANY_THROW(
      self.importLibraryDeclarationRecords({{"a", kind, "a", "a", {}}}));
}

/** Production specializations receive an ID as soon as the instance is
 * interned. */
TEST(Tooling_Frontend_PersistentIdentity,
     assigns_instance_id_before_body_analysis) {
  AnalysisResults results;
  auto& table = results.declarations;
  auto generic = table.add(DeclarationKind::Function, "identity");
  auto source = PersistentDeclarationId::original(bundle, 2);
  table.bindPersistentId(generic, source);
  auto instance =
      results.types->specialize({generic, {}, {Types::Int32()}, std::nullopt});
  ASSERT_TRUE(table.get(instance).persistentId);
  EXPECT_EQ(*table.get(instance).persistentId,
            PersistentDeclarationId::specialization(
                source, {PersistentTypeId::primitive("i32")}));
}

/** Assigning original IDs wakes already-reserved instances and their generated
 * members. */
TEST(Tooling_Frontend_PersistentIdentity,
     source_assignment_wakes_generated_declarations) {
  AnalysisResults results;
  auto& table = results.declarations;
  auto generic = table.add(DeclarationKind::Class, "Box");
  auto fieldOrigin = table.add(DeclarationKind::Field, "value", generic);
  auto instance =
      results.types->specialize({generic, {}, {Types::Int32()}, std::nullopt});
  auto field =
      table.add(DeclarationKind::Field, "value", instance, {}, {}, fieldOrigin);
  EXPECT_FALSE(table.get(instance).persistentId);
  EXPECT_FALSE(table.get(field).persistentId);
  table.bindPersistentId(generic, PersistentDeclarationId::original(bundle, 2));
  ASSERT_TRUE(table.get(instance).persistentId);
  EXPECT_FALSE(table.get(field).persistentId);
  auto source = PersistentDeclarationId::original(bundle, 3);
  table.bindPersistentId(fieldOrigin, source);
  ASSERT_TRUE(table.get(field).persistentId);
  EXPECT_EQ(*table.get(field).persistentId,
            PersistentDeclarationId::inInstance(
                source, *table.get(instance).persistentId));
}

/** A caller cannot supply an unrelated ID while an instance waits for its
 * source. */
TEST(Tooling_Frontend_PersistentIdentity, cannot_override_waiting_instance_id) {
  AnalysisResults results;
  auto& table = results.declarations;
  auto generic = table.add(DeclarationKind::Function, "identity");
  auto instance =
      results.types->specialize({generic, {}, {Types::Int32()}, std::nullopt});
  EXPECT_ANY_THROW(table.bindPersistentId(
      instance, PersistentDeclarationId::original(bundle, 9)));
  EXPECT_FALSE(table.get(instance).persistentId);
  table.bindPersistentId(generic, PersistentDeclarationId::original(bundle, 2));
  ASSERT_TRUE(table.get(instance).persistentId);
}

/** Repeated preparation of a generic member must reuse its original binder ID.
 */
TEST(Tooling_Frontend_PersistentIdentity,
     reuses_generated_binders_before_id_assignment) {
  DeclarationTable table;
  auto owner = table.add(DeclarationKind::Function, "method");
  auto origin = table.add(DeclarationKind::TypeParameter, "T");
  auto first =
      table.add(DeclarationKind::TypeParameter, "T", owner, {}, {}, origin);
  auto second =
      table.add(DeclarationKind::TypeParameter, "T", owner, {}, {}, origin);
  EXPECT_EQ(first, second);
  EXPECT_FALSE(table.get(first).persistentId);
  table.bindPersistentId(owner, PersistentDeclarationId::original(bundle, 2));
  table.bindPersistentId(origin, PersistentDeclarationId::original(bundle, 3));
  ASSERT_TRUE(table.get(first).persistentId);
  EXPECT_EQ(table.findPersistentId(*table.get(first).persistentId), first);
}

/** Regenerating an exported default reuses the declaration restored from its
 * bundle. */
TEST(Tooling_Frontend_PersistentIdentity,
     reuses_imported_generated_declaration) {
  DeclarationTable table;
  auto owner = table.add(DeclarationKind::Class, "Owner");
  auto origin = table.add(DeclarationKind::Function, "read");
  auto ownerId = PersistentDeclarationId::original(bundle, 2);
  auto originId = PersistentDeclarationId::original(bundle, 3);
  table.bindPersistentId(owner, ownerId);
  table.bindPersistentId(origin, originId);
  auto persistentId = PersistentDeclarationId::inInstance(originId, ownerId);
  auto imported = table.importLibraryDeclaration(
      persistentId, DeclarationKind::Function, "read", owner, {}, bundle);
  auto count = table.size();
  auto generated =
      table.add(DeclarationKind::Function, "read", owner, {}, {}, origin);
  EXPECT_EQ(generated, imported);
  EXPECT_EQ(table.size(), count);
  EXPECT_EQ(table.get(generated).origin, origin);
  EXPECT_EQ(table.get(generated).bundleHash, bundle);
  EXPECT_EQ(table.add(DeclarationKind::Function, "read", owner, {}, {}, origin),
            imported);
}
