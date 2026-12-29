/** Checks that type registration works independently of semantic resolution. */
#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "parsing/parser.h"
#include "semantic_analysis/analysis_context.h"
#include "semantic_analysis/analysis_state.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/passes/declaration_identity_pass.h"
#include "semantic_analysis/passes/declaration_naming_pass.h"
#include "semantic_analysis/passes/type_registration_pass.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/type_registry.h"
#include "support/error.h"
#include "types/type_factory.h"

/** Probing nominal identities never creates views or advances preparation. */
TEST(TypeAnalysis_TypeRegistration, NominalLookupDoesNotPrepareDeclarations) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  DeclarationRegistry foreign;
  const auto foreignId =
      foreign.registerDeclaration(DeclarationKind::Class, "Foreign");
  const auto classId =
      declarations.registerDeclaration(DeclarationKind::Class, "Item");
  const auto interfaceId =
      declarations.registerDeclaration(DeclarationKind::Interface, "View");
  const auto enumId =
      declarations.registerDeclaration(DeclarationKind::Enum, "Color");
  EXPECT_EQ(types.findClass({}, DeclarationState::Registered), nullptr);
  EXPECT_EQ(types.findClass(foreignId, DeclarationState::Registered), nullptr);
  EXPECT_EQ(types.findClass(classId, DeclarationState::Registered), nullptr);
  EXPECT_EQ(types.findInterface(interfaceId, DeclarationState::Registered),
            nullptr);
  EXPECT_EQ(types.findEnum(enumId, DeclarationState::Registered), nullptr);
  EXPECT_FALSE(
      declarations.getDeclarationRecord<ClassDeclarationRecord>(classId)
          .frontend);
  EXPECT_FALSE(
      declarations.getDeclarationRecord<InterfaceDeclarationRecord>(interfaceId)
          .frontend);
  EXPECT_FALSE(declarations.getDeclarationRecord<EnumDeclarationRecord>(enumId)
                   .frontend);
  for (auto id : {classId, interfaceId, enumId}) {
    EXPECT_EQ(declarations.getDeclarationState(id),
              DeclarationState::Registered);
    declarations.setDeclarationState(id, DeclarationState::Declared);
  }
  EXPECT_EQ(types.findClass(classId, DeclarationState::Declared), nullptr);
  EXPECT_EQ(types.findInterface(interfaceId, DeclarationState::Declared),
            nullptr);
  EXPECT_EQ(types.findEnum(enumId, DeclarationState::Declared), nullptr);
}

/** Nominal lookup requires the requested contract state and rejects failures.
 */
TEST(TypeAnalysis_TypeRegistration, NominalLookupChecksReadiness) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  const auto id =
      declarations.registerDeclaration(DeclarationKind::Class, "Item");
  const auto item = types.getClass(id);
  EXPECT_EQ(types.findClass(id, DeclarationState::Registered), item);
  EXPECT_EQ(types.findClass(id, DeclarationState::Declared), nullptr);
  EXPECT_EQ(types.findInterface(id, DeclarationState::Registered), nullptr);
  EXPECT_EQ(types.findEnum(id, DeclarationState::Registered), nullptr);

  declarations.setDeclarationState(id, DeclarationState::Declared);
  EXPECT_EQ(types.findClass(id, DeclarationState::Declared), item);
  declarations.setDeclarationState(id, DeclarationState::Defining);
  EXPECT_EQ(types.findClass(id, DeclarationState::Declared), item);
  declarations.setDeclarationState(id, DeclarationState::Failed);
  EXPECT_EQ(types.findClass(id, DeclarationState::Registered), nullptr);
  EXPECT_EQ(types.findClass(id, DeclarationState::Declared), nullptr);
  EXPECT_THROW(types.findClass(id, DeclarationState::Resolving),
               sun::support::SunError);
}

/** Recreating a type view preserves the definition owned by its declaration. */
TEST(TypeAnalysis_TypeRegistration, ClassDefinitionSurvivesTypeCacheReset) {
  using namespace sun::semantic_analysis;
  AnalysisState state;
  auto& declarations = state.declarationRegistry;
  auto& types = *state.types;
  auto& scope = *state.rootScope;
  const auto id =
      declarations.registerDeclaration(DeclarationKind::Class, "Item");
  scope.registerTypeDeclaration("Item", id, "class", std::nullopt);
  EXPECT_EQ(scope.findClass("Item"), nullptr);
  const auto item = types.getClass(id);
  EXPECT_EQ(scope.findClass("Item"), item);
  item->addField("value", sun::types::Types::Int32());
  item->addMethod("read", sun::types::Types::Int32(), {});
  const auto& declaration =
      dynamic_cast<const sun::semantic_analysis::ClassDeclarationRecord&>(
          declarations.getDeclarationRecord(id));
  ASSERT_TRUE(declaration.frontend);
  EXPECT_EQ(&item->getFields(), &declaration.frontend->fields);
  EXPECT_EQ(&item->getMethods(), &declaration.frontend->methods);

  types.clearFrontendViews();
  EXPECT_EQ(scope.findClass("Item"), nullptr);
  const auto replacement = types.getClass(id);
  EXPECT_NE(replacement, item);
  EXPECT_EQ(scope.findClass("Item"), replacement);
  EXPECT_EQ(&replacement->getFields(), &item->getFields());
  EXPECT_NE(replacement->getMethod("read"), nullptr);
}

