/** Checks Moon-library importing and source ordering in whole-program analysis. */
#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/expr_ast.h"
#include "ast/function_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/number_expr_ast.h"
#include "ast/prototype_ast.h"
#include "ast/type_annotation.h"
#include "ast/variable_creation_ast.h"
#include "ast/variable_reference_ast.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/passes/declaration_identity_pass.h"
#include "semantic_analysis/passes/declaration_naming_pass.h"
#include "semantic_analysis/passes/field_initializer_preparation_pass.h"
#include "semantic_analysis/semantic_analysis_state.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_context.h"
#include "support/error.h"
#include "types/type.h"
#include "types/type_factory.h"

/** Keeps in-memory bundle builders local to these tests. */
namespace {
using namespace sun::ast;
using namespace sun::semantic_analysis;

/** Creates a persistent identity for a declaration in a synthetic bundle. */
PersistentDeclarationId key(char bundle, uint64_t ordinal = 2) {
  return PersistentDeclarationId::original(std::string(64, bundle), ordinal);
}

/** Builds a compiled class stub with a primitive or generic field. */
std::unique_ptr<MoonScopeAST> bundle(
    char artifact, bool generic = false,
    std::optional<PersistentDeclarationId> fieldKey = std::nullopt) {
  const std::string scope = "$" + std::string(64, artifact) + "$";
  std::vector<TypeParameter> parameters;
  if (generic) {
    parameters.emplace_back("T");
  }
  std::vector<ClassFieldDecl> fields;
  TypeAnnotation fieldType(generic ? "T" : "i32");
  if (fieldKey) {
    fieldType.baseName = "Value";
    fieldType.declarationPersistentId = fieldKey;
  }
  fields.push_back({"value", std::move(fieldType)});
  auto type = std::make_unique<ClassDefinitionAST>(
      "Value", std::move(parameters), std::vector<ImplementedInterfaceAST>{},
      std::move(fields), std::vector<ClassMethodDecl>{}, true);
  type->sourceDeclaration().imported =
      LibraryDeclarationIdentity{key(artifact).encoding()};
  type->getMutableFields()[0].declaration.imported =
      LibraryDeclarationIdentity{key(artifact, 3).encoding()};
  if (generic) {
    type->sourceDeclaration().imported->typeParameters.push_back(
        key(artifact, 4).encoding());
  }
  std::vector<std::unique_ptr<ExprAST>> declarations;
  declarations.push_back(std::move(type));
  auto moon = std::make_unique<MoonScopeAST>(
      scope, "", std::nullopt, std::string(1, artifact) + ".moon",
      std::make_unique<BlockExprAST>(std::move(declarations),
                                     BlockKind::Module));
  const auto root = key(artifact, 1).encoding();
  const auto owner = key(artifact).encoding();
  moon->importedDeclarations = {
      {root, static_cast<uint32_t>(DeclarationKind::Module), scope, "", ""},
      {owner, static_cast<uint32_t>(DeclarationKind::Class), "Value", root,
       root},
      {key(artifact, 3).encoding(),
       static_cast<uint32_t>(DeclarationKind::Field), "value", owner, root}};
  if (generic) {
    moon->importedDeclarations.push_back(
        {key(artifact, 4).encoding(),
         static_cast<uint32_t>(DeclarationKind::TypeParameter), "T", owner,
         root});
  }
  return moon;
}

/** Builds source syntax whose field default requires a generated constructor.
 */
std::unique_ptr<ClassDefinitionAST> classWithDefault(const std::string& name) {
  std::vector<ClassFieldDecl> fields;
  fields.push_back({"value", TypeAnnotation("i32")});
  fields.back().initializer = std::make_unique<NumberExprAST>(int64_t{1});
  return std::make_unique<ClassDefinitionAST>(
      name, std::vector<TypeParameter>{},
      std::vector<ImplementedInterfaceAST>{}, std::move(fields),
      std::vector<ClassMethodDecl>{});
}

/** Owns a complete AST and a fresh analysis session without a parser. */
class TypeAnalysis_SemanticAnalyzer : public ::testing::Test {
 protected:
  std::shared_ptr<SemanticAnalysisState> results =
      std::make_shared<SemanticAnalysisState>();
  SemanticAnalyzer analyzer{results};
  SemanticContext& context = analyzer.context();
  BlockExprAST tree;

