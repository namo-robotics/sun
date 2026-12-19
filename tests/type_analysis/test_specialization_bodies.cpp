/** Checks explicit scheduling of prepared generic specialization bodies. */
#include <gtest/gtest.h>

#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/lambda_ast.h"
#include "parsing/lowering_pass.h"
#include "parsing/parser.h"
#include "semantic_analysis/passes/declaration_identity_pass.h"
#include "semantic_analysis/passes/declaration_naming_pass.h"
#include "semantic_analysis/passes/field_initializer_preparation_pass.h"
#include "semantic_analysis/passes/type_registration_pass.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/semantic_analysis_state.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_context.h"
#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "support/error.h"
#include "support/timing/timing_record.h"
#include "support/timing/timing_session.h"
#include "support/timing/timing_stage.h"
#include "types/type_factory.h"

/** Keeps the preparation-only fixture local to these tests. */
namespace {
using namespace sun::semantic_analysis;
using sun::types::Types;

/** Prepare declarations without checking source or specialization bodies. */
class TypeAnalysis_SpecializationBodies : public ::testing::Test {
 protected:
  std::shared_ptr<SemanticAnalysisState> results =
      std::make_shared<SemanticAnalysisState>();
  SemanticAnalyzer analyzer{results};
  SemanticContext& context = analyzer.context();
  std::unique_ptr<sun::ast::BlockExprAST> tree;
  std::vector<std::unique_ptr<sun::ast::BlockExprAST>> earlierTrees;

  /** Parse and lower source while preserving syntax referenced by prior checks.
   */
  void parse(const std::string& source) {
    std::istringstream input;
    sun::parsing::Parser parser(input);
    if (tree) {
      earlierTrees.push_back(std::move(tree));
    }
    tree = parser.parseString(source);
    sun::parsing::LoweringPass().run(*tree);
  }

  /** Register a complete test program without draining body jobs. */
  void prepare(const std::string& source) {
    parse(source);
    passes::FieldInitializerPreparationPass().run(*tree);
    passes::DeclarationIdentityPass(results->declarationRegistry,
                                    results->prototypes)
        .run(*tree);
    passes::DeclarationNamingPass(results->expressions).run(*tree);
    passes::TypeRegistrationPass(context).run(*tree);
    analyzer.declarations().collectDeclarations(*tree);
  }

  /** Prepare one concrete function specialization without checking its body. */
  SpecializedFunctionInfo function(const std::string& name) {
    const auto* generic = context.lookupGenericFunction(name);
    EXPECT_NE(generic, nullptr);
    return analyzer.generics()
        .instantiateGenericFunction(*generic, {Types::Int32()})
        .value();
  }
};
}  // namespace

/** Invalid class, function and method bodies fail only at the explicit drain.
 */
TEST_F(TypeAnalysis_SpecializationBodies, BodiesWaitUntilDrain) {
  prepare(R"(
    /** A class with a concrete-only invalid method body. */
    class Box<T> {
      var value: T;
      /** Must remain unchecked during shape preparation. */
      method bad() i32 { return missing; }
    }
    /** Must remain unchecked during signature preparation. */
    function bad<T>(value: T) i32 { return missing; }
    /** Supplies a method template on an ordinary class. */
    class Owner {
      /** Must remain unchecked during method specialization. */
      method bad<T>(value: T) i32 { return missing; }
    }
  )");
  auto& generics = analyzer.generics();
  auto type = generics.instantiateGenericClass("Box", {Types::Int32()});
  ASSERT_NE(type->getField("value"), nullptr);
  auto callable = function("bad");
  EXPECT_EQ(callable.returnType, Types::Int32());
  auto method = generics.instantiateGenericMethod(context.lookupClass("Owner"),
                                                  "bad", {Types::Int32()});
  ASSERT_NE(method, nullptr);
  EXPECT_EQ(context.state()
                .prototypes.get(method->getProto())
                .getResolvedReturnType(),
            Types::Int32());
  EXPECT_TRUE(generics.hasPendingBodies());
  auto* scope = context.scope();
  const auto file = context.currentSourceFileId();
  auto owner = context.getCurrentClass();
  EXPECT_THROW(generics.analyzePendingBodies(), sun::support::SunError);
  EXPECT_FALSE(generics.hasPendingBodies());
  EXPECT_EQ(context.scope(), scope);
  EXPECT_EQ(context.currentSourceFileId(), file);
  EXPECT_EQ(context.getCurrentClass(), owner);

  // Each callable path must fail at draining even without a class job ahead.
  prepare(R"(
    /** A standalone invalid callable. */
    function standalone<T>() i32 { return missing; }
    /** A separate owner for the invalid method. */
    class Other {
      /** An invalid method specialization. */
      method bad<T>() i32 { return missing; }
    }
  )");
  function("standalone");
  EXPECT_THROW(generics.analyzePendingBodies(), sun::support::SunError);
  generics.instantiateGenericMethod(context.lookupClass("Other"), "bad",
                                    {Types::Int32()});
  EXPECT_THROW(generics.analyzePendingBodies(), sun::support::SunError);
  EXPECT_FALSE(generics.hasPendingBodies());
}