/** Recreating an interface view preserves inherited members and its parent. */
TEST(TypeAnalysis_TypeRegistration, InterfaceDefinitionSurvivesTypeCacheReset) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  const auto parentId =
      declarations.registerDeclaration(DeclarationKind::Interface, "Parent");
  const auto childId =
      declarations.registerDeclaration(DeclarationKind::Interface, "Child");
  const auto parent = types.getInterface(parentId);
  parent->addField("value", sun::types::Types::Int32());
  parent->addMethod("read", sun::types::Types::Int32(), {}, true);
  const auto child = types.getInterface(childId);
  child->setInheritedShape(parent, parent->getFields(), parent->getMethods());
  const auto& declaration =
      dynamic_cast<const sun::semantic_analysis::InterfaceDeclarationRecord&>(
          declarations.getDeclarationRecord(childId));
  ASSERT_TRUE(declaration.frontend);
  EXPECT_EQ(&child->getFields(), &declaration.frontend->fields);
  EXPECT_EQ(&child->getMethods(), &declaration.frontend->methods);

  EXPECT_EQ(types.findInterface(childId, DeclarationState::Registered), child);
  types.clearFrontendViews();
  EXPECT_EQ(types.findInterface(childId, DeclarationState::Registered),
            nullptr);
  const auto replacement = types.getInterface(childId);
  EXPECT_NE(replacement, child);
  EXPECT_EQ(types.findInterface(childId, DeclarationState::Registered),
            replacement);
  EXPECT_EQ(&replacement->getMethods(), &child->getMethods());
  EXPECT_EQ(replacement->getParent(), parent);
  EXPECT_TRUE(replacement->extendsInterface(*parent));
}

/** Recreating an enum view preserves its payloads, representation, and origin.
 */
TEST(TypeAnalysis_TypeRegistration, EnumDefinitionSurvivesTypeCacheReset) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  const auto id =
      declarations.registerDeclaration(DeclarationKind::Enum, "Option_i32");
  const auto option = types.getEnum(id);
  option->addVariant("Some", 1);
  option->setVariantPayloadTypes("Some", {sun::types::Types::Int32()});
  option->setUnderlyingType(sun::types::Types::Int64());
  option->setGenericOrigin("Option", {sun::types::Types::Int32()});
  const auto& declaration =
      dynamic_cast<const sun::semantic_analysis::EnumDeclarationRecord&>(
          declarations.getDeclarationRecord(id));
  ASSERT_TRUE(declaration.frontend);
  EXPECT_EQ(&option->getVariants(), &declaration.frontend->variants);

  EXPECT_EQ(types.findEnum(id, DeclarationState::Registered), option);
  types.clearFrontendViews();
  EXPECT_EQ(types.findEnum(id, DeclarationState::Registered), nullptr);
  const auto replacement = types.getEnum(id);
  EXPECT_NE(replacement, option);
  EXPECT_EQ(types.findEnum(id, DeclarationState::Registered), replacement);
  EXPECT_EQ(&replacement->getVariants(), &option->getVariants());
  EXPECT_TRUE(replacement->hasPayload());
  EXPECT_EQ(replacement->getUnderlyingType(), sun::types::Types::Int64());
  EXPECT_EQ(replacement->getDisplayName(), "Option<i32>");
}

/** Copying semantic metadata does not retain a mutable class definition. */
TEST(TypeAnalysis_TypeRegistration, ClassRecordCloneDropsFrontendDefinition) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  const auto id =
      declarations.registerDeclaration(DeclarationKind::Class, "Item");
  const auto item = types.getClass(id);
  item->addField("value", sun::types::Types::Int32());
  const auto& declaration =
      dynamic_cast<const sun::semantic_analysis::ClassDeclarationRecord&>(
          declarations.getDeclarationRecord(id));
  const auto copy = declaration.clone();
  EXPECT_FALSE(
      dynamic_cast<const sun::semantic_analysis::ClassDeclarationRecord&>(*copy)
          .frontend);
  ASSERT_TRUE(declaration.frontend);
  EXPECT_EQ(declaration.frontend->fields.size(), 1u);
}