  /** Adds one already loaded bundle to the complete AST. */
  MoonScopeAST& add(std::unique_ptr<MoonScopeAST> moon) {
    auto& result = *moon;
    std::vector<std::unique_ptr<ExprAST>> nodes;
    nodes.push_back(std::move(moon));
    tree.prependExpressions(std::move(nodes));
    return result;
  }

  /** Adds an imported function with an intentionally unresolved body name.
   * For example, an unspecialized template must retain that syntax unchecked.
   * @param generic Whether to declare a template or a concrete function.
   * @return Imported syntax owned by this fixture's tree.
   */
  const FunctionAST& addImportedFunctionBody(bool generic) {
    auto moon = bundle('a');
    auto proto = std::make_unique<PrototypeAST>(
        "retained", std::vector<std::pair<std::string, TypeAnnotation>>{},
        TypeAnnotation("void"),
        generic ? std::vector<TypeParameter>{TypeParameter("T")}
                : std::vector<TypeParameter>{});
    std::vector<std::unique_ptr<ExprAST>> statements;
    statements.push_back(std::make_unique<VariableReferenceAST>("missing"));
    auto function = std::make_unique<FunctionAST>(
        std::move(proto),
        std::make_unique<BlockExprAST>(std::move(statements)));
    const auto* retained = function.get();
    function->setPrecompiled(true);
    function->sourceDeclaration().imported =
        LibraryDeclarationIdentity{key('a', 10).encoding()};
    if (generic) {
      function->sourceDeclaration().imported->typeParameters.push_back(
          key('a', 11).encoding());
    }
    const auto root = key('a', 1).encoding();
    moon->importedDeclarations.push_back(
        {key('a', 10).encoding(),
         static_cast<uint32_t>(DeclarationKind::Function), "retained", root,
         root});
    if (generic) {
      moon->importedDeclarations.push_back(
          {key('a', 11).encoding(),
           static_cast<uint32_t>(DeclarationKind::TypeParameter), "T",
           key('a', 10).encoding(), root});
    }
    std::vector<std::unique_ptr<ExprAST>> declarations;
    declarations.push_back(std::move(function));
    const_cast<BlockExprAST&>(moon->getBody())
        .prependExpressions(std::move(declarations));
    add(std::move(moon));
    return *retained;
  }

  /** Checks that preparation rejects a requirement with its original context.
   */
  void expectDependencyError(const std::string& detail = "") {
    try {
      analyzer.analyzeProgram(tree, std::string(64, 'f'));
      FAIL() << "Expected an exact dependency error";
    } catch (const sun::support::SunError& error) {
      const std::string message = error.what();
      SCOPED_TRACE(message);
      EXPECT_NE(message.find("moon exact dependency: library 'a.moon'"),
                std::string::npos);
      EXPECT_NE(message.find("requires declaration 'Value' with identity " +
                             key('b').encoding()),
                std::string::npos);
      EXPECT_NE(message.find("Explicitly import the required exact bundle."),
                std::string::npos);
      if (!detail.empty()) {
        EXPECT_NE(message.find(detail), std::string::npos);
      }
    }
  }
};
}  // namespace

/** Registration across all bundles precedes validation in either AST order. */
TEST_F(TypeAnalysis_SemanticAnalyzer, PreparesFieldsInEitherDependencyOrder) {
  for (bool dependencyFirst : {false, true}) {
    auto importer = bundle('a', false, key('b'));
    importer->requiredDeclarations.push_back({key('b'), "Value", std::nullopt});
    std::vector<std::unique_ptr<ExprAST>> nodes;
    if (dependencyFirst) {
      nodes.push_back(bundle('b'));
    }
    nodes.push_back(std::move(importer));
    if (!dependencyFirst) {
      nodes.push_back(bundle('b'));
    }
    BlockExprAST ordered(std::move(nodes), BlockKind::Module);
    auto session = std::make_shared<SemanticAnalysisState>();
    SemanticAnalyzer isolatedAnalyzer(session);
    auto& isolated = isolatedAnalyzer.context();
    ASSERT_NO_THROW(
        isolatedAnalyzer.analyzeProgram(ordered, std::string(64, 'f')));
    EXPECT_TRUE(
        session->declarationRegistry.findDeclarationByPersistentId(key('b')));
    EXPECT_EQ(isolated.rootScope().childModules.size(), 2u);
    for (const auto& node : ordered.getBody()) {
      const auto& moon = static_cast<const MoonScopeAST&>(*node);
      const auto& type = *moon.getBody().getBody()[0];
      EXPECT_TRUE(session->declarationRegistry.getDeclarationId(type));
      ASSERT_TRUE(isolated.expressionFacts().get(type));
      auto prepared = session->types->getClass(
          session->declarationRegistry.getDeclarationId(type));
      ASSERT_NE(prepared->getField("value"), nullptr);
    }
    auto importerType = session->types->getClass(
        session->declarationRegistry.findDeclarationByPersistentId(key('a')));
    EXPECT_EQ(importerType->getField("value")->type,
              session->types->getClass(
                  session->declarationRegistry.findDeclarationByPersistentId(
                      key('b'))));
  }
}