/** A drain handles recursive cache hits and newly requested bodies exactly
 * once. */
TEST_F(TypeAnalysis_SpecializationBodies, DrainsNestedAndRecursiveJobs) {
  prepare(R"(
    /** Starts a mutual recursion chain. */
    function first<T>(n: i32) i32 {
      if (n == 0) { return 0; }
      return second<T>(n - 1);
    }
    /** Reuses the already published first specialization. */
    function second<T>(n: i32) i32 { return first<T>(n); }
  )");
  auto first = function("first");
  auto repeated = function("first");
  EXPECT_EQ(first.specializedAST, repeated.specializedAST);
  EXPECT_FALSE(analyzer.context().expressionFacts().get(
      *first.specializedAST->getBody().getBody().back()));
  ASSERT_NO_THROW(analyzer.generics().analyzePendingBodies());
  EXPECT_FALSE(analyzer.generics().hasPendingBodies());
  EXPECT_TRUE(analyzer.context().expressionFacts().get(
      *first.specializedAST->getBody().getBody().back()));
  function("first");
  function("second");
  EXPECT_FALSE(analyzer.generics().hasPendingBodies());
  EXPECT_NO_THROW(analyzer.generics().analyzePendingBodies());
}

/** Constructor initialization checks remain deferred along with class bodies.
 */
TEST_F(TypeAnalysis_SpecializationBodies, ConstructorChecksWaitUntilDrain) {
  prepare(R"(
    /** Leaves a field uninitialized for the queued constructor check. */
    class Box<T> {
      var value: T;
      /** Intentionally fails to initialize value. */
      init() {}
    }
  )");
  ASSERT_NO_THROW(
      analyzer.generics().instantiateGenericClass("Box", {Types::Int32()}));
  EXPECT_THROW(analyzer.generics().analyzePendingBodies(),
               sun::support::SunError);
  EXPECT_FALSE(analyzer.generics().hasPendingBodies());
}

/** Nested declaration collection is restored independently of body scheduling.
 */
TEST_F(TypeAnalysis_SpecializationBodies, CollectionDepthRestoresAfterFailure) {
  EXPECT_THROW(prepare(R"(
    /** Contains an unresolved field annotation. */
    module nested {
      /** Fails while collecting a nested declaration. */
      class Broken { var field: Missing; }
    }
  )"),
               sun::support::SunError);
  EXPECT_FALSE(context.isCollectingDeclarations());
}

/** An analysis failure discards jobs prepared before the failing declaration.
 */
TEST_F(TypeAnalysis_SpecializationBodies, AnalysisFailureDiscardsPendingJobs) {
  prepare(R"(
    /** Defers an invalid body until whole-program analysis. */
    function queued<T>() i32 { return missing; }
  )");
  function("queued");
  EXPECT_TRUE(analyzer.generics().hasPendingBodies());
  EXPECT_THROW(analyzer.analyzeProgram(*tree, std::string(64, 'f')),
               sun::support::SunError);
  EXPECT_FALSE(analyzer.generics().hasPendingBodies());
}