/** Recursive type references do not keep an expired declaration alive. */
TEST(TypeAnalysis_TypeRegistration, ClassTypeDoesNotOwnItsDeclaration) {
  using namespace sun::semantic_analysis;
  std::shared_ptr<sun::types::ClassType> retainedType;
  std::weak_ptr<sun::types::Type> recursiveFieldType;
  {
    DeclarationRegistry declarations;
    TypeRegistry types(declarations);
    const auto id =
        declarations.registerDeclaration(DeclarationKind::Class, "Node");
    retainedType = types.getClass(id);
    retainedType->addField("next", sun::types::Types::RawPointer(retainedType));
    recursiveFieldType = retainedType->getField("next")->type;
  }
  EXPECT_TRUE(recursiveFieldType.expired());
  EXPECT_THROW(retainedType->getFields(), sun::support::SunError);
}

/** Registration exposes nested types and templates without resolving
 * annotations. */
TEST(TypeAnalysis_TypeRegistration, RegistersNamesWithoutResolvingTypes) {
  using namespace sun::semantic_analysis;
  std::istringstream input;
  sun::parsing::Parser parser(input);
  auto tree = parser.parseString(R"(
    /** Contains declarations whose annotations are intentionally unresolved. */
    module declarations {
      /** Leaves concrete signature resolution to declaration collection. */
      function consume(value: Missing) void {}
      /** Refers to a generic class declared later. */
      class Holder { var value: Box<i32>; }
      /** Supplies a class template without instantiating it. */
      class Box<T> { var value: T; }
      /** Supplies an ordinary interface name. */
      interface Named { var value: Missing; }
      /** Supplies an interface template. */
      interface Container<T> { var value: T; }
      /** Supplies an ordinary enum name. */
      enum State { Ready }
      /** Supplies an enum template. */
      enum Marker<T> { Empty }
      /** Supplies a function template without checking its body. */
      function identity<T>(value: T) T { return value; }
    }
  )");
  auto results = std::make_shared<AnalysisState>();
  AnalysisContext context(results);
  passes::DeclarationIdentityPass(*results).run(*tree);
  passes::DeclarationNamingPass(results->expressions).run(*tree);
  passes::TypeRegistrationPass registration(context);
  ASSERT_NO_THROW(registration.run(*tree));

  AnalysisContext::SourceFileGuard file(
      context, tree->getBody().front()->getSourceFileId());
  ASSERT_NE(context.lookupModuleScope("declarations"), nullptr);
  context.enterModuleScope("declarations");
  auto holder = context.lookupClass("Holder");
  ASSERT_NE(holder, nullptr);
  EXPECT_FALSE(holder->hasField("value"));
  EXPECT_TRUE(context.lookupGenericClass("Box"));
  EXPECT_NE(context.lookupInterface("Named"), nullptr);
  EXPECT_TRUE(context.lookupGenericInterface("Container"));
  EXPECT_NE(context.lookupEnum("State"), nullptr);
  EXPECT_TRUE(context.lookupGenericEnum("Marker"));
  EXPECT_TRUE(context.lookupGenericFunction("identity"));
  EXPECT_TRUE(context.currentScope().findFunctions("consume").empty());
  context.exitScope();

  // Revisiting a prepared tree must preserve the registered type identity.
  ASSERT_NO_THROW(registration.run(*tree));
  context.enterModuleScope("declarations");
  EXPECT_EQ(context.lookupClass("Holder"), holder);
  context.exitScope();
}

/** Keeps declaration lookup fixtures local to this translation unit. */
namespace {
using namespace sun::semantic_analysis;

/** Registers names without collecting contracts or checking bodies. */
class TypeAnalysis_TypeDeclarationLookup : public ::testing::Test {
 protected:
  std::shared_ptr<AnalysisState> results =
      std::make_shared<AnalysisState>();
  AnalysisContext context{results};
  std::unique_ptr<sun::ast::BlockExprAST> tree;

  /** Register source identities and optionally scope bindings.
   * For example, an unresolved class field is left untouched.
   * @param source Source declarations to parse.
   * @param registerTypes Whether to run the ordinary type registration pass.
   */
  void prepare(const std::string& source, bool registerTypes = true) {
    std::istringstream input(source);
    sun::parsing::Parser parser(input);
    tree = parser.parseString(source);
    passes::DeclarationIdentityPass(*results).run(*tree);
    passes::DeclarationNamingPass(results->expressions).run(*tree);
    if (registerTypes) {
      passes::TypeRegistrationPass(context).run(*tree);
    }
  }