/** Missing exact declarations are rejected even when source never uses them. */
TEST_F(TypeAnalysis_SemanticAnalyzer, MissingDependency) {
  add(bundle('a'))
      .requiredDeclarations.push_back({key('b'), "Value", std::nullopt});
  expectDependencyError();
}

/** A declaration with the same name from another bundle cannot satisfy a key.
 */
TEST_F(TypeAnalysis_SemanticAnalyzer, ConflictingVersion) {
  add(bundle('a'))
      .requiredDeclarations.push_back({key('b'), "Value", std::nullopt});
  add(bundle('c'));
  expectDependencyError("conflicting bundle supplied");
}

/** Interface requirements reject an exact key that identifies a class. */
TEST_F(TypeAnalysis_SemanticAnalyzer, WrongTypeKind) {
  add(bundle('a'))
      .requiredDeclarations.push_back(
          {key('b'), "Value", sun::types::Type::Kind::Interface});
  add(bundle('b'));
  expectDependencyError("declaration has the wrong type kind");
}

/** Generic metadata requirements are checked without instantiating templates.
 */
TEST_F(TypeAnalysis_SemanticAnalyzer, UnusedGenericRequirement) {
  auto& moon = add(bundle('a', true));
  moon.requiredDeclarations.push_back(
      {key('b'), "Value", sun::types::Type::Kind::Interface});
  expectDependencyError();
  EXPECT_EQ(context.lookupGenericClass("Value"), nullptr);
  EXPECT_FALSE(results->declarationRegistry.getDeclarationId(
      *(moon.getBody().getBody()[0])));
}

/** Own-bundle metadata is ignored while its source declarations are analyzed.
 */
TEST_F(TypeAnalysis_SemanticAnalyzer, TreatsOwnBundleAsSource) {
  auto source = bundle('a')->getBody().getBody()[0]->clone();
  source->setPrecompiled(false);
  auto* sourceType = source.get();
  std::vector<std::unique_ptr<ExprAST>> nodes;
  nodes.push_back(std::move(source));
  tree.prependExpressions(std::move(nodes));

  auto ownSource = bundle('b')->getBody().getBody()[0]->clone();
  ownSource->setPrecompiled(false);
  auto* ownType = ownSource.get();
  std::vector<std::unique_ptr<ExprAST>> ownNodes;
  ownNodes.push_back(std::move(ownSource));
  auto own = MoonScopeAST::forOwnBundle(
      "$own$",
      std::make_unique<BlockExprAST>(std::move(ownNodes), BlockKind::Module));
  own->importedDeclarations.push_back({"invalid", 0, "", "", ""});
  own->requiredDeclarations.push_back({key('b'), "Value", std::nullopt});
  add(std::move(own));

  ASSERT_NO_THROW(analyzer.analyzeProgram(tree, std::string(64, 'f')));
  EXPECT_TRUE(context.expressionFacts().get(*sourceType));
  EXPECT_TRUE(context.expressionFacts().get(*ownType));
  EXPECT_FALSE(
      results->declarationRegistry.findDeclarationByPersistentId(key('b')));
}

/** Moon-library importing attaches template identities without specializing them.
 */