/** Compiled instances and symbolic class shapes never enqueue concrete bodies.
 */
TEST_F(TypeAnalysis_SpecializationBodies, CompiledAndAbstractShapesSkipBodies) {
  prepare(R"(
    /** Supplies a template with bodies that must not run in either path. */
    class Box<T> {
      var value: T;
      /** Intentionally invalid if concrete body checking is attempted. */
      method bad() i32 { return missing; }
    }
  )");
  auto* generic = context.lookupGenericClass("Box");
  ASSERT_NE(generic, nullptr);
  auto parameter = sun::semantic_analysis::makeTypeParameter(
      generic->typeParameters[0], results->declarationRegistry,
      results->declarationRegistry.getDeclarationIdentity(*(generic->AST))
          .typeParameters[0]);
  ASSERT_NO_THROW(
      analyzer.generics().instantiateGenericClass(*generic, {parameter}));
  EXPECT_FALSE(analyzer.generics().hasPendingBodies());

  PersistentDeclarationId::assignOriginals(*tree, results->declarationRegistry,
                                           std::string(64, 'a'));
  auto& ast = const_cast<sun::ast::ClassDefinitionAST&>(*generic->AST);
  ast.setPrecompiled(true);
  ast.addCompiledSpecialization(
      PersistentDeclarationId::specialization(
          PersistentDeclarationId::fromDeclaration(
              results->declarationRegistry.getDeclarationId(ast),
              results->declarationRegistry),
          {PersistentTypeId::primitive("i32")})
          .encoding());
  ASSERT_NO_THROW(
      analyzer.generics().instantiateGenericClass(*generic, {Types::Int32()}));
  EXPECT_FALSE(analyzer.generics().hasPendingBodies());
}

/** One drain follows work discovered across every kind of specialization job.
 */
TEST_F(TypeAnalysis_SpecializationBodies, DrainsClassFunctionAndMethodChain) {
  prepare(R"(
    /** Supplies a class and a method template requested from a queued function. */
    class Box<T> {
      var value: T;
      /** Requests another callable while its own body is being drained. */
      method answer<U>(value: U) U { return finish<U>(value); }
    }
    /** Finishes the queue's chain of requests. */
    function finish<T>(value: T) T { return value; }
    /** Requests the class and method from a delayed body. */
    function start<T>(value: T) T {
      var box: Box<T> = { value: value };
      return box.answer<T>(value);
    }
  )");
  function("start");
  ASSERT_NO_THROW(analyzer.generics().analyzePendingBodies());
  EXPECT_FALSE(analyzer.generics().hasPendingBodies());
  function("finish");
  auto box =
      analyzer.generics().instantiateGenericClass("Box", {Types::Int32()});
  auto method = analyzer.generics().instantiateGenericMethod(box, "answer",
                                                             {Types::Int32()});
  ASSERT_NE(method, nullptr);
  EXPECT_FALSE(analyzer.generics().hasPendingBodies());
}

/** A callable with unresolved type arguments does not create a concrete body
 * job. */
TEST_F(TypeAnalysis_SpecializationBodies, AbstractCallableWaitsForArguments) {
  prepare(R"(
    /** Supplies a symbolic type argument without instantiating its owner. */
    class Box<T> { var value: T; }
    /** Remains a template until a concrete argument is supplied. */
    function identity<T>(value: T) T { return value; }
  )");
  const auto* box = context.lookupGenericClass("Box");
  auto parameter = sun::semantic_analysis::makeTypeParameter(
      box->typeParameters[0], results->declarationRegistry,
      results->declarationRegistry.getDeclarationIdentity(*(box->AST))
          .typeParameters[0]);
  auto callable = analyzer.generics().instantiateGenericFunction(
      *context.lookupGenericFunction("identity"), {parameter});
  EXPECT_FALSE(callable);
  EXPECT_FALSE(analyzer.generics().hasPendingBodies());
}