  /** Look up a binding using this fixture's registered identities.
   * @param name Source type name.
   * @return The accessible binding, if present.
   */
  std::optional<TypeDeclarationLookup> lookup(const std::string& name) {
    return context.currentScope().lookupTypeDeclaration(context, name,
                                                        *results);
  }
};

/** Local template aliases select the canonical declaration in another context.
 */
TEST_F(TypeAnalysis_TypeDeclarationLookup,
       LocalTemplateAliasesUseDeclarationBindings) {
  prepare("/** Local class template. */ class Box<T> {}", false);
  const auto file = tree->getSourceFileId();
  results->prepareFileScope(file);
  AnalysisContext::SourceFileGuard source(context, file);
  context.createAndEnterScope();
  passes::TypeRegistrationPass(context).run(*tree);
  const auto box = context.lookupGenericClass("Box");
  ASSERT_TRUE(box);
  context.exitScope();

  AnalysisContext reader(results);
  reader.createAndEnterScope();
  EXPECT_FALSE(reader.lookupGenericClass("Box"));
  reader.currentScope().registerTypeDeclaration("SelectedBox", box, "class",
                                                std::nullopt);
  EXPECT_EQ(reader.lookupGenericClass("SelectedBox"), box);
}

/** Lexical generic names are inherited by children but hidden from siblings. */
TEST_F(TypeAnalysis_TypeDeclarationLookup,
       LexicalGenericBindingsStayInTheirSubtree) {
  auto& registry = results->declarationRegistry;
  BlockScope outer(registry, *results->types);
  BlockScope nested(registry, *results->types);
  BlockScope sibling(registry, *results->types);
  outer.parent = &context.currentScope();
  nested.parent = &outer;
  sibling.parent = &context.currentScope();

  const auto function =
      registry.registerDeclaration(DeclarationKind::Function, "local");
  outer.declareGenericFunction("local", function);
  EXPECT_EQ(nested.lookupGenericFunction(context, "local"), function);
  EXPECT_FALSE(sibling.lookupGenericFunction(context, "local"));
  EXPECT_TRUE(registry.lookupModuleBindings({}, "local").empty());
}

/** Templates are bound before contracts and shared by lexical fragments. */
TEST_F(TypeAnalysis_TypeDeclarationLookup,
       ModuleFragmentsShareGenericFunctionBindings) {
  prepare(R"(
    /** Owns a template whose contract is not collected by this fixture. */
    module app {
      /** Returns its argument unchanged. */
      function identity<T>(value: T) T { return value; }
    }
  )");
  auto* original = context.lookupModuleScope("app");
  ASSERT_NE(original, nullptr);
  const auto module = static_cast<ModuleScope*>(original)->declarationId;
  const auto declaration = original->findGenericFunction("identity");
  ASSERT_TRUE(declaration);
  auto& another = results->prepareModuleFragment(*original, 0);
  ASSERT_NE(&another, original);
  EXPECT_EQ(another.lookupGenericFunction(context, "identity"), declaration);
  EXPECT_NO_THROW(passes::TypeRegistrationPass(context).run(*tree));
  EXPECT_EQ(
      results->declarationRegistry.lookupModuleBindings(module, "identity"),
      std::vector<DeclarationId>{declaration});
}

/** A second template cannot replace a module's original source binding. */
TEST_F(TypeAnalysis_TypeDeclarationLookup, RejectsDuplicateGenericBinding) {
  EXPECT_THROW(prepare(R"(
    /** Owns conflicting generic declarations. */
    module app {
      /** First template. */
      function identity<T>(value: T) T { return value; }
      /** Unsupported generic overload. */
      function identity<T>(value: T, extra: T) T { return extra; }
    }
  )"),
               sun::support::SunError);
  auto* scope = context.lookupModuleScope("app");
  ASSERT_NE(scope, nullptr);
  const auto module = static_cast<ModuleScope*>(scope)->declarationId;
  const auto bindings =
      results->declarationRegistry.lookupModuleBindings(module, "identity");
  ASSERT_EQ(bindings.size(), 1u);
  EXPECT_EQ(scope->findGenericFunction("identity"), bindings.front());
}

/** Separate module fragments discover the same registry-owned nominal name.
 */
TEST_F(TypeAnalysis_TypeDeclarationLookup,
       ModuleFragmentsShareNominalBindings) {
  prepare(R"(
    /** Owns a private type that both fragments may resolve. */
    module app {
      /** Its unresolved field must not prevent name registration. */
      class Item { var field: Missing; }
    }
  )");
  auto* original = context.lookupModuleScope("app");
  ASSERT_NE(original, nullptr);
  const auto module = static_cast<ModuleScope*>(original)->declarationId;
  auto& another = results->prepareModuleFragment(*original, 0);
  ASSERT_NE(&another, original);
  AnalysisContext::ScopeSwitchGuard scope(context, &another);
  const auto binding = lookup("Item");
  ASSERT_TRUE(binding);
  EXPECT_EQ(binding->definitionScope,
            &results->getModuleFragment(original->getEnclosingModuleId(),
                                        binding->syntax->getSourceFileId()));
  EXPECT_EQ(results->declarationRegistry.lookupModuleBindings(module, "Item"),
            std::vector<DeclarationId>{binding->declaration});
  EXPECT_NO_THROW(
      another.registerTypeDeclaration("Item", binding->declaration, "class"));
  const auto conflicting = results->declarationRegistry.registerDeclaration(
      DeclarationKind::Enum, "Item", module, module);
  EXPECT_THROW(another.registerTypeDeclaration("Item", conflicting, "enum"),
               sun::support::SunError);
  EXPECT_EQ(lookup("Item")->declaration, binding->declaration);
}

/** A separate module fragment resolves forward aliases in their definition
 * scope.
 */
TEST_F(TypeAnalysis_TypeDeclarationLookup, ModuleFragmentsShareAliasBindings) {
  prepare(R"(
    /** Owns the alias environment retained by the declaration. */
    module app {
      declare Number = Later;
      declare Later = i32;
    }
  )");
  auto* original = context.lookupModuleScope("app");
  ASSERT_NE(original, nullptr);
  const auto module = static_cast<ModuleScope*>(original)->declarationId;
  auto& another = results->prepareModuleFragment(*original, 0);
  ASSERT_NE(&another, original);
  AnalysisContext::ScopeSwitchGuard scope(context, &another);
  const auto pending = lookup("Number");
  ASSERT_TRUE(pending);
  ASSERT_NE(pending->syntax, nullptr);
  EXPECT_EQ(pending->definitionScope,
            &results->getModuleFragment(original->getEnclosingModuleId(),
                                        pending->syntax->getSourceFileId()));
  SemanticAnalyzer requester(results);
  AnalysisContext::ScopeSwitchGuard requestScope(requester.context(), &another);
  EXPECT_EQ(requester.declarations().resolveTypeAlias("Number"),
            sun::types::Types::Int32());
  EXPECT_EQ(&requester.context().currentScope(), &another);
  EXPECT_EQ(context.findTypeAlias("Number"), sun::types::Types::Int32());
  const auto ready = lookup("Number");
  ASSERT_TRUE(ready);
  EXPECT_EQ(ready->declaration, pending->declaration);
  EXPECT_EQ(ready->kind, DeclarationKind::Alias);
  EXPECT_EQ(ready->syntax, nullptr);
  EXPECT_EQ(results->declarationRegistry.lookupModuleBindings(module, "Number"),
            std::vector<DeclarationId>{pending->declaration});
}

/** A reserved identity is enough to find a class before creating its type. */
TEST_F(TypeAnalysis_TypeDeclarationLookup,
       FindsReservedDeclarationWithoutType) {
  prepare("/** Has an unresolved field. */ class Item { var field: Missing; }",
          false);
  const auto* syntax = tree->getBody().front().get();
  const auto id = results->declarationRegistry.getDeclarationId(*syntax);
  context.currentScope().registerTypeDeclaration("Item", id, "class");
  results->registerDeclarationDefinitionScope(id, &context.currentScope());
  const auto found = lookup("Item");
  ASSERT_TRUE(found);
  EXPECT_EQ(found->declaration, id);
  EXPECT_EQ(found->kind, DeclarationKind::Class);
  EXPECT_EQ(found->syntax, syntax);
  EXPECT_EQ(found->definitionScope,
            &results->getFileScope(syntax->getSourceFileId()));
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(id),
            DeclarationState::Registered);
  EXPECT_EQ(context.lookupClass("Item"), nullptr);
}