TEST_F(TypeAnalysis_SemanticAnalyzer,
       RegistersGenericTemplatesForLaterSpecialization) {
  auto& moon = add(bundle('a', true));
  ASSERT_NO_THROW(analyzer.analyzeProgram(tree, std::string(64, 'f')));
  const auto expected =
      results->declarationRegistry.findDeclarationByPersistentId(key('a'));
  const auto count = results->declarationRegistry.getDeclarationCount();
  const auto& type =
      static_cast<const ClassDefinitionAST&>(*moon.getBody().getBody()[0]);
  EXPECT_EQ(results->declarationRegistry.getDeclarationId(type), expected);
  EXPECT_EQ(
      results->declarationRegistry.getDeclarationId(
          type.getFields()[0].declaration),
      results->declarationRegistry.findDeclarationByPersistentId(key('a', 3)));
  ASSERT_EQ(results->declarationRegistry.getSourceDeclaration(type)
                .getTypeParameters()
                .size(),
            1u);
  EXPECT_EQ(
      results->declarationRegistry.getSourceDeclaration(type)
          .getTypeParameters()[0],
      results->declarationRegistry.findDeclarationByPersistentId(key('a', 4)));
  EXPECT_EQ(results->declarationRegistry.getDeclarationCount(), count);
  EXPECT_TRUE(context.expressionFacts().get(type));
  const auto* generic = context.lookupGenericClass(expected);
  ASSERT_TRUE(generic);
  auto specialized = analyzer.generics().instantiateGenericClass(
      analyzer, *generic, {sun::types::Types::Int32()});
  ASSERT_NE(specialized->getField("value"), nullptr);
  EXPECT_EQ(specialized->getField("value")->type, sun::types::Types::Int32());
  ASSERT_NO_THROW(analyzer.generics().analyzeQueuedSpecializations(analyzer));
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
}

/** Imported function signatures and interface fields are ready on return. */
TEST_F(TypeAnalysis_SemanticAnalyzer, CompletesSignaturesAndInterfaces) {
  auto moon = bundle('a');
  auto proto = std::make_unique<PrototypeAST>(
      "read", std::vector<std::pair<std::string, TypeAnnotation>>{},
      TypeAnnotation("i32"));
  auto function = std::make_unique<FunctionAST>(std::move(proto), nullptr);
  function->setPrecompiled(true);
  function->sourceDeclaration().imported =
      LibraryDeclarationIdentity{key('a', 10).encoding()};
  auto* importedFunction = function.get();
  std::vector<InterfaceFieldDecl> fields;
  fields.push_back({"size", TypeAnnotation("i32")});
  auto interface = std::make_unique<InterfaceDefinitionAST>(
      "Sized", std::vector<TypeParameter>{}, std::move(fields),
      std::vector<InterfaceMethodDecl>{}, true);
  interface->sourceDeclaration().imported =
      LibraryDeclarationIdentity{key('a', 11).encoding()};
  interface->getMutableFields()[0].declaration.imported =
      LibraryDeclarationIdentity{key('a', 12).encoding()};
  const auto root = key('a', 1).encoding();
  moon->importedDeclarations.push_back(
      {key('a', 10).encoding(),
       static_cast<uint32_t>(DeclarationKind::Function), "read", root, root});
  moon->importedDeclarations.push_back(
      {key('a', 11).encoding(),
       static_cast<uint32_t>(DeclarationKind::Interface), "Sized", root, root});
  moon->importedDeclarations.push_back(
      {key('a', 12).encoding(), static_cast<uint32_t>(DeclarationKind::Field),
       "size", key('a', 11).encoding(), root});
  std::vector<std::unique_ptr<ExprAST>> declarations;
  declarations.push_back(std::move(interface));
  declarations.push_back(std::move(function));
  const_cast<BlockExprAST&>(moon->getBody())
      .prependExpressions(std::move(declarations));
  add(std::move(moon));
  ASSERT_NO_THROW(analyzer.analyzeProgram(tree, std::string(64, 'f')));
  EXPECT_EQ(results->getCallableReturnType(
                results->declarationRegistry.getDeclarationId(
                    importedFunction->getProto())),
            sun::types::Types::Int32());
  auto interfaceType = results->types->getInterface(
      results->declarationRegistry.findDeclarationByPersistentId(key('a', 11)));
  ASSERT_NE(interfaceType->getField("size"), nullptr);
  EXPECT_EQ(interfaceType->getField("size")->type, sun::types::Types::Int32());
}

