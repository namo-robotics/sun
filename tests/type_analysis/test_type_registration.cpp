/** Checks that type registration works independently of semantic resolution. */
#include <gtest/gtest.h>

#include <memory>
#include <sstream>

#include "parsing/parser.h"
#include "semantic_analysis/passes/declaration_identity_pass.h"
#include "semantic_analysis/passes/declaration_naming_pass.h"
#include "semantic_analysis/passes/type_registration_pass.h"
#include "semantic_analysis/program/declarations/class_declaration_record.h"
#include "semantic_analysis/semantic_analysis_state.h"
#include "semantic_analysis/semantic_context.h"
#include "semantic_analysis/type_registry.h"
#include "support/error.h"
#include "types/type_factory.h"

/** Recreating a type view preserves the definition owned by its declaration. */
TEST(TypeAnalysis_TypeRegistration, ClassDefinitionSurvivesTypeCacheReset) {
  using namespace sun::semantic_analysis;
  DeclarationRegistry declarations;
  TypeRegistry types(declarations);
  const auto id =
      declarations.registerDeclaration(DeclarationKind::Class, "Item");
  const auto item = types.getClass(id);
  item->addField("value", sun::types::Types::Int32());
  item->addMethod("read", sun::types::Types::Int32(), {});
  const auto& declaration =
      dynamic_cast<const program::ClassDeclarationRecord&>(
          declarations.getDeclarationRecord(id));
  ASSERT_TRUE(declaration.frontend);
  EXPECT_EQ(&item->getFields(), &declaration.frontend->fields);
  EXPECT_EQ(&item->getMethods(), &declaration.frontend->methods);

  types.clear();
  const auto replacement = types.getClass(id);
  EXPECT_NE(replacement, item);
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
      dynamic_cast<const program::InterfaceDeclarationRecord&>(
          declarations.getDeclarationRecord(childId));
  ASSERT_TRUE(declaration.frontend);
  EXPECT_EQ(&child->getFields(), &declaration.frontend->fields);
  EXPECT_EQ(&child->getMethods(), &declaration.frontend->methods);

  types.clear();
  const auto replacement = types.getInterface(childId);
  EXPECT_NE(replacement, child);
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
  const auto& declaration = dynamic_cast<const program::EnumDeclarationRecord&>(
      declarations.getDeclarationRecord(id));
  ASSERT_TRUE(declaration.frontend);
  EXPECT_EQ(&option->getVariants(), &declaration.frontend->variants);

  types.clear();
  const auto replacement = types.getEnum(id);
  EXPECT_NE(replacement, option);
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
      dynamic_cast<const program::ClassDeclarationRecord&>(
          declarations.getDeclarationRecord(id));
  const auto copy = declaration.clone();
  EXPECT_FALSE(
      dynamic_cast<const program::ClassDeclarationRecord&>(*copy).frontend);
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
  auto results = std::make_shared<SemanticAnalysisState>();
  SemanticContext context(results);
  passes::DeclarationIdentityPass(results->declarationRegistry,
                                  results->prototypes)
      .run(*tree);
  passes::DeclarationNamingPass(results->expressions).run(*tree);
  passes::TypeRegistrationPass registration(context);
  ASSERT_NO_THROW(registration.run(*tree));

  ASSERT_NE(context.lookupModuleScope("declarations"), nullptr);
  context.enterModuleScope("declarations");
  auto holder = context.lookupClass("Holder");
  ASSERT_NE(holder, nullptr);
  EXPECT_FALSE(holder->hasField("value"));
  EXPECT_NE(context.lookupGenericClass("Box"), nullptr);
  EXPECT_NE(context.lookupInterface("Named"), nullptr);
  EXPECT_NE(context.lookupGenericInterface("Container"), nullptr);
  EXPECT_NE(context.lookupEnum("State"), nullptr);
  EXPECT_NE(context.lookupGenericEnum("Marker"), nullptr);
  EXPECT_NE(context.lookupGenericFunction("identity"), nullptr);
  EXPECT_TRUE(context.currentScope().functions.empty());
  context.exitScope();

  // Revisiting a prepared tree must preserve the registered type identity.
  ASSERT_NO_THROW(registration.run(*tree));
  context.enterModuleScope("declarations");
  EXPECT_EQ(context.lookupClass("Holder"), holder);
  context.exitScope();
}