/** A nearer enum stops lookup before an outer class with the same name. */
TEST_F(TypeAnalysis_TypeDeclarationLookup, NearestBindingWinsAcrossKinds) {
  prepare(R"(
    /** Outer class. */ class Item {}
    /** Owns the nearer enum. */ module inner {
      /** Inner enum. */ enum Item { Value }
    }
  )");
  context.enterScope(*context.lookupModuleScope("inner"));
  const auto found = lookup("Item");
  ASSERT_TRUE(found);
  EXPECT_EQ(found->kind, DeclarationKind::Enum);
  EXPECT_EQ(found->definitionScope,
            &results->getModuleFragment(context.currentModuleId(),
                                        found->syntax->getSourceFileId()));
}

/** A bound type parameter prevents lookup from inspecting an outer template. */
TEST_F(TypeAnalysis_TypeDeclarationLookup, TypeParameterShadowsNominalName) {
  prepare("/** Outer template. */ class Item<T> { var field: T; }");
  context.createAndEnterScope();
  context.currentScope().typeParameters.emplace("Item",
                                                sun::types::Types::Int32());
  const auto found = lookup("Item");
  ASSERT_TRUE(found);
  EXPECT_EQ(found->kind, DeclarationKind::TypeParameter);
  EXPECT_EQ(found->syntax, nullptr);
  EXPECT_EQ(found->definitionScope, &context.currentScope());
}