/** Source preparation sees completed imports and never analyzes them twice. */
TEST_F(TypeAnalysis_SemanticAnalyzer, AnalyzerSkipsCompletedImports) {
  auto& moon = add(bundle('a'));
  auto source = moon.getBody().getBody()[0]->clone();
  source->setPrecompiled(false);
  auto* sourceType = source.get();
  std::vector<std::unique_ptr<ExprAST>> sourceNodes;
  sourceNodes.push_back(std::move(source));
  tree.prependExpressions(std::move(sourceNodes));
  ASSERT_NO_THROW(analyzer.analyzeProgram(tree, std::string(64, 'f')));
  const auto& importedType = *moon.getBody().getBody()[0];
  ASSERT_TRUE(context.expressionFacts().get(importedType));
  EXPECT_TRUE(results->types
                  ->getClass(results->declarationRegistry.getDeclarationId(
                      importedType))
                  ->hasField("value"));
  EXPECT_NE(results->declarationRegistry.getDeclarationId(*sourceType),
            results->declarationRegistry.getDeclarationId(importedType));
  EXPECT_TRUE(context.expressionFacts().get(*sourceType));
}

/** Imported globals are registered from their types without an initializer. */
TEST_F(TypeAnalysis_SemanticAnalyzer, RegistersModuleGlobals) {
  auto moon = bundle('a');
  TypeAnnotation annotation("Value");
  annotation.declarationPersistentId = key('a');
  auto global = std::make_unique<VariableCreationAST>("shared", nullptr,
                                                      std::move(annotation));
  global->setPrecompiled(true);
  global->setVisibility(Visibility::Public);
  global->sourceDeclaration().imported =
      LibraryDeclarationIdentity{key('a', 11).encoding()};
  auto* importedGlobal = global.get();
  std::vector<std::unique_ptr<ExprAST>> members;
  members.push_back(std::move(global));
  auto module = std::make_unique<ModuleAST>(
      "storage",
      std::make_unique<BlockExprAST>(std::move(members), BlockKind::Module));
  module->setPrecompiled(true);
  module->setVisibility(Visibility::Public);
  module->sourceDeclaration().imported =
      LibraryDeclarationIdentity{key('a', 10).encoding()};
  const auto root = key('a', 1).encoding();
  moon->importedDeclarations.push_back(
      {key('a', 10).encoding(), static_cast<uint32_t>(DeclarationKind::Module),
       "storage", root, root});
  moon->importedDeclarations.push_back(
      {key('a', 11).encoding(),
       static_cast<uint32_t>(DeclarationKind::Variable), "shared",
       key('a', 10).encoding(), key('a', 10).encoding()});
  std::vector<std::unique_ptr<ExprAST>> declarations;
  declarations.push_back(std::move(module));
  const_cast<BlockExprAST&>(moon->getBody())
      .prependExpressions(std::move(declarations));
  add(std::move(moon));
  ASSERT_NO_THROW(analyzer.analyzeProgram(tree, std::string(64, 'f')));
  auto* scope = context.lookupModuleScope(
      results->declarationRegistry.findDeclarationByPersistentId(key('a', 10)));
  ASSERT_NE(scope, nullptr);
  auto* variable = scope->lookupVariable("shared");
  ASSERT_NE(variable, nullptr);
  EXPECT_EQ(variable->type,
            results->types->getClass(
                results->declarationRegistry.findDeclarationByPersistentId(
                    key('a'))));
  EXPECT_EQ(variable->declarationId,
            results->declarationRegistry.getDeclarationId(*(importedGlobal)));
  EXPECT_FALSE(importedGlobal->getValue());
}

/** Failed member resolution restores the caller's scope and deferral state. */
TEST_F(TypeAnalysis_SemanticAnalyzer,
       FailedResolutionRestoresPreparationState) {
  add(bundle('a', false, key('b')));
  auto* originalScope = context.scope();
  EXPECT_THROW(analyzer.analyzeProgram(tree, std::string(64, 'f')),
               sun::support::SunError);
  EXPECT_EQ(context.scope(), originalScope);
  EXPECT_FALSE(context.isCollectingDeclarations());
}

/** Whole-tree preparation can prune imports without pruning own-bundle source.
 */