/** A free generic function called by a method does not gain a receiver. */
TEST_F(TypeAnalysis_SpecializationBodies, FreeCallableDoesNotInheritThis) {
  prepare(R"(
    /** Cannot access a caller's receiver through a free function. */
    function outside<T>() i32 { return this.value; }
    /** Requests the free function while a class context is active. */
    class Owner {
      var value: i32;
      /** Queues the free function from within a method specialization. */
      method call<T>() i32 { return outside<T>(); }
    }
  )");
  analyzer.generics().instantiateGenericMethod(context.lookupClass("Owner"),
                                               "call", {Types::Int32()});
  EXPECT_THROW(analyzer.generics().analyzePendingBodies(),
               sun::support::SunError);
  EXPECT_FALSE(analyzer.generics().hasPendingBodies());
}

/** Signature specializations do not enter bodies until source analysis starts.
 */
TEST_F(TypeAnalysis_SpecializationBodies, WholeProgramBodiesFollowPreparation) {
  parse(R"(
    /** Supplies a specialization requested by a top-level signature. */
    class Box<T> {
      var value: T;
      /** Provides a concrete method body to defer. */
      method size() i32 { return 1; }
    }
    /** Resolves Box before any source body is checked. */
    function accept(value: ref Box<i32>) i32 { return value.size(); }
  )");
  ASSERT_NO_THROW(analyzer.analyzeProgram(*tree, std::string(64, 'f')));
  EXPECT_EQ(analyzer.phase(), SemanticAnalysisPhase::OutsideProgramAnalysis);
}

/** A failed body restores phase state and closes its timing records. */
TEST_F(TypeAnalysis_SpecializationBodies, FailedBodyRestoresPhaseAndTiming) {
  parse(R"(
    /** Fails after preparation has completed. */
    function invalid() i32 { return missing; }
  )");
  sun::support::TimingSession session(true, false);
  EXPECT_THROW(analyzer.analyzeProgram(*tree, std::string(64, 'f')),
               sun::support::SunError);
  EXPECT_EQ(analyzer.phase(), SemanticAnalysisPhase::OutsideProgramAnalysis);
  bool foundBodies = false;
  for (const auto& record : session.records()) {
    EXPECT_GE(record.end, record.start);
    foundBodies |= record.stage == &sun::support::timing_stages::SemanticBodies;
    EXPECT_NE(record.stage, &sun::support::timing_stages::SemanticPublication);
  }
  EXPECT_TRUE(foundBodies);
}

/** Semantic substages retain the aggregate parent and drain nesting. */
TEST_F(TypeAnalysis_SpecializationBodies, MeasuresSemanticSubstages) {
  parse(R"(
    /** Supplies a small successful body for timing. */
    function value() i32 { return 7; }
  )");
  sun::support::TimingSession session(true, false);
  {
    sun::support::TimingStage aggregate(
        sun::support::timing_stages::SemanticAnalysis);
    ASSERT_NO_THROW(analyzer.analyzeProgram(*tree, std::string(64, 'f')));
  }
  namespace stages = sun::support::timing_stages;
  const std::vector<const stages::StageDefinition*> expected{
      &stages::SemanticImports,
      &stages::SemanticDeclarations,
      &stages::SemanticSignatures,
      &stages::SemanticConstructionInputs,
      &stages::SemanticDeclarationConstruction,
      &stages::SemanticBodies,
      &stages::SemanticInitializers,
      &stages::SemanticPublication};
  const auto records = session.records();
  ASSERT_FALSE(records.empty());
  const auto aggregate = records.front().stageId;
  std::vector<const stages::StageDefinition*> actual;
  int64_t bodies = 0;
  unsigned drains = 0;
  for (const auto& record : records) {
    EXPECT_GE(record.end, record.start);
    if (record.parentStageId == aggregate) {
      actual.push_back(record.stage);
    }
    if (record.stage == &stages::SemanticBodies) {
      bodies = record.stageId;
    }
    if (record.stage == &stages::SemanticSpecializationBodies) {
      ASSERT_NE(bodies, 0);
      EXPECT_EQ(record.parentStageId, bodies);
      ++drains;
    }
  }
  EXPECT_EQ(actual, expected);
  EXPECT_GT(drains, 0u);
}