/** A renamed import is available only in the file that introduced it. */
TEST_F(TypeAnalysis_TypeDeclarationLookup, RenamedImportRetainsFileBoundary) {
  prepare(R"(
    /** Supplies a template. */ public module source {
      /** Exported template. */ public class Item<T> { var field: T; }
    }
  )");
  auto* source = context.lookupModuleScope("source");
  UsingBinding binding("LocalItem", source, "Item");
  results->prepareFileScope(1);
  {
    AnalysisContext::SourceFileGuard file(context, 1);
    context.addUsingBinding(binding);
  }
  EXPECT_FALSE(lookup("LocalItem"));
  AnalysisContext::SourceFileGuard file(context, 1);
  const auto found = lookup("LocalItem");
  ASSERT_TRUE(found);
  EXPECT_EQ(found->kind, DeclarationKind::Class);
  EXPECT_EQ(found->definitionScope,
            &results->getModuleFragment(source->getEnclosingModuleId(),
                                        found->syntax->getSourceFileId()));
  const auto generic = context.lookupGenericClass("LocalItem");
  ASSERT_TRUE(generic);
  EXPECT_EQ(generic, found->declaration);
}

/** Qualified lookup rejects a private declaration before resolving its type. */
TEST_F(TypeAnalysis_TypeDeclarationLookup, RejectsPrivateQualifiedDeclaration) {
  prepare(R"(
    /** Owns a private declaration. */ public module source {
      /** Private class. */ class Secret { var field: Missing; }
    }
  )");
  EXPECT_THROW(lookup("source.Secret"), sun::support::SunError);
}

}  // namespace

/** Different declaration kinds retain the same lexical context and syntax. */
TEST_F(TypeAnalysis_TypeDeclarationLookup,
       CommonConstructionRetainsDefinitionContext) {
  prepare(R"(
    declare Number = i32;
    var count: i32 = 1;
    /** A generic class. */ class Box<T> { var value: T; }
    /** A generic interface. */ interface Shape<T> { var value: T; }
    /** A generic enum. */ enum Choice<T> { None, Some(T) }
    /** A generic function. */ function identity<T>(value: T) T { return value; }
    /** A nested namespace. */ module nested { declare Inner = i64; }
  )");
  const auto& module =
      static_cast<const sun::ast::ModuleAST&>(*tree->getBody().back());
  const auto& nested = *module.getBody().getBody().front();
  auto* nestedScope = context.lookupModuleScope("nested");
  ASSERT_NE(nestedScope, nullptr);
  context.createAndEnterScope();
  for (const auto& node : tree->getBody()) {
    const auto id = results->declarationRegistry.getDeclarationId(*node);
    EXPECT_EQ(results->getDeclarationDefinitionScope(id),
              &results->getFileScope(node->getSourceFileId()));
    if (node.get() != &module) {
      EXPECT_EQ(results->getDeclarationConstruction(id).syntax, node.get());
    }
  }
  const auto nestedId = results->declarationRegistry.getDeclarationId(nested);
  EXPECT_EQ(results->getDeclarationDefinitionScope(nestedId),
            &results->getModuleFragment(nestedScope->getEnclosingModuleId(),
                                        nested.getSourceFileId()));
  EXPECT_EQ(results->getDeclarationConstruction(nestedId).syntax, &nested);
}

/** Missing lexical context never falls back to the scope of a lookup request.
 */
TEST_F(TypeAnalysis_TypeDeclarationLookup,
       RejectsMissingDeclarationDefinitionScope) {
  prepare("/** A source class. */ class Item {}", false);
  const auto id =
      results->declarationRegistry.getDeclarationId(*tree->getBody().front());
  context.createAndEnterScope();
  EXPECT_THROW(results->getDeclarationDefinitionScope(id),
               sun::support::SunError);
  EXPECT_EQ(results->getDeclarationConstruction(id).definitionScope, nullptr);
}