TEST_F(TypeAnalysis_SemanticAnalyzer, PreparationPassesOptionallySkipImports) {
  auto source = classWithDefault("Source");
  auto* sourceClass = source.get();
  std::vector<std::unique_ptr<ExprAST>> sourceNodes;
  sourceNodes.push_back(std::move(source));
  tree.prependExpressions(std::move(sourceNodes));

  auto own = classWithDefault("Own");
  auto* ownClass = own.get();
  std::vector<std::unique_ptr<ExprAST>> ownNodes;
  ownNodes.push_back(std::move(own));
  add(MoonScopeAST::forOwnBundle(
      "$own$",
      std::make_unique<BlockExprAST>(std::move(ownNodes), BlockKind::Module)));

  // Imported templates can retain source syntax within their subtrees.
  auto retained = classWithDefault("Retained");
  auto* retainedClass = retained.get();
  std::vector<std::unique_ptr<ExprAST>> retainedNodes;
  retainedNodes.push_back(std::move(retained));
  auto& imported = add(std::make_unique<MoonScopeAST>(
      "$import$", "", std::nullopt, "import.moon",
      std::make_unique<BlockExprAST>(std::move(retainedNodes),
                                     BlockKind::Module)));

  passes::FieldInitializerPreparationPass fields;
  passes::DeclarationIdentityPass identities(*results);
  fields.run(tree, /*skipImportedMoons=*/true);
  identities.run(tree, /*skipImportedMoons=*/true);
  EXPECT_TRUE(results->declarationRegistry.getDeclarationId(*(sourceClass)));
  EXPECT_TRUE(results->declarationRegistry.getDeclarationId(*(ownClass)));
  EXPECT_FALSE(results->declarationRegistry.getDeclarationId(imported));
  passes::DeclarationNamingPass names(results->expressions);
  names.run(tree, {}, true, /*skipImportedMoons=*/true);
  EXPECT_TRUE(results->expressions.hasName(*(sourceClass)));
  EXPECT_TRUE(results->expressions.hasName(*(ownClass)));
  EXPECT_FALSE(results->expressions.hasName(*(retainedClass)));
  EXPECT_EQ(retainedClass->getConstructor(), nullptr);
  EXPECT_FALSE(results->declarationRegistry.getDeclarationId(*(retainedClass)));
  EXPECT_FALSE(results->declarationRegistry.getDeclarationId(imported));
  ASSERT_NE(sourceClass->getConstructor(), nullptr);
  ASSERT_NE(ownClass->getConstructor(), nullptr);
  EXPECT_TRUE(results->declarationRegistry.getDeclarationId(*(sourceClass)));
  EXPECT_TRUE(results->declarationRegistry.getDeclarationId(*(ownClass)));

  // The default traversal also prepares imported declarations.
  fields.run(tree);
  identities.run(tree);
  names.run(tree);
  EXPECT_TRUE(results->expressions.hasName(*(retainedClass)));
  ASSERT_NE(retainedClass->getConstructor(), nullptr);
  EXPECT_TRUE(results->declarationRegistry.getDeclarationId(*(retainedClass)));
  EXPECT_TRUE(results->declarationRegistry.getDeclarationId(imported));
  EXPECT_EQ(sourceClass->getConstructor()->function->getFieldInitializerCount(),
            1u);
  EXPECT_EQ(ownClass->getConstructor()->function->getFieldInitializerCount(),
            1u);
}

/** Lifetime scopes restore outer bindings and receiver permission after errors.
 */
TEST_F(TypeAnalysis_SemanticAnalyzer, LifetimeScopesRestoreAfterErrors) {
  using sun::semantic_analysis::SemanticAnalysisState;
  using sun::semantic_analysis::SemanticContext;
  SemanticContext context(std::make_shared<SemanticAnalysisState>());
  {
    SemanticContext::LifetimeScopeGuard outer(context, true);
    context.declareLifetime("outer");
    {
      SemanticContext::LifetimeScopeGuard inner(context, false);
      context.declareLifetime("inner");
      EXPECT_EQ(context.activeLifetimeNames(),
                (std::vector<std::string>{"outer", "inner"}));
      EXPECT_FALSE(context.allowsThisLifetime());
    }
    EXPECT_EQ(context.activeLifetimeNames(),
              (std::vector<std::string>{"outer"}));
    EXPECT_TRUE(context.allowsThisLifetime());
    EXPECT_THROW(
        {
          SemanticContext::LifetimeScopeGuard global(context, false, true);
          EXPECT_TRUE(context.activeLifetimeNames().empty());
          EXPECT_FALSE(context.allowsThisLifetime());
          context.declareLifetime("global");
          sun::support::logAndThrowError("initializer analysis failed");
        },
        sun::support::SunError);
    EXPECT_EQ(context.activeLifetimeNames(),
              (std::vector<std::string>{"outer"}));
    EXPECT_TRUE(context.allowsThisLifetime());
  }
  EXPECT_TRUE(context.activeLifetimeNames().empty());
  EXPECT_FALSE(context.allowsThisLifetime());
}