/** Declaration collection rejects body entry before visiting its statements. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsFunctionBodyDuringCollection) {
  prepare(R"(
    /** Must remain untouched while declarations are being collected. */
    function invalid() i32 { return missing; }
  )");
  auto& function =
      static_cast<sun::ast::FunctionAST&>(*tree->getBody().front());
  auto* scope = context.scope();
  {
    SemanticContext::DeclarationCollectionGuard collection(context);
    try {
      analyzer.bodies().analyzeFunction(function);
      FAIL() << "Expected body entry to fail during declaration collection";
    } catch (const sun::support::SunError& error) {
      EXPECT_NE(std::string(error.what()).find("while collecting declarations"),
                std::string::npos);
    }
    EXPECT_EQ(context.scope(), scope);
    EXPECT_FALSE(
        context.expressionFacts().get(*function.getBody().getBody().front()));
  }
  EXPECT_FALSE(context.isCollectingDeclarations());
  EXPECT_THROW(analyzer.bodies().analyzeFunction(function),
               sun::support::SunError);
}

/** A specialization drain also rejects bodies during declaration collection. */
TEST_F(TypeAnalysis_SpecializationBodies,
       RejectsSpecializedBodyDuringCollection) {
  prepare(R"(
    /** Provides a valid body whose premature entry must still be rejected. */
    function value<T>() i32 { return 7; }
  )");
  auto callable = function("value");
  SemanticContext::DeclarationCollectionGuard collection(context);
  try {
    analyzer.generics().analyzePendingBodies();
    FAIL() << "Expected the specialization drain to reject body entry";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what()).find("while collecting declarations"),
              std::string::npos);
  }
  EXPECT_FALSE(analyzer.generics().hasPendingBodies());
  EXPECT_FALSE(context.expressionFacts().get(
      *callable.specializedAST->getBody().getBody().front()));
}

/** A nested lambda is accepted during the body's normal analysis phase. */
TEST_F(TypeAnalysis_SpecializationBodies, AllowsNestedLambdaInBodyPhase) {
  parse(R"(
    /** Enters both the named function and the local lambda. */
    function value() i32 {
      var read = []() => i32 { return 7; };
      return read();
    }
  )");
  ASSERT_NO_THROW(analyzer.analyzeProgram(*tree, std::string(64, 'f')));
}

/** The specialization handler accepts bodies during the normal drain. */
TEST_F(TypeAnalysis_SpecializationBodies, AllowsSpecializationInBodyPhase) {
  parse(R"(
    /** Supplies a template body and a concrete specialization body. */
    function specialized<T>() i32 { return 7; }
    /** Requests the concrete body while checking ordinary source. */
    function value() i32 { return specialized<i32>(); }
  )");
  ASSERT_NO_THROW(analyzer.analyzeProgram(*tree, std::string(64, 'f')));
}

/** Lambda entry rejects declaration collection before creating a body scope. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsLambdaBodyDuringCollection) {
  sun::ast::LambdaAST lambda(
      std::make_unique<sun::ast::PrototypeAST>(
          "", std::vector<std::pair<std::string, sun::ast::TypeAnnotation>>{}),
      std::make_unique<sun::ast::BlockExprAST>());
  auto* scope = context.scope();
  SemanticContext::DeclarationCollectionGuard collection(context);
  try {
    analyzer.bodies().analyzeLambda(lambda);
    FAIL() << "Expected lambda entry to fail during declaration collection";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what()).find("while collecting declarations"),
              std::string::npos);
  }
  EXPECT_EQ(context.scope(), scope);
}