/** A captured binding keeps its original declaration scope. */
TEST_F(TypeAnalysis_TypeDeclarationLookup,
       CapturingDoesNotChangeDefinitionScope) {
  context.createAndEnterScope();
  const auto id = results->declarationRegistry.registerDeclaration(
      DeclarationKind::Variable, "captured");
  context.declareVariable("captured", sun::types::Types::Int32(), false, false,
                          id);
  auto* definingScope = &context.currentScope();
  context.createAndEnterScope();
  context.declareVariable("captured", sun::types::Types::Int32(), false, false,
                          id);
  EXPECT_EQ(results->getDeclarationDefinitionScope(id), definingScope);
  ASSERT_NE(context.currentScope().lookupVariable("captured"), nullptr);
  EXPECT_EQ(context.currentScope().lookupVariable("captured")->declarationId,
            id);
}

/** Canonical contracts remain usable through registry growth and cache reset.
 */
TEST(TypeAnalysis_TypeRegistration, CanonicalContractsSurviveRegistryGrowth) {
  using namespace sun::semantic_analysis;
  using namespace sun::semantic_analysis::program;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  TypeRecord number;
  number.kind = TypeKind::Integer;
  number.name = "i32";
  number.bitWidth = 32;
  number.isSigned = true;
  const auto integer = types.internType(number);
  const auto* contract = &types.getTypeRecord(integer);

  for (uint64_t size = 1; size <= 512; ++size) {
    TypeRecord array;
    array.kind = TypeKind::Array;
    array.element = integer;
    array.dimensions = {size};
    types.internType(array);
  }
  types.clearFrontendViews();

  ASSERT_EQ(contract, &types.getTypeRecord(integer));
  EXPECT_EQ(contract->name, "i32");
  EXPECT_EQ(contract->bitWidth, 32u);
  EXPECT_EQ(contract->persistentId, PersistentTypeId::primitive("i32"));
  EXPECT_EQ(types.internType(*contract), integer);
  EXPECT_EQ(types.getFrontendType(integer), sun::types::Types::Int32());
}

/** Incomplete and failed type contracts reject completed reads and retries. */
TEST(TypeAnalysis_TypeRegistration, TypeReadinessBelongsToRegistry) {
  using namespace sun::semantic_analysis;
  using namespace sun::semantic_analysis::program;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  const auto id = types.reserveType();
  EXPECT_FALSE(types.findType(TypeRecord{}));
  EXPECT_EQ(types.getTypeState(id), RecordState::Reserved);
  EXPECT_THROW(types.getTypeRecord(id), sun::support::SunError);
  EXPECT_NO_THROW(types.getTypeRecord(id, RecordState::Reserved));
  types.failType(id);
  EXPECT_FALSE(types.findType(TypeRecord{}));
  EXPECT_EQ(types.getTypeState(id), RecordState::Failed);
  EXPECT_THROW(types.getTypeRecord(id), sun::support::SunError);
  EXPECT_NO_THROW(types.getTypeRecord(id, RecordState::Reserved));
  EXPECT_THROW(types.completeType(id, TypeRecord{}), sun::support::SunError);
  EXPECT_THROW(types.getTypeRecord(id, RecordState::Failed),
               sun::support::SunError);
  TypeRegistry other(declarations);
  EXPECT_THROW(other.getTypeState(id), sun::support::SunError);
}

/** Completing a late input resolves all dependent structural identities. */
TEST(TypeAnalysis_TypeRegistration, TypeCompletionResolvesDependentIdentities) {
  using namespace sun::semantic_analysis;
  using namespace sun::semantic_analysis::program;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  const auto element = types.reserveType();
  TypeRecord array;
  array.kind = TypeKind::Array;
  array.element = element;
  array.dimensions = {4};
  const auto arrayId = types.internType(array);
  TypeRecord pointer;
  pointer.kind = TypeKind::Pointer;
  pointer.element = arrayId;
  const auto pointerId = types.internType(pointer);
  EXPECT_FALSE(types.getTypeRecord(pointerId).persistentId);
  TypeRecord number;
  number.kind = TypeKind::Integer;
  number.bitWidth = 32;
  number.isSigned = true;
  types.completeType(element, number);
  EXPECT_EQ(types.findType(number), element);
  EXPECT_EQ(types.internType(array), arrayId);
  EXPECT_EQ(types.internType(pointer), pointerId);
  EXPECT_EQ(
      types.getTypeRecord(pointerId).persistentId,
      PersistentTypeId::pointer(
          PersistentTypeId::array(PersistentTypeId::primitive("i32"), {4}),
          false));
  EXPECT_THROW(types.completeType(element, number), sun::support::SunError);
}

/** Registry copies keep their readiness and storage after the source changes.
 */