/** Imported shapes can resolve an alias before import completion visits it. */
TEST_F(TypeAnalysis_SemanticAnalyzer, PreparesImportedAliasBeforeClassShape) {
  auto moon = bundle('a');
  auto& body = const_cast<BlockExprAST&>(moon->getBody());
  auto& definition = static_cast<ClassDefinitionAST&>(*body.getBody().front());
  definition.getMutableFields().front().type = TypeAnnotation("Scalar");
  auto alias =
      std::make_unique<DeclareTypeAST>(TypeAnnotation("i32"), "Scalar");
  alias->setPrecompiled(true);
  alias->sourceDeclaration().imported =
      LibraryDeclarationIdentity{key('a', 10).encoding()};
  body.addExpression(std::move(alias));
  const auto root = key('a', 1).encoding();
  moon->importedDeclarations.push_back(
      {key('a', 10).encoding(), static_cast<uint32_t>(DeclarationKind::Alias),
       "Scalar", root, root});
  add(std::move(moon));
  ASSERT_NO_THROW(analyzer.analyzeProgram(tree, std::string(64, 'f')));
  auto* scope = context.lookupModuleScope(
      results->declarationRegistry.findDeclarationByPersistentId(key('a', 1)));
  ASSERT_NE(scope, nullptr);
  SemanticContext::ScopeSwitchGuard definitionScope(context, scope);
  EXPECT_EQ(context.findTypeAlias("Scalar"), sun::types::Types::Int32());
}

/** Moon-library importing retains template syntax without inspecting its body. */
TEST_F(TypeAnalysis_SemanticAnalyzer, SkipsImportedTemplateBody) {
  const auto& retained = addImportedFunctionBody(true);
  ASSERT_NO_THROW(analyzer.analyzeProgram(tree, std::string(64, 'f')));
  EXPECT_FALSE(
      context.expressionFacts().get(*retained.getBody().getBody().front()));
  EXPECT_EQ(analyzer.phase(), SemanticAnalysisPhase::OutsideProgramAnalysis);
}

/** A real body reaching Moon-library importing is an internal phase violation. */
TEST_F(TypeAnalysis_SemanticAnalyzer, RejectsBodyDuringImportPreparation) {
  const auto& function = addImportedFunctionBody(false);
  try {
    analyzer.analyzeProgram(tree, std::string(64, 'f'));
    FAIL() << "Expected body entry to fail during Moon-library importing";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what())
                  .find("cannot analyze a body in this semantic phase"),
              std::string::npos);
  }
  EXPECT_FALSE(
      context.expressionFacts().get(*function.getBody().getBody().front()));
  EXPECT_EQ(analyzer.phase(), SemanticAnalysisPhase::OutsideProgramAnalysis);
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
}

/** Skipping an imported template never skips checking its concrete instance. */
TEST_F(TypeAnalysis_SemanticAnalyzer, ChecksImportedTemplateSpecialization) {
  addImportedFunctionBody(true);
  ASSERT_NO_THROW(analyzer.analyzeProgram(tree, std::string(64, 'f')));
  auto* scope = context.lookupModuleScope(
      results->declarationRegistry.findDeclarationByPersistentId(key('a', 1)));
  ASSERT_NE(scope, nullptr);
  SemanticContext::ScopeSwitchGuard definitionScope(context, scope);
  const auto generic = context.lookupGenericFunction("retained");
  ASSERT_TRUE(generic);
  ASSERT_TRUE(analyzer.generics().instantiateGenericFunction(
      analyzer, generic, {sun::types::Types::Int32()}));
  try {
    analyzer.generics().analyzeQueuedSpecializations(analyzer);
    FAIL() << "Expected the concrete body to reject its unresolved name";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what()).find("missing"), std::string::npos);
  }
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
}