TEST(TypeAnalysis_TypeRegistration, TypeCopiesRetainIndependentReadiness) {
  using namespace sun::semantic_analysis;
  using namespace sun::semantic_analysis::program;
  DeclarationRegistry destination;
  std::shared_ptr<TypeRegistry> copy;
  TypeId id;
  TypeId boolean;
  TypeRecord logical;
  logical.kind = TypeKind::Bool;
  {
    DeclarationRegistry declarations;
    TypeRegistry types(declarations);
    id = types.reserveType();
    boolean = types.internType(logical);
    copy = types.copyRecords(destination);
    types.completeType(id, TypeRecord{});
    EXPECT_FALSE(copy->findType(TypeRecord{}));
    EXPECT_EQ(copy->getTypeState(id), RecordState::Reserved);
    EXPECT_THROW(copy->getTypeRecord(id), sun::support::SunError);
  }
  copy->completeType(id, TypeRecord{});
  EXPECT_EQ(copy->internType(TypeRecord{}), id);
  EXPECT_EQ(copy->internType(logical), boolean);
  EXPECT_EQ(copy->getTypeRecord(id).persistentId,
            PersistentTypeId::primitive("void"));
}

/** Hash collisions still compare complete local type identities. */
TEST(TypeAnalysis_TypeRegistration, TypeLookupDistinguishesForeignInputs) {
  using namespace sun::semantic_analysis;
  using namespace sun::semantic_analysis::program;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  TypeRegistry foreign(declarations);
  const auto local = types.internType(TypeRecord{});
  const auto other = foreign.internType(TypeRecord{});
  ASSERT_EQ(local.index(), other.index());
  ASSERT_NE(local, other);
  TypeRecord pointer;
  pointer.kind = TypeKind::Pointer;
  pointer.element = local;
  const auto localPointer = types.internType(pointer);
  pointer.element = other;
  EXPECT_FALSE(types.findType(pointer));
  const auto foreignPointer = types.internType(pointer);
  EXPECT_NE(localPointer, foreignPointer);
  EXPECT_EQ(types.findType(pointer), foreignPointer);
  pointer.element = local;
  EXPECT_EQ(types.findType(pointer), localPointer);
}

/** Nominal declarations retain distinct canonical types despite equal names. */
TEST(TypeAnalysis_TypeRegistration, NominalTypesUseDeclarationIdentity) {
  using namespace sun::semantic_analysis;
  using namespace sun::semantic_analysis::program;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  for (auto kind : {DeclarationKind::Class, DeclarationKind::Interface,
                    DeclarationKind::Enum}) {
    TypeRecord record;
    record.kind = TypeKind::Nominal;
    record.name = "Item";
    record.declaration = declarations.registerDeclaration(kind, "Item");
    EXPECT_FALSE(types.findType(record));
    const auto first = types.internType(record);
    record.name = "Alias";
    EXPECT_EQ(types.findType(record), first);
    EXPECT_EQ(types.internType(record), first);
    record.declaration = declarations.registerDeclaration(kind, "Item");
    EXPECT_FALSE(types.findType(record));
    EXPECT_NE(types.internType(record), first);
  }
}

/** Nominal identity lookup cannot silently discard conflicting layout facts. */
TEST(TypeAnalysis_TypeRegistration, RejectsConflictingNominalDescriptions) {
  using namespace sun::semantic_analysis;
  using namespace sun::semantic_analysis::program;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  TypeRecord record;
  record.kind = TypeKind::Nominal;
  record.declaration =
      declarations.registerDeclaration(DeclarationKind::Class, "Box");
  const auto original = types.internType(record);
  record.packed = true;
  EXPECT_EQ(types.findType(record), original);
  EXPECT_THROW(types.internType(record), sun::support::SunError);
  EXPECT_FALSE(types.getTypeRecord(original).packed);
}

/** A second reservation cannot publish another type for a nominal declaration. */
TEST(TypeAnalysis_TypeRegistration, RejectsDuplicateNominalCompletion) {
  using namespace sun::semantic_analysis;
  using namespace sun::semantic_analysis::program;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  TypeRecord record;
  record.kind = TypeKind::Nominal;
  record.declaration =
      declarations.registerDeclaration(DeclarationKind::Class, "Box");
  const auto first = types.reserveType();
  const auto second = types.reserveType();
  auto before = types.copyRecords(declarations);
  types.completeType(second, record);
  auto after = types.copyRecords(declarations);
  EXPECT_THROW(types.completeType(first, record), sun::support::SunError);
  EXPECT_EQ(types.getTypeState(first), RecordState::Reserved);
  EXPECT_EQ(types.internType(record), second);
  EXPECT_EQ(after->internType(record), second);
  EXPECT_THROW(after->completeType(first, record), sun::support::SunError);
  EXPECT_FALSE(before->findType(record));
  before->completeType(first, record);
  EXPECT_EQ(before->findType(record), first);
  EXPECT_EQ(types.findType(record), second);
}
