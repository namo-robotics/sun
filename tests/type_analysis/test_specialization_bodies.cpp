#include "../support/analysis_construction.h"
/** Checks explicit scheduling of prepared generic specialization bodies. */
#include <gtest/gtest.h>

#include <barrier>
#include <exception>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/function_ast.h"
#include "ast/lambda_ast.h"
#include "ast/module_ast.h"
#include "ast/return_expr_ast.h"
#include "ast/type_annotation.h"
#include "ast/variable_creation_ast.h"
#include "borrow_checker/borrow_checker.h"
#include "driver/execution_utils.h"
#include "parsing/lowering_pass.h"
#include "parsing/parser.h"
#include "semantic_analysis/analysis_context.h"
#include "semantic_analysis/constants/constant_evaluator.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/declarations/records/field_declaration_record.h"
#include "semantic_analysis/declarations/records/function_declaration_record.h"
#include "semantic_analysis/declarations/records/interface_declaration_record.h"
#include "semantic_analysis/declarations/records/lambda_declaration_record.h"
#include "semantic_analysis/declarations/records/parameter_declaration_record.h"
#include "semantic_analysis/declarations/records/variable_declaration_record.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/passes/declaration_identity_pass.h"
#include "semantic_analysis/passes/declaration_naming_pass.h"
#include "semantic_analysis/passes/field_initializer_preparation_pass.h"
#include "semantic_analysis/passes/global_initialization_planning_pass.h"
#include "semantic_analysis/passes/global_registration_pass.h"
#include "semantic_analysis/passes/type_registration_pass.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/analysis_session.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "support/error.h"
#include "support/timing/timing_record.h"
#include "support/timing/timing_session.h"
#include "support/timing/timing_stage.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/interface_type.h"
#include "types/pointer_types.h"
#include "types/type_factory.h"

using sun::semantic_analysis::DeclarationState;

/** Keeps the preparation-only fixture local to these tests. */
namespace {
using namespace sun::semantic_analysis;
using sun::types::Types;

/** Detect accidental exposure of initial preparation through worker state. */
template <typename State>
concept ExposesProgramPreparation =
    requires(State& state) { state.prepareAnalysisSession(); };

static_assert(!ExposesProgramPreparation<AnalysisContext>);

/** Prevent the analyzer from reacquiring a semantic construction service. */
template <typename Analyzer>
concept ExposesSemanticBuilder =
    requires(Analyzer& analyzer) { analyzer.builder(); };
static_assert(!ExposesSemanticBuilder<SemanticAnalyzer>);
static_assert(
    !std::is_constructible_v<program::SemanticUnitBuilder, AnalysisContext&>);

/** Prepare declarations without checking source or specialization bodies. */
class TypeAnalysis_SpecializationBodies : public ::testing::Test {
 protected:
  std::shared_ptr<AnalysisSession> results =
      std::make_shared<AnalysisSession>();
  SemanticAnalyzer analyzer{results};
  AnalysisContext& context = analyzer.state();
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

  /** Collect declarations without draining bodies or pending contracts.
   * @param source Program to parse and register.
   * @param constructRecords Whether to populate canonical declaration records.
   */
  void prepare(const std::string& source, bool constructRecords = false) {
    parse(source);
    passes::FieldInitializerPreparationPass().run(*tree);
    passes::DeclarationIdentityPass(*results).run(*tree);
    passes::DeclarationNamingPass(results->declarationNames).run(*tree);
    passes::GlobalRegistrationPass(results->declarationRegistry,
                                   results->declarationNames)
        .run(*tree);
    passes::TypeRegistrationPass(context).run(*tree);
    if (constructRecords) {
      PersistentDeclarationId::assignOriginals(
          *tree, results->declarationRegistry, std::string(64, 'f'));
      analyzer.analysisResult().setRecordingEnabled(true);
    }
    {
      AnalysisContext::CollectDeclarationsGuard collection(context);
      analyzer.declarations().bindUsingStatements(*tree);
      analyzer.declarations().mergePartialClasses(*tree);
    }
    analyzer.declarations().collectDeclarations(*tree);
  }

  /** Check that declaration collection reports the requested diagnostic.
   * @param source Source whose declarations must fail preparation.
   * @param diagnostic Required text in the compiler error.
   */
  void expectPreparationError(const std::string& source,
                              const std::string& diagnostic) {
    try {
      prepare(source);
      FAIL() << "Expected diagnostic: " << diagnostic;
    } catch (const sun::support::SunError& error) {
      EXPECT_NE(std::string(error.what()).find(diagnostic), std::string::npos)
          << error.what();
    }
  }

  /** Enter a parameter scope binding the caller and receiver lifetimes. */
  void enterCallerParameterScope() {
    auto& parameters = context.enterTypeParamScope({}, {});
    const auto lifetime = results->declarationRegistry.registerDeclaration(
        DeclarationKind::LifetimeParameter, "caller");
    parameters.declareLifetimeParameter(
        "caller", LifetimeUse{LifetimeKind::Parameter, lifetime});
    parameters.declareLifetimeParameter(
        "this", LifetimeUse{LifetimeKind::Receiver, {}});
  }

  /** Prepare one concrete function specialization without checking its body. */
  DeclarationId function(const std::string& name) {
    const auto generic = context.lookupGenericFunction(name);
    EXPECT_TRUE(generic);
    return analyzer.generics()
        .instantiateGenericFunction(analyzer, generic, {Types::Int32()})
        .value();
  }
};

/** Exercises early identity reservation for each nominal specialization kind.
 */
class TypeAnalysis_SpecializationReservation
    : public TypeAnalysis_SpecializationBodies,
      public ::testing::WithParamInterface<const char*> {};
}  // namespace

/** Signature lookup cannot choose a scope for an unregistered declaration. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsUnregisteredFunctionScope) {
  parse(R"(
    /** Has no registered lexical context yet. */
    function value() i32 { return 1; }
  )");
  auto& function = static_cast<sun::ast::FunctionAST&>(*tree->getBody()[0]);
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      analyzer.declarations().resolveCallableInputs(function),
      "definition scope was not registered");
  EXPECT_EQ(results
                ->getDeclarationConstruction(
                    results->declarationRegistry.getDeclarationId(
                        function.getProto()))
                .definitionScope,
            nullptr);
}

/** Signature preparation writes canonical records even when bodies are
 * disabled. */
TEST_F(TypeAnalysis_SpecializationBodies, PreparesContractWithoutBodyEmission) {
  prepare(R"(
    /** Leaves an invalid body for the later body-checking phase. */
    function convert(value: i32) i64 { return missing; }
  )");
  EXPECT_FALSE(analyzer.analysisResult().isRecordingEnabled());
  const auto& function =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody()[0]);
  const auto id = results->declarationRegistry.getDeclarationId(function);
  const auto& record =
      dynamic_cast<const sun::semantic_analysis::FunctionDeclarationRecord&>(
          results->declarationRegistry.getDeclarationRecord(id));
  ASSERT_TRUE(record.type);
  EXPECT_TRUE(record.origins.empty());
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(id));
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(id),
            DeclarationState::Declared);
  const auto signature = context.types()->getTypeRecord(record.type);
  ASSERT_EQ(signature.parameters.size(), 1u);
  ASSERT_EQ(record.parameters.size(), 1u);
  EXPECT_EQ(context.types()->getTypeRecord(signature.parameters[0]).bitWidth,
            32u);
  EXPECT_EQ(context.types()->getTypeRecord(signature.result).bitWidth, 64u);
  EXPECT_EQ(
      results->declarationRegistry.getDeclarationRecord(record.parameters[0])
          .getType(),
      signature.parameters[0]);
}

/** Output construction rejects missing analysis results instead of preparing
 * them. */
TEST_F(TypeAnalysis_SpecializationBodies,
       BuilderRejectsUnpreparedFunctionContract) {
  parse(R"(
    /** Its registered identity is not yet a resolved signature. */
    function identity(value: i32) i32 { return value; }
  )");
  passes::DeclarationIdentityPass(*results).run(*tree);
  passes::DeclarationNamingPass(results->declarationNames).run(*tree);
  passes::TypeRegistrationPass(context).run(*tree);
  const auto id =
      results->declarationRegistry.getDeclarationId(*tree->getBody().front());
  const auto originalState =
      results->declarationRegistry.getDeclarationState(id);
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      program::SemanticUnitBuilder(analyzer.analysisResult())
          .selectFunctionDeclaration(id),
      "requires a prepared declaration contract");
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(id),
            originalState);
  EXPECT_FALSE(results->declarationRegistry.getDeclarationRecord(id).getType());
}

/** Export-only metadata belongs to the unit, not the shared analysis contract.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       TemplateOutputPreservesAnalysisContract) {
  parse(R"(
    /** Remains available for later specialization by an importer. */
    function identity<T>(value: T) T { return value; }
    /** Provides a concrete body beside the template. */
    function main() i32 { return 0; }
  )");
  const auto unit =
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
  const auto id =
      results->declarationRegistry.getDeclarationId(*tree->getBody().front());
  const auto& prepared =
      results->declarationRegistry
          .getDeclarationRecord<FunctionDeclarationRecord>(id);
  ASSERT_TRUE(prepared.generic);
  EXPECT_TRUE(prepared.generic->environment.empty());
  EXPECT_TRUE(prepared.origins.empty());
  const auto& output =
      unit->declarations().getDefinedRecord<FunctionDeclarationRecord>(id);
  ASSERT_TRUE(output.generic);
  EXPECT_FALSE(output.generic->environment.empty());
  EXPECT_FALSE(output.origins.empty());
}

/** Prepared lookup facts survive removal of frontend declaration inputs. */
TEST_F(TypeAnalysis_SpecializationBodies, ReadsContractWithoutRetainedSyntax) {
  prepare(R"(
    module api {
      /** Promises a definition supplied after declaration collection. */
      public declare function convert(value: i32) i64;
    }
  )");
  const auto id =
      context.currentScope().lookupQualifiedFunction(context, "api.convert");
  ASSERT_TRUE(id);
  results->declarations.erase(id);
  EXPECT_EQ(results->getCallableParamTypes(id),
            (std::vector<sun::types::TypePtr>{Types::Int32()}));
  EXPECT_FALSE(results->hasCallableVariadicTypes(id));
  EXPECT_TRUE(results->getCallableVariadicTypes(id).empty());
  EXPECT_EQ(results->getCallableReturnType(id), Types::Int64());
  const auto signature = results->getCallableSignature(id);
  EXPECT_EQ(signature.qualifiedName, QualifiedName({"api"}, "convert"));
  EXPECT_EQ(signature.visibility, Visibility::Public);
  EXPECT_TRUE(signature.isForwardDeclaration);
  EXPECT_FALSE(signature.isCExtern);
  ASSERT_EQ(signature.paramTypes.size(), 1u);
  EXPECT_EQ(signature.paramTypes.front(), Types::Int32());
  EXPECT_EQ(signature.returnType, Types::Int64());
}

/** Receiver exclusion uses contract metadata after frontend inputs are gone. */
TEST_F(TypeAnalysis_SpecializationBodies, ReadsMethodParametersWithoutSyntax) {
  prepare(R"(
    /** Supplies a receiver before its method body is checked. */
    class Box {
      /** Leaves body checking for a later phase. */
      method convert(value: i32) i64 { return missing; }
    }
  )");
  const auto& definition =
      static_cast<const sun::ast::ClassDefinitionAST&>(*tree->getBody()[0]);
  const auto id = results->declarationRegistry.getDeclarationId(
      *definition.getMethods()[0].function);
  ASSERT_TRUE(id);
  results->declarations.erase(id);
  EXPECT_EQ(results->getCallableParamTypes(id),
            (std::vector<sun::types::TypePtr>{Types::Int32()}));
}

/** Variadic method contracts keep the receiver outside fixed and pack lists. */
TEST_F(TypeAnalysis_SpecializationBodies, SeparatesVariadicMethodReceiver) {
  prepare(R"(
    /** Supplies a receiver for a variadic method specialization. */
    class Box {
      /** Leaves body checking for a later phase. */
      method convert<T>(value: T, rest...) T { return missing; }
    }
  )");
  const auto owner = context.lookupClass("Box");
  ASSERT_TRUE(owner);
  for (const auto& pack :
       {std::vector<sun::types::TypePtr>{Types::Bool(), Types::Int64()},
        std::vector<sun::types::TypePtr>{}}) {
    const auto id = analyzer.generics().instantiateGenericMethod(
        analyzer, owner, "convert", {Types::Int32()}, pack);
    ASSERT_TRUE(id);
    const auto& record = dynamic_cast<const FunctionDeclarationRecord&>(
        results->declarationRegistry.getDeclarationRecord(id));
    ASSERT_TRUE(record.receiver);
    ASSERT_EQ(record.parameters.size(), 1u + pack.size());
    EXPECT_NE(record.parameters.front(), record.receiver);
    const auto signature = context.types()->getTypeRecord(record.type);
    EXPECT_EQ(signature.receiver,
              results->declarationRegistry.getDeclarationRecord(record.receiver)
                  .getType());
    EXPECT_EQ(signature.parameters.size(), record.parameters.size());
    EXPECT_EQ(record.lifetimes.parameters.size(), record.parameters.size());
    results->declarations.erase(id);
    EXPECT_EQ(results->getCallableParamTypes(id),
              (std::vector<sun::types::TypePtr>{Types::Int32()}));
    EXPECT_EQ(results->getCallableVariadicTypes(id), pack);
  }
}

/** Expanded and empty packs remain distinguishable without retained syntax. */
TEST_F(TypeAnalysis_SpecializationBodies,
       ReadsVariadicParametersWithoutSyntax) {
  prepare(R"(
    /** Prepares each pack without checking this invalid body. */
    function convert<T>(value: T, rest...) T { return missing; }
  )");
  const auto generic = context.lookupGenericFunction("convert");
  ASSERT_TRUE(generic);
  for (const auto& pack :
       {std::vector<sun::types::TypePtr>{Types::Bool(), Types::Int64()},
        std::vector<sun::types::TypePtr>{}}) {
    const auto id = analyzer.generics().instantiateGenericFunction(
        analyzer, generic, {Types::Int32()}, pack);
    ASSERT_TRUE(id);
    results->declarations.erase(*id);
    EXPECT_EQ(results->getCallableParamTypes(*id),
              (std::vector<sun::types::TypePtr>{Types::Int32()}));
    EXPECT_TRUE(results->hasCallableVariadicTypes(*id));
    EXPECT_EQ(results->getCallableVariadicTypes(*id), pack);
    EXPECT_NO_THROW(results->setCallableVariadicTypes(*id, pack));
  }
}

/** Body checking cannot replace a completed contract with a different type. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsChangingPreparedSignature) {
  prepare(R"(
    /** Returns the supplied integer. */
    function identity(value: i32) i32 { return value; }
  )");
  const auto& function =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody()[0]);
  const auto id = results->declarationRegistry.getDeclarationId(function);
  EXPECT_FALSE(results->pendingCallables.contains(id));
  results->declarations.erase(id);
  EXPECT_NO_THROW(results->setCallableParamTypes(id, {Types::Int32()}));
  EXPECT_THROW(results->setCallableParamTypes(id, {Types::Int64()}),
               sun::support::SunError);
  EXPECT_THROW(results->setCallableReturnType(id, Types::Int64()),
               sun::support::SunError);
  EXPECT_EQ(results->getCallableSignature(id).returnType, Types::Int32());
}

/** Failed preparation cannot expose the inputs left by an interrupted checker.
 */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsFailedCallableInputs) {
  const auto id = results->declarationRegistry.registerDeclaration(
      DeclarationKind::Function, "interrupted");
  auto& inputs = results->pendingCallables[id];
  inputs.parameters = std::vector<sun::types::TypePtr>{Types::Int32()};
  inputs.result = Types::Int32();
  results->declarationRegistry.setDeclarationState(id,
                                                   DeclarationState::Failed);
  EXPECT_THROW(results->getCallableSignature(id), sun::support::SunError);
}

/** Both signature access paths remain usable while a body is being checked. */
TEST_F(TypeAnalysis_SpecializationBodies,
       ReadsSignatureDuringBodyConstruction) {
  prepare(R"(
    /** Its body is deliberately left unchecked. */
    function identity(value: i32) i32 { return value; }
  )");
  const auto& function =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody().front());
  const auto id = results->declarationRegistry.getDeclarationId(function);
  results->declarationRegistry.setDeclarationState(id,
                                                   DeclarationState::Defining);
  EXPECT_EQ(results->getCallableSignature(id).returnType, Types::Int32());
  EXPECT_EQ(
      results->getCallableReturnType(
          results->declarationRegistry.getDeclarationId(function.getProto())),
      Types::Int32());
}

/** Failed signature construction preserves the function and its binders, and
 * does not make the builder skip a subsequent complete construction. */
TEST_F(TypeAnalysis_SpecializationBodies,
       FailedFunctionConstructionPreservesRegisteredContract) {
  parse(R"(
    /** Returns the supplied value. */
    function identity<'owner>(value: i32) i32 { return value; }
  )");
  passes::DeclarationIdentityPass(*results).run(*tree);
  passes::DeclarationNamingPass(results->declarationNames).run(*tree);
  passes::TypeRegistrationPass(context).run(*tree);
  const auto& function =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody().front());
  auto& registry = results->declarationRegistry;
  const auto id = registry.getDeclarationId(function);
  const auto original =
      registry.getDeclarationRecord<FunctionDeclarationRecord>(id);
  const auto originalState = registry.getDeclarationState(id);
  const auto parameterId = original.parameters.at(0);
  const auto originalParameter =
      registry.getDeclarationRecord<ParameterDeclarationRecord>(parameterId);
  const auto originalParameterState = registry.getDeclarationState(parameterId);
  const auto lifetimeId = original.getLifetimeParameters().at(0);
  const auto originalLifetimeOrigins =
      registry.getDeclarationRecord(lifetimeId).origins.size();
  const auto originalLifetimeState = registry.getDeclarationState(lifetimeId);
  results->setCallableReturnType(id, Types::Int32());
  // An extra resolved parameter has no registered source or pack binder. The
  // error occurs after the first parameter and result lifetime are constructed.
  results->setCallableParamTypes(id, {Types::Int32(), Types::Int32()});
  EXPECT_THROW(analyzer.declarations().prepareFunctionDeclaration(id),
               std::out_of_range);
  const auto& unchanged =
      registry.getDeclarationRecord<FunctionDeclarationRecord>(id);
  EXPECT_EQ(unchanged.type, original.type);
  EXPECT_EQ(unchanged.qualifiedName, original.qualifiedName);
  EXPECT_EQ(unchanged.origins.size(), original.origins.size());
  EXPECT_EQ(unchanged.lifetimes.results.size(),
            original.lifetimes.results.size());
  EXPECT_EQ(unchanged.lifetimes.parameters.size(),
            original.lifetimes.parameters.size());
  EXPECT_EQ(registry.getDeclarationState(id), originalState);
  const auto& unchangedParameter =
      registry.getDeclarationRecord<ParameterDeclarationRecord>(parameterId);
  EXPECT_EQ(unchangedParameter.type, originalParameter.type);
  EXPECT_EQ(unchangedParameter.origins.size(),
            originalParameter.origins.size());
  EXPECT_EQ(registry.getDeclarationState(parameterId), originalParameterState);

  EXPECT_EQ(registry.getDeclarationRecord(lifetimeId).origins.size(),
            originalLifetimeOrigins);
  EXPECT_EQ(registry.getDeclarationState(lifetimeId), originalLifetimeState);

  results->setCallableParamTypes(id, {Types::Int64()});
  ASSERT_NO_THROW(analyzer.declarations().prepareFunctionDeclaration(id));
  EXPECT_EQ(registry.getDeclarationState(id), DeclarationState::Declared);
  const auto& prepared =
      registry.getDeclaredRecord<FunctionDeclarationRecord>(id);
  ASSERT_TRUE(prepared.type);
  EXPECT_EQ(prepared.lifetimes.results.size(), 1u);
  EXPECT_EQ(prepared.lifetimes.parameters.size(), 1u);
  const auto& preparedParameter =
      registry.getDeclaredRecord<ParameterDeclarationRecord>(parameterId);
  EXPECT_TRUE(preparedParameter.type);
  EXPECT_EQ(results->getCallableSignature(id).paramTypes.at(0), Types::Int64());
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(id));
}

/** Failed lambda construction leaves its registered binders available for
 * retry. */
TEST_F(TypeAnalysis_SpecializationBodies,
       FailedLambdaConstructionPreservesRegisteredParameters) {
  parse(R"(
    /** Supplies a lexical owner for the lambda. */
    function outer() i32 {
      var inner = <'owner>(value: i32) => i32 { return value; };
      return 0;
    }
  )");
  passes::DeclarationIdentityPass(*results).run(*tree);
  passes::DeclarationNamingPass(results->declarationNames).run(*tree);
  passes::TypeRegistrationPass(context).run(*tree);
  const auto& outer =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody().front());
  const auto& variable = static_cast<const sun::ast::VariableCreationAST&>(
      *outer.getBody().getBody().front());
  auto& registry = results->declarationRegistry;
  const auto id = registry.getDeclarationId(*variable.getValue());
  const auto original =
      registry.getDeclarationRecord<LambdaDeclarationRecord>(id);
  const auto originalState = registry.getDeclarationState(id);
  const auto parameterId = original.parameters.at(0);
  const auto originalParameter =
      registry.getDeclarationRecord<ParameterDeclarationRecord>(parameterId);
  const auto parameterState = registry.getDeclarationState(parameterId);
  const auto lifetimeId = original.getLifetimeParameters().at(0);
  const auto lifetimeState = registry.getDeclarationState(lifetimeId);
  results->setCallableReturnType(id, Types::Int32());
  results->setCallableParamTypes(id, {Types::Int32(), Types::Int32()});
  EXPECT_THROW(
      analyzer.declarations().prepareLambdaDeclaration(
          id, Types::Lambda(Types::Int32(), {Types::Int32(), Types::Int32()})),
      std::out_of_range);
  const auto& unchanged =
      registry.getDeclarationRecord<LambdaDeclarationRecord>(id);
  EXPECT_EQ(unchanged.type, original.type);
  EXPECT_EQ(unchanged.lifetimes.parameters.size(),
            original.lifetimes.parameters.size());
  EXPECT_EQ(registry.getDeclarationState(id), originalState);
  EXPECT_EQ(
      registry.getDeclarationRecord<ParameterDeclarationRecord>(parameterId)
          .type,
      originalParameter.type);
  EXPECT_EQ(registry.getDeclarationState(parameterId), parameterState);
  EXPECT_EQ(registry.getDeclarationState(lifetimeId), lifetimeState);

  results->setCallableParamTypes(id, {Types::Int64()});
  ASSERT_NO_THROW(analyzer.declarations().prepareLambdaDeclaration(
      id, Types::Lambda(Types::Int32(), {Types::Int64()})));
  const auto& prepared =
      registry.getDeclaredRecord<LambdaDeclarationRecord>(id);
  EXPECT_EQ(prepared.parameters, original.parameters);
  EXPECT_EQ(prepared.lifetimes.parameters.size(), 1u);
  EXPECT_TRUE(
      registry.getDeclaredRecord<ParameterDeclarationRecord>(parameterId).type);
  EXPECT_EQ(results->getCallableSignature(id).paramTypes.at(0), Types::Int64());
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(id));
}

/** An invalid intrinsic signature cannot leave orphaned parameter contracts. */
TEST(AnalysisSession, FailedIntrinsicConstructionDoesNotPublishParameters) {
  auto unprepared = std::make_shared<AnalysisSession>();
  AnalysisContext registration(unprepared);
  auto& registry = unprepared->declarationRegistry;
  DeclarationId id;
  for (const auto& [candidate, construction] : unprepared->declarations) {
    if (construction.intrinsicPrototype &&
        !construction.intrinsicPrototype->isGeneric() &&
        construction.intrinsicPrototype->getArgs().size() >= 2) {
      id = candidate;
      break;
    }
  }
  ASSERT_TRUE(id);
  const auto original =
      registry.getDeclarationRecord<FunctionDeclarationRecord>(id);
  const auto originalState = registry.getDeclarationState(id);
  const auto inputs = unprepared->getCallableSignature(id);
  auto invalidParameters = inputs.paramTypes;
  invalidParameters.back() = {};
  unprepared->setCallableParamTypes(id, invalidParameters);
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      SemanticAnalyzer{unprepared},
      "Missing resolved type during declaration preparation");
  EXPECT_EQ(registry.getDeclarationRecord<FunctionDeclarationRecord>(id).type,
            original.type);
  EXPECT_EQ(registry.getDeclarationState(id), originalState);
  for (const auto candidate : registry.getDeclarationIds()) {
    EXPECT_NE(registry.getDeclarationRecord(candidate).owner, id);
  }

  unprepared->setCallableParamTypes(id, inputs.paramTypes);
  ASSERT_NO_THROW(SemanticAnalyzer{unprepared});
  const auto& prepared =
      registry.getDeclaredRecord<FunctionDeclarationRecord>(id);
  EXPECT_EQ(prepared.parameters.size(), inputs.paramTypes.size());
  size_t parameterCount = 0;
  for (const auto candidate : registry.getDeclarationIds()) {
    if (registry.getDeclarationRecord(candidate).owner == id) {
      ++parameterCount;
      EXPECT_TRUE(
          registry.getDeclaredRecord<ParameterDeclarationRecord>(candidate)
              .type);
    }
  }
  EXPECT_EQ(parameterCount, inputs.paramTypes.size());
  EXPECT_EQ(unprepared->getCallableSignature(id).paramTypes, inputs.paramTypes);
}

/** Artifact naming can finish after a source contract is already prepared. */
TEST_F(TypeAnalysis_SpecializationBodies,
       AddsLinkageWithoutRebuildingContract) {
  prepare(R"(
    /** Returns the supplied value. */
    function identity(value: i32) i32 { return value; }
  )");
  auto& function = static_cast<sun::ast::FunctionAST&>(*tree->getBody()[0]);
  const auto id = results->declarationRegistry.getDeclarationId(function);
  const auto& record =
      dynamic_cast<const sun::semantic_analysis::FunctionDeclarationRecord&>(
          results->declarationRegistry.getDeclarationRecord(id));
  const auto type = record.type;
  ASSERT_TRUE(type);
  EXPECT_TRUE(record.externalSymbol.empty());
  PersistentDeclarationId::assignOriginals(*tree, results->declarationRegistry,
                                           std::string(64, 'f'));
  analyzer.analysisResult().setRecordingEnabled(true);
  analyzer.declarations().prepareFunctionDeclaration(id);
  EXPECT_EQ(record.type, type);
  EXPECT_EQ(record.externalSymbol,
            results->declarationRegistry.getLinkerSymbol(id, "function"));
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(id));
}

/** Registration fixes lexical lookup before any caller requests a signature. */
TEST_F(TypeAnalysis_SpecializationBodies,
       FunctionScopeIsRegisteredBeforeSignatureLookup) {
  parse(R"(
    declare Number = i32;
    /** Uses the alias in its defining scope. */
    function value(argument: Number) Number { return argument; }
  )");
  passes::DeclarationIdentityPass(*results).run(*tree);
  passes::DeclarationNamingPass(results->declarationNames).run(*tree);
  passes::TypeRegistrationPass(context).run(*tree);
  auto& function = static_cast<sun::ast::FunctionAST&>(*tree->getBody()[1]);
  auto* definitionScope = &results->getFileScope(function.getSourceFileId());
  ASSERT_EQ(results
                ->getDeclarationConstruction(
                    results->declarationRegistry.getDeclarationId(
                        function.getProto()))
                .definitionScope,
            definitionScope);
  AnalysisContext::ScopeSwitchGuard restore(context, &context.currentScope());
  context.createAndEnterScope();
  const auto localAlias = results->declarationRegistry.registerDeclaration(
      DeclarationKind::Alias, "Number");
  context.currentScope().registerTypeAliasDeclaration("Number", localAlias);
  results->preparedTypeDeclarations.emplace(localAlias, Types::Int64());
  auto* requestingScope = &context.currentScope();
  auto signature = analyzer.declarations().resolveCallableInputs(function);
  ASSERT_EQ(signature.paramTypes.size(), 1u);
  EXPECT_TRUE(signature.paramTypes.front()->equals(*Types::Int32()));
  EXPECT_TRUE(signature.returnType->equals(*Types::Int32()));
  EXPECT_EQ(&context.currentScope(), requestingScope);
  EXPECT_EQ(results
                ->getDeclarationConstruction(
                    results->declarationRegistry.getDeclarationId(
                        function.getProto()))
                .definitionScope,
            definitionScope);
}

/** Active preparation cannot satisfy another request for the same shape. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsClassShapePreparationReentry) {
  auto& registry = results->declarationRegistry;
  const auto id = registry.registerDeclaration(
      sun::semantic_analysis::DeclarationKind::Class, "Item");
  ASSERT_TRUE(results->beginClassShapePreparation(id));
  EXPECT_THROW(results->beginClassShapePreparation(id), sun::support::SunError);
  EXPECT_EQ(results->getClassShapePreparationState(id),
            ClassShapePreparationState::Preparing);
}

/** Class shape readiness does not imply its method bodies were checked. */
TEST_F(TypeAnalysis_SpecializationBodies,
       AnalysisSessionRetainsClassShapeReadiness) {
  prepare(R"(
    /** Has a valid shape and a deliberately invalid body. */
    class Item { /** Must remain unchecked. */ method value() i32 { return missing; } }
  )",
          true);
  const auto id =
      results->declarationRegistry.getDeclarationId(*tree->getBody().front());
  EXPECT_EQ(results->getClassShapePreparationState(id),
            ClassShapePreparationState::Ready);
  const auto methodCount = context.lookupClass("Item")->getMethods().size();
  EXPECT_NO_THROW(analyzer.declarations().collectDeclarations(*tree));
  EXPECT_EQ(context.lookupClass("Item")->getMethods().size(), methodCount);
}

/** Class construction data stays with the frontend when records are published.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       PublicationExcludesClassConstructionData) {
  parse(R"(
    /** Requires class shape preparation. */
    class Item {}
    /** Needs no class-specific construction data. */
    function value() i32 { return 42; }
  )");
  const auto unit =
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
  const auto classId =
      results->declarationRegistry.getDeclarationId(*tree->getBody()[0]);
  const auto functionId =
      results->declarationRegistry.getDeclarationId(*tree->getBody()[1]);
  const auto& frontend = *results;
  ASSERT_TRUE(frontend.classConstruction.contains(classId));
  EXPECT_EQ(frontend.getClassShapePreparationState(classId),
            ClassShapePreparationState::Ready);
  EXPECT_FALSE(frontend.classConstruction.contains(functionId));
  results->classConstruction.clear();
  EXPECT_TRUE(unit->declarations().getDefinedRecord(classId).getType());
}

/** A failed shape cannot masquerade as prepared or be retried partially. */
TEST_F(TypeAnalysis_SpecializationBodies,
       AnalysisSessionRetainsClassShapeFailure) {
  EXPECT_THROW(prepare(R"(
    /** Its field type prevents shape completion. */
    class Item { var value: Missing; }
  )"),
               sun::support::SunError);
  const auto id =
      results->declarationRegistry.getDeclarationId(*tree->getBody().front());
  EXPECT_EQ(results->getClassShapePreparationState(id),
            ClassShapePreparationState::Failed);
  EXPECT_THROW(analyzer.declarations().collectDeclarations(*tree),
               sun::support::SunError);
}

/** A generic declaration cannot hide a second definition with the same name. */
TEST_F(TypeAnalysis_SpecializationBodies,
       RejectsDuplicateGenericClassAtRegistration) {
  expectPreparationError(R"(
    /** Reserves the nominal name. */
    class Item<T> {}
    /** Attempts to reuse it for another declaration. */
    class Item<U> {}
  )",
                         "Redefinition of class 'Item'");
}

/** Classes and enums share nominal name ownership in their declaring scope. */
TEST_F(TypeAnalysis_SpecializationBodies,
       RejectsConflictingNominalKindsAtRegistration) {
  expectPreparationError(R"(
    /** Reserves the name before shape preparation. */
    class Item {}
    /** Conflicts even though it has a different nominal kind. */
    enum Item { Value }
  )",
                         "Redefinition of enum 'Item'");
}

/** Invalid partial targets fail during partial-class merging, before contracts
 * resolve. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsPartialOfUnknownClass) {
  parse(R"(
    /** Has no primary class anywhere in the program. */
    partial class Missing {}
  )");
  sun::support::TimingSession session(true, false);
  try {
    sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
    FAIL() << "An unknown partial-class target must fail merging";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(
        std::string(error.what()).find("Cannot extend unknown class 'Missing'"),
        std::string::npos);
  }
  bool hasMergeStage = false;
  for (const auto& record : session.records()) {
    hasMergeStage |= record.stage ==
                     &sun::support::timing_stages::SemanticMergePartialClasses;
    EXPECT_NE(record.stage,
              &sun::support::timing_stages::SemanticCollectDeclarations);
  }
  EXPECT_TRUE(hasMergeStage);
}

/** A nested module cannot add methods to a class owned by its parent. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsPartialInNestedModule) {
  expectPreparationError(R"(
      /** Owns the primary definition. */
      public class Item {}
      /** Has a distinct module identity from the root. */
      module extensions {
        /** Must not mutate Item's contract. */
        partial class Item {}
      }
    )",
                         "same module as its primary class");
}

/** Importing a sibling's class name does not grant permission to extend it. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsPartialThroughModuleImport) {
  expectPreparationError(R"(
      /** Owns the primary class. */
      public module model { /** An exported class. */ public class Item {} }
      /** Can use Item but cannot extend it. */
      module extensions {
        using model;
        /** Must be rejected before collecting methods. */
        partial class Item {}
      }
    )",
                         "same module as its primary class");
}

/** Generic declarations obey the same ownership rule before specialization. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsPartialOfOuterGenericClass) {
  expectPreparationError(R"(
      /** Owns the generic primary definition. */
      public class Item<T> {}
      /** Cannot extend the outer template. */
      module extensions { /** An invalid extension. */ partial class Item {} }
    )",
                         "same module as its primary class");
}

/** Partial signatures in the owning module still wait for required constants.
 */
TEST_F(TypeAnalysis_SpecializationBodies, CompletesPendingPartialContract) {
  prepare(R"(
    const count: i64 = 2;
    /** Supplies a method before the primary declaration. */
    partial class Item {
      /** The body must remain unchecked during contract preparation. */
      method values() array<i32, count> { return missing; }
    }
    /** Receives the partial signature in the same module. */
    class Item {}
  )",
          true);
  const auto item = context.lookupClass("Item");
  ASSERT_NE(item, nullptr);
  EXPECT_EQ(item->getMethod("values"), nullptr);
  analyzer.declarations().resolvePendingDeclarations();
  const auto* method = item->getMethod("values");
  ASSERT_TRUE(method);
  const auto& record =
      dynamic_cast<const sun::semantic_analysis::FunctionDeclarationRecord&>(
          results->declarationRegistry.getDeclarationRecord(
              method->declarationId));
  EXPECT_TRUE(record.type);
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(method->declarationId));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
}

/** A global's record has its explicit type before its initializer is checked.
 */
TEST_F(TypeAnalysis_SpecializationBodies, CollectionPopulatesGlobalRecord) {
  prepare("var value: Scalar = missing(); declare Scalar = i32;", true);
  const auto& syntax = *tree->getBody().front();
  const auto id = results->declarationRegistry.getDeclarationId(syntax);
  const auto& record =
      dynamic_cast<const sun::semantic_analysis::VariableDeclarationRecord&>(
          results->declarationRegistry.getDeclarationRecord(id));
  ASSERT_TRUE(record.type);
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedInitializer(id));
  EXPECT_FALSE(context.expressionFacts().get(syntax));
  EXPECT_EQ(record.bundleHash, std::string(64, 'f'));
  EXPECT_TRUE(record.persistentId.has_value());
  const auto& variable =
      static_cast<const sun::ast::VariableCreationAST&>(syntax);
  const auto* binding = context.currentScope().findVariable("value");
  ASSERT_NE(binding, nullptr);
  EXPECT_EQ(binding->type, Types::Int32());
  EXPECT_EQ(results->declarationRegistry.lookupModuleBindings({}, "value"),
            std::vector<DeclarationId>{id});
  EXPECT_FALSE(context.expressionFacts().get(*variable.getValue()));
  EXPECT_THROW(analyzer.declarations().analyzeVariableCreation(
                   const_cast<sun::ast::VariableCreationAST&>(variable)),
               sun::support::SunError);
}

/** Class and interface fields have typed declaration records after collection.
 */
TEST_F(TypeAnalysis_SpecializationBodies, CollectionPopulatesNominalRecords) {
  prepare(R"(
    /** Requires a field without requiring a method body. */
    interface Named { var value: i32; }
    /** Inherits that field into its own declaration record. */
    class Item implements Named {}
  )",
          true);
  const auto& registry = results->declarationRegistry;
  const auto interfaceId = context.lookupInterface("Named")->getDeclarationId();
  const auto classId = context.lookupClass("Item")->getDeclarationId();
  const auto& interface =
      dynamic_cast<const sun::semantic_analysis::InterfaceDeclarationRecord&>(
          registry.getDeclarationRecord(interfaceId));
  const auto& item =
      dynamic_cast<const sun::semantic_analysis::ClassDeclarationRecord&>(
          registry.getDeclarationRecord(classId));
  ASSERT_TRUE(interface.type);
  ASSERT_TRUE(item.type);
  ASSERT_EQ(interface.fields.size(), 1u);
  ASSERT_EQ(item.fields.size(), 1u);
  EXPECT_TRUE(
      registry.getDeclarationRecord(interface.fields.front()).getType());
  EXPECT_TRUE(registry.getDeclarationRecord(item.fields.front()).getType());
}

/** Inherited generic defaults classify the class before body analysis. */
TEST_F(TypeAnalysis_SpecializationBodies,
       CollectsInheritedGenericMethodClassification) {
  prepare(R"(
    /** Supplies a generic default whose body must remain unchecked. */
    interface Base {
      /** Return a value only after specializing the method. */
      method identity<T>(value: T) T { return missing; }
    }
    /** Retains the inherited default. */
    interface Child extends Base {}
    /** Receives the default while completing its contract. */
    class Item implements Child {}
  )", true);
  const auto item = context.lookupClass("Item");
  ASSERT_TRUE(item);
  auto& registry = results->declarationRegistry;
  EXPECT_TRUE(registry.isNominalTemplate(item->getDeclarationId(),
                                        DeclarationKind::Class));
}

/** Interface defaults have ready signatures without checking their bodies. */
TEST_F(TypeAnalysis_SpecializationBodies, CollectsDefaultMethodContract) {
  prepare(R"(
    /** Supplies a default whose invalid body must remain unchecked. */
    interface Answer { method value() i32 { return missing; } }
    /** Inherits the callable signature during declaration collection. */
    class Item implements Answer {}
  )",
          true);
  const auto item = context.lookupClass("Item");
  ASSERT_NE(item, nullptr);
  const auto* method = item->getMethod("value");
  ASSERT_TRUE(method);
  EXPECT_TRUE(method->defaultImplementation);
  EXPECT_TRUE(results->getDeclarationParameterScope(method->declarationId)
                  ->findLifetime("this"));
  const auto& registry = results->declarationRegistry;
  const auto& contract =
      dynamic_cast<const sun::semantic_analysis::ClassDeclarationRecord&>(
          registry.getDeclarationRecord(item->getDeclarationId()));
  ASSERT_EQ(contract.interfaceMethods.size(), 1u);
  EXPECT_EQ(contract.interfaceMethods.front().second, method->declarationId);
  const auto& callable =
      dynamic_cast<const sun::semantic_analysis::FunctionDeclarationRecord&>(
          registry.getDeclarationRecord(method->declarationId));
  EXPECT_TRUE(callable.type);
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(method->declarationId));
  EXPECT_FALSE(context.expressionFacts().get(
      *results->getDeclarationConstruction(method->declarationId).syntax));
}

/** Covariant returns use a later class's declared interface claims. */
TEST_F(TypeAnalysis_SpecializationBodies, CollectsForwardCovariantContract) {
  prepare(R"(
    /** Describes the value returned by the factory interface. */
    interface Value { method value() i32; }
    /** Allows an implementation to return its concrete value type. */
    interface Factory { method make() Value; }
    /** Resolves conformance before Item's class shape is visited. */
    class Maker implements Factory {
      method make() Item { return missing; }
    }
    /** Supplies the return type's conformance through its own signature. */
    class Item implements Value { method value() i32 { return missing; } }
  )",
          true);
  const auto maker = context.lookupClass("Maker");
  ASSERT_NE(maker, nullptr);
  const auto& record =
      dynamic_cast<const sun::semantic_analysis::ClassDeclarationRecord&>(
          results->declarationRegistry.getDeclarationRecord(
              maker->getDeclarationId()));
  EXPECT_EQ(record.interfaceMethods.size(), 1u);
}

/** A pending class receives its default contract as its constants resolve. */
TEST_F(TypeAnalysis_SpecializationBodies,
       CompletesPendingDefaultMethodContract) {
  prepare(R"(
    /** Its default signature depends on a named dimension. */
    interface Values { method values() array<i32, count> { return missing; } }
    /** Waits for the interface before inheriting the default. */
    class Item implements Values {}
    const count: i64 = 2;
  )",
          true);
  const auto item = context.lookupClass("Item");
  ASSERT_NE(item, nullptr);
  EXPECT_EQ(item->getMethod("values"), nullptr);
  analyzer.declarations().resolvePendingDeclarations();
  const auto* method = item->getMethod("values");
  ASSERT_TRUE(method);
  const auto& record =
      dynamic_cast<const sun::semantic_analysis::FunctionDeclarationRecord&>(
          results->declarationRegistry.getDeclarationRecord(
              method->declarationId));
  EXPECT_TRUE(record.type);
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(method->declarationId));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
}

/** Resolving a pending declaration fills the record registered during
 * collection. */
TEST_F(TypeAnalysis_SpecializationBodies,
       PendingCompletionPopulatesFunctionRecord) {
  prepare(R"(
    /** Its signature needs a constant, but its invalid body must stay unchecked. */
    function values() array<i32, count> { return missing; }
    const count: i64 = 2;
  )",
          true);
  const auto& syntax = *tree->getBody().front();
  const auto id = results->declarationRegistry.getDeclarationId(syntax);
  EXPECT_FALSE(results->declarationRegistry.getDeclarationRecord(id).getType());
  ASSERT_EQ(analyzer.declarations().pendingDeclarationCount(), 1u);
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(id),
            DeclarationState::Pending);
  try {
    results->finishDeclarationPreparation();
    FAIL() << "Preparation must reject unresolved prerequisites";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(
        std::string(error.what()).find("Cannot finish declaration preparation"),
        std::string::npos);
  }
  EXPECT_FALSE(results->rootScope->areLookupBindingsFrozen());
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(id));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 1u);
  analyzer.declarations().resolvePendingDeclarations();
  const auto& record =
      dynamic_cast<const sun::semantic_analysis::FunctionDeclarationRecord&>(
          results->declarationRegistry.getDeclarationRecord(id));
  ASSERT_TRUE(record.type);
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(id));
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(id),
            DeclarationState::Declared);
  EXPECT_FALSE(context.expressionFacts().get(syntax));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
  EXPECT_NO_THROW(results->finishDeclarationPreparation());
  EXPECT_TRUE(results->rootScope->areLookupBindingsFrozen());
}

/** Collection resolves an unused interface without checking its default body.
 */
TEST_F(TypeAnalysis_SpecializationBodies, CollectsUnusedInterfaceShape) {
  prepare(R"(
    /** Supplies a contract that no other declaration references. */
    interface Unused {
      var value: i32;
      /** Intentionally invalid until the body phase. */
      method read() i32 { return missing; }
    }
  )");
  const auto interface = context.lookupInterface("Unused");
  ASSERT_NE(interface, nullptr);
  ASSERT_NE(interface->getField("value"), nullptr);
  EXPECT_EQ(interface->getField("value")->type, Types::Int32());
  ASSERT_EQ(interface->getMethods().size(), 1u);
  EXPECT_EQ(interface->getMethods().front().returnType, Types::Int32());
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
}

/** Collection defers both an interface and the class inheriting its layout. */
TEST_F(TypeAnalysis_SpecializationBodies, DefersInterfaceConstantDependencies) {
  prepare(R"(
    /** Inherits a contract whose dimension is not available during collection. */
    class Buffer implements Sized {}
    /** Requires a compile-time dimension. */
    interface Sized { var values: array<i32, count>; }
    const count: i64 = size();
    /** Must remain unchecked during collection. */
    function size() i64 { return missing; }
  )");
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 2u);
  EXPECT_TRUE(context.lookupInterface("Sized")->getFields().empty());
  EXPECT_TRUE(context.lookupClass("Buffer")->getFields().empty());
}

/** Constant evaluation finishes inherited interface shapes and their classes.
 */
TEST_F(TypeAnalysis_SpecializationBodies, CompletesPendingInheritedInterface) {
  parse(R"(
    /** Supplies the array dimension through constant evaluation. */
    function size() i64 { return 2; }
    /** Declared first to exercise forward interface dependencies. */
    class Buffer implements Child {}
    /** Inherits a pending parent's field. */
    interface Child extends Parent {}
    /** Declares a field whose type needs a function body. */
    interface Parent { var values: array<i32, count>; }
    const count: i64 = size();
  )");
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
  const auto child = context.lookupInterface("Child");
  ASSERT_NE(child->getField("values"), nullptr);
  const auto array = std::dynamic_pointer_cast<sun::types::ArrayType>(
      child->getField("values")->type);
  ASSERT_NE(array, nullptr);
  ASSERT_EQ(array->getDimensions().size(), 1u);
  EXPECT_EQ(array->getDimensions().front(), 2u);
  ASSERT_NE(context.lookupClass("Buffer")->getField("values"), nullptr);
  const auto& function =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody().front());
  EXPECT_TRUE(analyzer.hasPrerequisiteBody(function));
}

/** Generic implementing classes retain their interface's constant dependency.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       CompletesPendingGenericInterfaceUser) {
  parse(R"(
    /** Supplies a value needed by a generic class's interface contract. */
    function size() i64 { return 2; }
    declare IntBuffer = Buffer<i32>;
    /** Inherits its array field from a pending interface. */
    class Buffer<T> implements Sized { var item: T; }
    /** Requires a dimension computed from a source function. */
    interface Sized { var values: array<i32, count>; }
    const count: i64 = size();
  )");
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
  const auto buffer = std::dynamic_pointer_cast<sun::types::ClassType>(
      context.findTypeAlias("IntBuffer"));
  ASSERT_NE(buffer, nullptr);
  const auto interface = context.lookupInterface("Sized");
  ASSERT_NE(interface, nullptr);
  EXPECT_TRUE(buffer->implementsInterface(*interface));
  ASSERT_NE(interface->getField("values"), nullptr);
  const auto array = std::dynamic_pointer_cast<sun::types::ArrayType>(
      interface->getField("values")->type);
  ASSERT_NE(array, nullptr);
  ASSERT_EQ(array->getDimensions().size(), 1u);
  EXPECT_EQ(array->getDimensions().front(), 2u);
}

/** Forward alias chains are resolved before function signatures or bodies. */
TEST_F(TypeAnalysis_SpecializationBodies, PreparesForwardAliasDependencies) {
  prepare(R"(
    /** Uses an alias declared later in this module. */
    function accept(value: First) i32 { return missing; }
    declare First = Second;
    declare Second = i32;
  )");
  EXPECT_EQ(context.findTypeAlias("First"), Types::Int32());
  const auto function =
      context.lookupFunction("accept", {{Types::Int32(), {}}});
  ASSERT_TRUE(function.has_value());
  EXPECT_EQ(context.readCallable(*function).returnType, Types::Int32());
}

/** A pending inner alias shadows an already resolved outer alias. */
TEST_F(TypeAnalysis_SpecializationBodies, ResolvesAliasInDefinitionScope) {
  prepare(R"(
    declare Scalar = i64;
    module nested {
      /** Requires the inner alias before that alias is visited in source order. */
      function accept(value: First) i32 { return missing; }
      declare First = Scalar;
      declare Scalar = Later;
      declare Later = i32;
    }
  )");
  EXPECT_EQ(context.findTypeAlias("Scalar"), Types::Int64());
  auto* scope = context.lookupModuleScope("nested");
  ASSERT_NE(scope, nullptr);
  AnalysisContext::ScopeSwitchGuard definitionScope(context, scope);
  EXPECT_EQ(context.findTypeAlias("Scalar"), Types::Int32());
  EXPECT_EQ(context.findTypeAlias("First"), Types::Int32());
  EXPECT_TRUE(context.lookupFunction("accept", {{Types::Int32(), {}}}));
}

/** Nominal views follow registry names across independent module fragments. */
TEST_F(TypeAnalysis_SpecializationBodies, NominalViewsUseRegistryBindings) {
  prepare(R"(
    /** Supplies concrete and generic nominal declarations. */
    module app {
      /** Concrete class contract. */
      public class Item {}
      /** Generic class contract. */
      public class Box<T> {}
      /** Concrete interface contract. */
      public interface View {}
      /** Generic interface contract. */
      public interface Reader<T> {}
      /** Concrete enum contract. */
      public enum Color { Red }
      /** Generic enum contract. */
      public enum Choice<T> { None }
    }
  )",
          true);
  auto* scope = context.lookupModuleScope("app");
  ASSERT_NE(scope, nullptr);
  const auto module = scope->getEnclosingModuleId();
  auto& registry = results->declarationRegistry;
  ModuleScope fragment(registry, *results->types, module, 99);
  for (const auto* name :
       {"Item", "Box", "View", "Reader", "Color", "Choice"}) {
    SCOPED_TRACE(name);
    const auto declarations = registry.lookupModuleBindings(module, name);
    ASSERT_EQ(declarations.size(), 1u);
    const std::string alias = std::string("Selected") + name;
    registry.registerModuleBinding(module, alias, declarations.front());
    EXPECT_TRUE(fragment.hasSymbol(alias));
  }
  // Constructing template identity views must not turn them into concrete
  // candidates when resolving a source name.
  const auto box = fragment.findGenericClass("SelectedBox");
  const auto choice = fragment.findGenericEnum("SelectedChoice");
  ASSERT_TRUE(box);
  ASSERT_TRUE(choice);
  results->types->getClass(box);
  results->types->getEnum(choice);
  EXPECT_EQ(fragment.findClass("SelectedBox"), nullptr);
  EXPECT_EQ(fragment.findEnum("SelectedChoice"), nullptr);
  EXPECT_EQ(context.findSymbolInModule("app", "SelectedBox").kind,
            SymbolKind::GenericClass);
  EXPECT_EQ(fragment.findClass("SelectedItem"), scope->findClass("Item"));
  EXPECT_EQ(fragment.findGenericClass("SelectedBox"),
            scope->findGenericClass("Box"));
  EXPECT_EQ(fragment.findInterface("SelectedView"),
            scope->findInterface("View"));
  EXPECT_EQ(fragment.findGenericInterface("SelectedReader"),
            scope->findGenericInterface("Reader"));
  EXPECT_EQ(fragment.findEnum("SelectedColor"), scope->findEnum("Color"));
  EXPECT_EQ(fragment.findGenericEnum("SelectedChoice"),
            scope->findGenericEnum("Choice"));
  EXPECT_EQ(context.findSymbolInModule("app", "SelectedItem").classType,
            scope->findClass("Item"));
}

/** Concrete overloads share registry bindings across retained fragments. */
TEST_F(TypeAnalysis_SpecializationBodies,
       ModuleFragmentsShareConcreteOverloads) {
  prepare(R"(
    /** Owns two overloads with the same source name. */
    module app {
      /** Accepts a narrow argument. */
      function read(value: i32) i32 { return value; }
      /** Accepts a wide argument. */
      function read(value: i64) i64 { return value; }
    }
  )",
          true);
  auto* scope = context.lookupModuleScope("app");
  ASSERT_NE(scope, nullptr);
  const auto module = static_cast<ModuleScope*>(scope)->declarationId;
  const auto overloads = scope->findFunctions("read");
  ASSERT_EQ(overloads.size(), 2u);
  EXPECT_EQ(results->declarationRegistry.lookupModuleBindings(module, "read"),
            overloads);
  ModuleScope fragment(results->declarationRegistry, *results->types, module,
                       99);
  EXPECT_EQ(fragment.findFunctions("read"), overloads);
  EXPECT_EQ(fragment.findFunction(context, {"read", {Types::Int32()}}),
            overloads[0]);
  EXPECT_EQ(fragment.findFunction(context, {"read", {Types::Int64()}}),
            overloads[1]);
  fragment.declareFunction(context, "read", overloads[0]);
  EXPECT_EQ(scope->findFunctions("read"), overloads);
  EXPECT_TRUE(context.currentScope().findFunctions("read").empty());
}

/** A definition replaces its promise without reordering sibling overloads. */
TEST_F(TypeAnalysis_SpecializationBodies,
       ConcreteBindingReplacesForwardInPlace) {
  prepare(R"(
    /** Promises the narrow implementation. */
    declare function read(value: i32) i32;
    /** Supplies a distinct overload between the promise and definition. */
    function read(value: i64) i64 { return value; }
    /** Fulfills the narrow promise. */
    function read(value: i32) i32 { return value; }
  )",
          true);
  auto& registry = results->declarationRegistry;
  const auto promise = registry.getDeclarationId(*tree->getBody()[0]);
  const auto wide = registry.getDeclarationId(*tree->getBody()[1]);
  const auto definition = registry.getDeclarationId(*tree->getBody()[2]);
  EXPECT_EQ(registry.lookupModuleBindings({}, "read"),
            (std::vector<DeclarationId>{definition, wide}));
  context.currentScope().declareFunction(context, "read", promise);
  EXPECT_EQ(context.currentScope().findFunctions("read"),
            (std::vector<DeclarationId>{definition, wide}));
}

/** Publication retains source bindings without exposing generated instances. */
TEST_F(TypeAnalysis_SpecializationBodies, PublishesModuleBindings) {
  parse(R"(
    var root: i32 = 3;
    /** Owns a global, a template, and the code requesting its concrete body. */
    module app {
      var stored: i32 = 7;
      /** Returns the concrete argument. */
      function identity<T>(value: T) T { return value; }
      /** Requests a specialization without exposing a new source name. */
      function run() i32 { return identity<i32>(7); }
    }
  )");
  const auto program =
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
  const auto* root = context.lookupVariable("root");
  ASSERT_NE(root, nullptr);
  EXPECT_EQ(program->declarations().lookupModuleBindings({}, "root"),
            std::vector<DeclarationId>{root->declarationId});
  auto* scope = context.lookupModuleScope("app");
  ASSERT_NE(scope, nullptr);
  const auto module = static_cast<ModuleScope*>(scope)->declarationId;
  const auto* value = scope->findVariable("stored");
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(program->declarations().lookupModuleBindings(module, "stored"),
            std::vector<DeclarationId>{value->declarationId});
  const auto generic = scope->findGenericFunction("identity");
  ASSERT_TRUE(generic);
  EXPECT_EQ(program->declarations().lookupModuleBindings(module, "identity"),
            std::vector<DeclarationId>{generic});
  const auto concrete = scope->findFunctions("run");
  ASSERT_EQ(concrete.size(), 1u);
  EXPECT_EQ(program->declarations().lookupModuleBindings(module, "run"),
            concrete);
  EXPECT_TRUE(scope->findFunctions("identity").empty());
  EXPECT_EQ(
      results->declarationRegistry.lookupModuleBindings(module, "identity"),
      std::vector<DeclarationId>{generic});
}

/** Local alias shadowing leaves the module's source-name binding unchanged. */
TEST_F(TypeAnalysis_SpecializationBodies,
       LocalAliasesDoNotReplaceModuleBindings) {
  parse(R"(
    /** Shares one module alias while keeping function aliases lexical. */
    module app {
      declare Number = i32;
      /** A local alias has its own declaration and prepared target. */
      function run() i32 {
        declare Number = i64;
        var value: Number = 1;
        return 0;
      }
    }
  )");
  const auto program =
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
  auto* scope = context.lookupModuleScope("app");
  ASSERT_NE(scope, nullptr);
  const auto module = static_cast<ModuleScope*>(scope)->declarationId;
  const auto aliases =
      results->declarationRegistry.lookupModuleBindings(module, "Number");
  ASSERT_EQ(aliases.size(), 1u);
  EXPECT_EQ(results->preparedTypeDeclarations.at(aliases.front()),
            Types::Int32());
  DeclarationId local;
  for (const auto& [id, type] : results->preparedTypeDeclarations) {
    if (id != aliases.front()) {
      ASSERT_FALSE(local);
      local = id;
      EXPECT_EQ(type, Types::Int64());
    }
  }
  ASSERT_TRUE(local);
  EXPECT_NE(results->declarationRegistry.getDeclarationRecord(local).owner,
            module);
  EXPECT_EQ(program->declarations().lookupModuleBindings(module, "Number"),
            aliases);
}

/** Reserving aliases must still reject distinct declarations of one name. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsDuplicatePreparedAlias) {
  try {
    prepare(R"(
      declare Scalar = i32;
      declare Scalar = i32;
    )");
    FAIL() << "Expected a duplicate alias diagnostic";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what()).find("already defined in this scope"),
              std::string::npos);
  }
}

/** Alias-only specializations prepare their shape while leaving bodies queued.
 */
TEST_F(TypeAnalysis_SpecializationBodies, AliasSpecializationDefersBodies) {
  prepare(R"(
    declare Concrete = Box<i32>;
    /** Has a method that must not run while preparing the alias. */
    class Box<T> {
      var value: T;
      /** Fails only when its specialization body is drained. */
      method invalid() i32 { return missing; }
    }
  )");
  ASSERT_NE(context.findTypeAlias("Concrete"), nullptr);
  EXPECT_TRUE(analyzer.generics().hasQueuedSpecializations());
  EXPECT_THROW(analyzer.generics().analyzeQueuedSpecializations(analyzer),
               sun::support::SunError);
}

/** Alias resolution reports the actual dependency chain and restores scope. */
TEST_F(TypeAnalysis_SpecializationBodies, ReportsAliasDependencyCycle) {
  auto* scope = &context.currentScope();
  try {
    prepare(R"(
      module nested {
        declare First = Second;
        declare Second = First;
      }
    )");
    FAIL() << "Expected an alias dependency cycle";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what()).find("First -> Second -> First"),
              std::string::npos);
  }
  EXPECT_EQ(&context.currentScope(), scope);
  EXPECT_FALSE(context.isCollectingDeclarations());
}

/** Early type bindings cannot hide an initializer's dependency cycle. */
TEST_F(TypeAnalysis_SpecializationBodies,
       PreparedGlobalsRetainCycleDiagnostic) {
  parse(R"(
    var first: i32 = second;
    var second: i32 = first;
  )");
  try {
    sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
    FAIL() << "Expected a global initializer cycle";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what()).find("first -> second -> first"),
              std::string::npos);
  }
}

/** Pending array types request the body needed to evaluate their dimensions. */
TEST_F(TypeAnalysis_SpecializationBodies, CompletesBodyDependentGlobal) {
  parse(R"(
    /** Supplies a constant whose evaluation needs this checked body. */
    function size() i64 { return 2; }
    const count: i64 = size();
    declare Pair = array<i32, count>;
    var values: Pair = [3, 4];
  )");
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
  const auto& function =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody().front());
  EXPECT_TRUE(analyzer.hasPrerequisiteBody(function));
}

/** Inferred global types complete after immediately available signatures. */
TEST_F(TypeAnalysis_SpecializationBodies, CompletesInferredGlobal) {
  parse("var value = 7;");
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
}

/** Mutable globals also receive computed initial values during preparation. */
TEST_F(TypeAnalysis_SpecializationBodies,
       PreparationEvaluatesMutableGlobalInitializer) {
  parse(R"(
    /** Supplies a computable initial value. */
    function value() i32 { return 7; }
    var result: i32 = value();
  )");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  const auto& function =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody().front());
  EXPECT_TRUE(analyzer.hasPrerequisiteBody(function));
  const auto* decision = prepared->getGlobalInitializer(*tree->getBody()[1]);
  ASSERT_NE(decision, nullptr);
  ASSERT_EQ(decision->kind, constants::GlobalInitKind::Image);
  ASSERT_TRUE(decision->value);
  EXPECT_EQ(decision->value->getInteger().getSExtValue(), 7);
  EXPECT_FALSE(decision->isConst);
}

/** Constant evaluation discovers recursive helpers without checking unrelated
 * bodies early. */
TEST_F(TypeAnalysis_SpecializationBodies, PrerequisiteCallsDiscoverBodies) {
  sun::support::TimingSession session(true, false);
  parse(R"(
    const count: i64 = size();
    declare Values = array<i32, count>;
    /** A later definition is available through its collected signature. */
    function size() i64 { return factorial(3); }
    /** Recursive evaluation uses the same checked body on every call. */
    function factorial(n: i64) i64 {
      if (n <= 1) { return 1; }
      return n * factorial(n - 1);
    }
    /** This body belongs to ordinary traversal. */
    function ordinary() i64 { return 8; }
  )");
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
  EXPECT_TRUE(analyzer.hasPrerequisiteBody(
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody()[2])));
  EXPECT_TRUE(analyzer.hasPrerequisiteBody(
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody()[3])));
  EXPECT_FALSE(analyzer.hasPrerequisiteBody(
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody()[4])));
  size_t checkedBodies = 0;
  for (const auto& record : session.records()) {
    checkedBodies +=
        record.stage ==
        &sun::support::timing_stages::SemanticAnalyzePrerequisiteBodies;
  }
  EXPECT_EQ(checkedBodies, 2u);
}

/** A prerequisite body can require a second, independent pending declaration.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       PrerequisiteBodyResolvesAnotherPendingAlias) {
  parse(R"(
    const count: i64 = size();
    declare Values = array<i32, count>;
    const other: i64 = small();
    declare Pair = array<i32, other>;
    /** Needs Pair before its own body can be checked. */
    function size() i64 { var pair: Pair = [3, 4]; return 2; }
    /** Supplies Pair's required dimension. */
    function small() i64 { return 2; }
  )");
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
}

/** A layout needed by its own evaluator body is a dependency cycle. */
TEST_F(TypeAnalysis_SpecializationBodies, ReportsPrerequisiteLayoutCycle) {
  parse(R"(
    const count: i64 = size();
    declare Values = array<i32, count>;
    /** Cannot check this body until Values has its layout. */
    function size() i64 { var values: Values = [1, 2]; return 2; }
  )");
  try {
    sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
    FAIL() << "Expected a prerequisite dependency cycle";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what()).find("dependency cycle"),
              std::string::npos);
  }
  EXPECT_EQ(analyzer.phase(), SemanticAnalysisPhase::OutsideProgramAnalysis);
}

/** Constant evaluation detects a class dependency cycle before shaping it. */
TEST_F(TypeAnalysis_SpecializationBodies,
       ReportsClassConstantCycleBeforeShapePreparation) {
  parse(R"(
    const count: i64 = size();
    /** Its shape requires evaluating size. */
    class Box { var data: array<i32, count>; }
    /** Checking this body requires Box's unfinished shape. */
    function size() i64 { var box: Box = Box(); return 2; }
  )");
  try {
    sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
    FAIL() << "Expected a class constant dependency cycle";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what()).find("dependency cycle"),
              std::string::npos);
  }
  const auto& registry = results->declarationRegistry;
  const auto id = registry.getDeclarationId(*tree->getBody()[1]);
  EXPECT_EQ(results->getClassShapePreparationState(id),
            ClassShapePreparationState::Unprepared);
}

/** A generic shape retains the template's definition-site constant dependency.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       GenericShapeWaitsForRequiredConstant) {
  parse(R"(
    declare Values = Box<i32>;
    const count: i64 = size();
    /** Its field shape depends on a non-generic constant. */
    class Box<T> { var data: array<T, count>; }
    /** Supplies the template's field dimension. */
    function size() i64 { return 2; }
  )");
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
  EXPECT_TRUE(analyzer.hasPrerequisiteBody(
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody()[3])));
}

/** Describes a declaration whose parameter must hide an outer class. */
struct ParameterShadowingCase {
  const char* name;
  const char* source;
};

/** Checks the same dependency rule for each kind of generic declaration. */
class TypeAnalysis_ParameterShadowing
    : public TypeAnalysis_SpecializationBodies,
      public ::testing::WithParamInterface<ParameterShadowingCase> {};

/** A parameter must not inherit constant dependencies from an outer namesake.
 */
TEST_P(TypeAnalysis_ParameterShadowing, DoesNotInheritOuterConstantDependency) {
  prepare(GetParam().source, true);
  const auto functionId =
      results->declarationRegistry.getDeclarationId(*tree->getBody()[2]);
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(functionId),
            DeclarationState::Declared);
}

INSTANTIATE_TEST_SUITE_P(
    GenericDeclarations, TypeAnalysis_ParameterShadowing,
    ::testing::Values(ParameterShadowingCase{"ClassField", R"(
    /** Its layout is unrelated to Box's type parameter. */
    class T { var values: array<i32, count>; }
    /** Uses its own parameter rather than the outer class. */
    class Box<T> { var value: T; }
    /** Collection prepares this signature without entering its body. */
    function consume(value: Box<i32>) i32 { return missing; }
    const count: i64 = 2;
  )"},
                      ParameterShadowingCase{"EnumPayload", R"(
    /** Its dimension is unrelated to the enum payload. */
    class T { var values: array<i32, count>; }
    /** Carries the supplied type rather than the outer class. */
    enum Packet<T> { Data(T) }
    /** Needs only the concrete integer payload contract. */
    function consume(value: Packet<i32>) i32 { return missing; }
    const count: i64 = 2;
  )"},
                      ParameterShadowingCase{"InterfaceMethod", R"(
    /** Its dimension is unrelated to the interface's parameter. */
    class T { var values: array<i32, count>; }
    /** Describes a method using the supplied type. */
    interface Source<T> {
      /** Returns the supplied type. */
      method read() T;
    }
    /** Needs only the concrete integer method signature. */
    function consume(value: Source<i32>) i32 { return missing; }
    const count: i64 = 2;
  )"}),
    /** Give each declaration kind a separately reported test name. */
    [](const ::testing::TestParamInfo<ParameterShadowingCase>& info) {
      return info.param.name;
    });

/** Method parameter scopes inherit class parameters and bind their own names.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       GenericMethodParametersHideOuterConstantDependencies) {
  prepare(R"(
    /** Its dimension is unrelated to Box's class parameter. */
    class T { var values: array<i32, count>; }
    /** Its dimension is unrelated to Box's method parameter. */
    class U { var values: array<i32, count>; }
    /** Its method uses both levels of parameter bindings. */
    class Box<T> {
      /** Collection must not enter this generic body. */
      method convert<U>(value: U) T { return missing; }
    }
    /** Needs Box's contract without either outer class's layout. */
    function consume(value: Box<i32>) i32 { return missing; }
    const count: i64 = 2;
  )",
          true);
  const auto functionId =
      results->declarationRegistry.getDeclarationId(*tree->getBody()[3]);
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(functionId),
            DeclarationState::Declared);
}

/** Template parameters do not hide names inside separately defined types. */
TEST_F(TypeAnalysis_SpecializationBodies,
       GenericDependencyUsesReferencedDefinitionParameters) {
  prepare(R"(
    /** Its dimension is needed through Holder, outside Box's parameter scope. */
    class T { var values: array<i32, count>; }
    /** Refers to the outer T in its own definition scope. */
    class Holder { var value: T; }
    /** Its parameter must not hide Holder's dependency. */
    class Box<T> { var value: Holder; }
    /** Waits for Holder's required dimension. */
    function consume(value: Box<i32>) i32 { return missing; }
    const count: i64 = 2;
  )",
          true);
  const auto functionId =
      results->declarationRegistry.getDeclarationId(*tree->getBody()[3]);
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(functionId),
            DeclarationState::Pending);
  ASSERT_NO_THROW(analyzer.declarations().resolvePendingDeclarations());
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(functionId),
            DeclarationState::Declared);
}

/** A concrete class's pending fields also defer signatures using that class. */
TEST_F(TypeAnalysis_SpecializationBodies,
       DefersSignatureUsingPendingConcreteClass) {
  prepare(R"(
    /** Its layout requires a compile-time value. */
    class Buffer { var values: array<i32, count>; }
    /** Collection must not enter this body. */
    function consume(value: Buffer) i32 { return missing; }
    const count: i64 = 2;
  )",
          true);
  const auto functionId =
      results->declarationRegistry.getDeclarationId(*tree->getBody()[1]);
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(functionId),
            DeclarationState::Pending);
  ASSERT_NO_THROW(analyzer.declarations().resolvePendingDeclarations());
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(functionId),
            DeclarationState::Declared);
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
}

/** An enum parameter waits for its payload's layout before becoming ready. */
TEST_F(TypeAnalysis_SpecializationBodies,
       DefersSignatureUsingPendingConcreteEnum) {
  prepare(R"(
    /** Collection must not enter this body. */
    function consume(value: Packet) i32 { return missing; }
    /** Its payload depends on Buffer's layout. */
    enum Packet { Data(Buffer) }
    /** Its layout requires a compile-time value. */
    class Buffer { var values: array<i32, count>; }
    const count: i64 = 2;
  )",
          true);
  const auto& function = *tree->getBody()[0];
  const auto functionId =
      results->declarationRegistry.getDeclarationId(function);
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(functionId),
            DeclarationState::Pending);
  ASSERT_NO_THROW(analyzer.declarations().resolvePendingDeclarations());
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(functionId),
            DeclarationState::Declared);
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
}

/** Payload dimensions use the enum's scope even when referenced elsewhere. */
TEST_F(TypeAnalysis_SpecializationBodies,
       ConcreteEnumDependencyRetainsDefinitionScope) {
  prepare(R"(
    /** Uses a different local dimension from the enum's module. */
    module requester {
      /** Its parameter uses the enum's private dimension. */
      function consume(value: data.Packet) i32 { return missing; }
      const count: i64 = 9;
    }
    /** Owns the payload dimension. */
    public module data {
      /** Carries an address whose pointee has a fixed dimension. */
      public enum Packet { Data(raw_ptr<array<i32, count>>) }
      const count: i64 = 2;
    }
  )",
          true);
  ASSERT_NO_THROW(analyzer.declarations().resolvePendingDeclarations());
  const auto enumeration = context.lookupEnum("data.Packet");
  ASSERT_NE(enumeration, nullptr);
  const auto* variant = enumeration->getVariant("Data");
  ASSERT_NE(variant, nullptr);
  ASSERT_EQ(variant->payloadTypes.size(), 1u);
  const auto pointer = std::dynamic_pointer_cast<sun::types::RawPointerType>(
      variant->payloadTypes.front());
  ASSERT_NE(pointer, nullptr);
  const auto array = std::dynamic_pointer_cast<sun::types::ArrayType>(
      pointer->getPointeeType());
  ASSERT_NE(array, nullptr);
  EXPECT_EQ(array->getDimensions(), std::vector<size_t>{2});
}

/** A required callee can itself have a signature waiting for a constant. */
TEST_F(TypeAnalysis_SpecializationBodies,
       PrerequisiteResolvesPendingCalleeSignature) {
  parse(R"(
    const count: i64 = size();
    declare Values = array<i32, count>;
    const other: i64 = two();
    /** Requires the pending return type of values. */
    function size() i64 { var result = values(); return result[0]; }
    /** Its signature must complete before size's body can be checked. */
    function values() array<i64, other> { return [2, 3]; }
    /** Supplies the independent return-type dimension. */
    function two() i64 { return 2; }
  )");
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
}

/** Prerequisite functions resolve names in their own module, not the requester.
 */
TEST_F(TypeAnalysis_SpecializationBodies, PrerequisiteRetainsDefinitionScope) {
  parse(R"(
    module sizes {
      public const count: i64 = compute();
      /** Uses the helper in this module. */
      function compute() i64 { return helper(); }
      /** Supplies the required dimension. */
      function helper() i64 { return 2; }
    }
    module requester {
      /** Must not supply the dimension of sizes.count. */
      function helper() i64 { return 9; }
      declare Pair = array<i32, sizes.count>;
      var values: Pair = [1, 2];
    }
  )");
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
}

/** Failed prerequisite bodies preserve their diagnostic and restore scope. */
TEST_F(TypeAnalysis_SpecializationBodies,
       FailedPrerequisitePreservesDiagnostic) {
  parse(R"(
    const count: i64 = size();
    declare Values = array<i32, count>;
    /** Reports an ordinary source error during prerequisite analysis. */
    function size() i64 { return missing; }
  )");
  auto* scope = &context.currentScope();
  try {
    sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
    FAIL() << "Expected an invalid prerequisite body";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what()).find("Unknown variable: 'missing'"),
              std::string::npos);
  }
  EXPECT_EQ(&context.currentScope(), scope);
  EXPECT_EQ(analyzer.phase(), SemanticAnalysisPhase::OutsideProgramAnalysis);
}

/** Methods retain distinct class scopes when their owner has several instances.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       GenericMethodsRetainTheirClassInstanceScope) {
  prepare(R"(
    /** Supplies a class parameter used in a generic method's body. */
    class Box<T> {
      /** Returns a value with the enclosing class's type. */
      method value<U>(argument: U) T { var result: T = 0; return result; }
    }
  )");
  auto& generics = analyzer.generics();
  auto first =
      generics.instantiateGenericClass(analyzer, "Box", {Types::Int32()});
  auto second =
      generics.instantiateGenericClass(analyzer, "Box", {Types::Int64()});
  auto* firstTemplate =
      generics.findGenericMethodAST(analyzer, first.get(), "value");
  auto* secondTemplate =
      generics.findGenericMethodAST(analyzer, second.get(), "value");
  ASSERT_NE(firstTemplate, nullptr);
  ASSERT_NE(secondTemplate, nullptr);
  auto* firstParameters =
      results->getDeclarationDefinitionScope(
                 results->declarationRegistry.getDeclarationId(*firstTemplate))
          ->asParameters();
  auto* secondParameters =
      results->getDeclarationDefinitionScope(
                 results->declarationRegistry.getDeclarationId(*secondTemplate))
          ->asParameters();
  ASSERT_NE(firstParameters, nullptr);
  ASSERT_NE(secondParameters, nullptr);
  EXPECT_NE(firstParameters, secondParameters);
  EXPECT_EQ(firstParameters->parent->getType(), ScopeType::Class);
  EXPECT_EQ(firstParameters->findTypeParameter("T"), Types::Int32());
  EXPECT_EQ(secondParameters->findTypeParameter("T"), Types::Int64());
  EXPECT_FALSE(firstParameters->findTypeParameter("U"));
  auto firstMethod = generics.instantiateGenericMethod(analyzer, first, "value",
                                                       {Types::Int64()});
  auto secondMethod = generics.instantiateGenericMethod(
      analyzer, second, "value", {Types::Int32()});
  ASSERT_TRUE(firstMethod);
  ASSERT_TRUE(secondMethod);
  const auto firstInstances = generics.getFunctionInstances(
      results->declarationRegistry.getDeclarationId(*firstTemplate));
  const auto secondInstances = generics.getFunctionInstances(
      results->declarationRegistry.getDeclarationId(*secondTemplate));
  ASSERT_EQ(firstInstances.size(), 1u);
  ASSERT_EQ(secondInstances.size(), 1u);
  EXPECT_TRUE(firstInstances.contains(firstMethod));
  EXPECT_TRUE(secondInstances.contains(secondMethod));
  auto* methodParameters =
      results->getDeclarationDefinitionScope(firstMethod)->asParameters();
  ASSERT_NE(methodParameters, nullptr);
  EXPECT_EQ(methodParameters->parent, firstParameters);
  EXPECT_TRUE(methodParameters->getTypeParameters().contains("U"));
  EXPECT_FALSE(methodParameters->getTypeParameters().contains("T"));
  EXPECT_TRUE(
      results->getCallableReturnType(firstMethod)->equals(*Types::Int32()));
  EXPECT_TRUE(
      results->getCallableReturnType(secondMethod)->equals(*Types::Int64()));
  EXPECT_NO_THROW(generics.analyzeQueuedSpecializations(analyzer));
}

/** A cloned generic default keeps the interface's private lexical names. */
TEST_F(TypeAnalysis_SpecializationBodies,
       GenericDefaultRetainsInterfaceDefinitionScope) {
  prepare(R"(
    /** Owns the default implementation and its private helper. */
    public module providers {
      /** Supplies the default's result. */
      function hidden() i32 { return 7; }
      /** Provides a generic method using an interface parameter. */
      public interface Provider<T> {
        /** Resolves T and hidden where the interface was defined. */
        method value<U>(argument: U) i32 {
          var item: T = 0;
          return hidden();
        }
      }
    }
    /** Owns the implementing class, without access to hidden. */
    public module consumers {
      /** Inherits the provider's generic method. */
      public class Box<T> implements providers.Provider<T> {}
    }
  )");
  auto& generics = analyzer.generics();
  auto owner = generics.instantiateGenericClass(analyzer, "consumers.Box",
                                                {Types::Int32()});
  const auto provider = context.lookupGenericInterface("providers.Provider");
  ASSERT_TRUE(provider);
  const auto sourceMethod = results->declarationRegistry.getDeclarationId(
      *results->getDeclarationSyntax<sun::ast::InterfaceDefinitionAST>(provider)
           ->getMethods()
           .front()
           .function);
  const auto defaults = generics.getFunctionInstances(sourceMethod);
  ASSERT_EQ(defaults.size(), 1u);
  EXPECT_EQ(defaults.begin()->second,
            generics.getFunctionSyntax(defaults.begin()->first));
  ASSERT_TRUE(generics.instantiateGenericMethod(analyzer, owner, "value",
                                                {Types::Int64()}));
  EXPECT_NO_THROW(generics.analyzeQueuedSpecializations(analyzer));
}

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
  auto type =
      generics.instantiateGenericClass(analyzer, "Box", {Types::Int32()});
  ASSERT_NE(type->getField("value"), nullptr);
  auto callable = function("bad");
  EXPECT_EQ(results->getCallableSignature(callable).returnType, Types::Int32());
  auto method = generics.instantiateGenericMethod(
      analyzer, context.lookupClass("Owner"), "bad", {Types::Int32()});
  ASSERT_TRUE(method);
  EXPECT_EQ(context.analysisSession().getCallableReturnType(
                context.analysisSession().declarationRegistry.getDeclarationId(
                    results->getDeclarationPrototype(method))),
            Types::Int32());
  EXPECT_TRUE(generics.hasQueuedSpecializations());
  auto* scope = &context.currentScope();
  const auto file = context.currentSourceFileId();
  auto owner = context.getCurrentClass();
  EXPECT_THROW(generics.analyzeQueuedSpecializations(analyzer),
               sun::support::SunError);
  EXPECT_FALSE(generics.hasQueuedSpecializations());
  EXPECT_EQ(&context.currentScope(), scope);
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
  EXPECT_THROW(generics.analyzeQueuedSpecializations(analyzer),
               sun::support::SunError);
  generics.instantiateGenericMethod(analyzer, context.lookupClass("Other"),
                                    "bad", {Types::Int32()});
  EXPECT_THROW(generics.analyzeQueuedSpecializations(analyzer),
               sun::support::SunError);
  EXPECT_FALSE(generics.hasQueuedSpecializations());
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
  EXPECT_EQ(results->getDeclarationSyntax<sun::ast::FunctionAST>(first),
            results->getDeclarationSyntax<sun::ast::FunctionAST>(repeated));
  EXPECT_FALSE(analyzer.state().expressionFacts().get(
      *results->getDeclarationSyntax<sun::ast::FunctionAST>(first)
           ->getBody()
           .getBody()
           .back()));
  ASSERT_NO_THROW(analyzer.generics().analyzeQueuedSpecializations(analyzer));
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
  EXPECT_TRUE(analyzer.state().expressionFacts().get(
      *results->getDeclarationSyntax<sun::ast::FunctionAST>(first)
           ->getBody()
           .getBody()
           .back()));
  function("first");
  function("second");
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
  EXPECT_NO_THROW(analyzer.generics().analyzeQueuedSpecializations(analyzer));
}

/** Preparing a file returns its scope without entering it or changing position.
 */
TEST(AnalysisContext, FilePreparationAndEntryAreSeparate) {
  auto state = std::make_shared<AnalysisSession>();
  AnalysisContext context(state);
  auto* original = &context.currentScope();
  auto& file = context.prepareScopeForFile(11);
  EXPECT_EQ(&file, &state->getFileScope(11));
  EXPECT_EQ(&context.currentScope(), original);
  EXPECT_EQ(context.currentSourceFileId(), 0u);
  {
    AnalysisContext::ScopeSwitchGuard enterFile(context, &file);
    AnalysisContext::SourceFileGuard sourceFile(context, 11);
    EXPECT_EQ(&context.currentScope(), &file);
    EXPECT_EQ(context.currentSourceFileId(), 11u);
  }
  EXPECT_EQ(&context.currentScope(), original);
  EXPECT_EQ(context.currentSourceFileId(), 0u);
}

/** Reading missing environments cannot create scopes or module bindings. */
TEST(AnalysisContext, NavigationRequiresPreparedFragments) {
  auto state = std::make_shared<AnalysisSession>();
  AnalysisContext context(state);
  auto* initial = &context.currentScope();
  const auto children = context.rootScope().getChildrenSnapshot().size();
  EXPECT_THROW((AnalysisContext::SourceFileGuard(context, 11)),
               sun::support::SunError);
  EXPECT_THROW(context.enterModuleScope("Missing"), sun::support::SunError);
  EXPECT_EQ(&context.currentScope(), initial);
  EXPECT_EQ(context.currentSourceFileId(), 0u);
  EXPECT_EQ(context.rootScope().getChildrenSnapshot().size(), children);
  EXPECT_TRUE(state->declarationRegistry.lookupModuleBindings({}, "Missing")
                  .empty());

  context.enterOrCreateModuleScope("Outer");
  auto* outer = &context.currentScope();
  context.enterOrCreateModuleScope("Inner");
  auto* inner = &context.currentScope();
  auto& file = state->prepareFileScope(11);
  const auto innerId = inner->getEnclosingModuleId();
  EXPECT_EQ(state->findModuleFragment(innerId, 11), nullptr);
  EXPECT_EQ(state->findModuleFragmentForLookup(innerId, 11), inner);
  EXPECT_THROW(state->getModuleFragment(innerId, 11), sun::support::SunError);
  EXPECT_THROW((AnalysisContext::SourceFileGuard(context, 11)),
               sun::support::SunError);
  EXPECT_EQ(&context.currentScope(), inner);
  EXPECT_EQ(context.currentSourceFileId(), 0u);
  EXPECT_TRUE(file.getDeclaredModuleChildren().empty());
  auto& prepared = context.prepareScopeForFile(11);
  EXPECT_EQ(&context.currentScope(), inner);
  AnalysisContext::ScopeSwitchGuard enterFragment(context, &prepared);
  AnalysisContext::SourceFileGuard selected(context, 11);
  EXPECT_EQ(&context.currentScope(), &prepared);
  EXPECT_EQ(state->findModuleFragment(innerId, 11), &prepared);
  EXPECT_EQ(&state->getModuleFragment(innerId, 0), inner);
  EXPECT_EQ(prepared.parent,
            &state->getModuleFragment(outer->getEnclosingModuleId(), 11));
}

/** Module aliases reuse a file's canonical fragment without reparenting it. */
TEST(AnalysisContext, ModuleAliasesReuseIndexedFragment) {
  auto state = std::make_shared<AnalysisSession>();
  auto& file = state->getFileScope(0);
  auto& original = file.declareModule("Original");
  auto& alias = file.declareModule("Alias", original.declarationId);
  EXPECT_EQ(&alias, &original);
  EXPECT_EQ(alias.parent, &file);
  EXPECT_EQ(&file.getModuleScope("Alias"), &original);
  EXPECT_EQ(file.getDeclaredModuleChildren().size(), 1u);
  EXPECT_EQ(state->findModuleFragmentByPath("Alias"), &original);
  state->rootScope->freezeLookupBindings();
  EXPECT_EQ(&file.declareModule("Alias", original.declarationId), &original);
  EXPECT_THROW(file.declareModule("LateAlias", original.declarationId),
               sun::support::SunError);
  EXPECT_EQ(state->findModuleFragmentByPath("LateAlias"), nullptr);
}

/** Concurrent scope entry publishes parent links before readers see children.
 */
TEST(AnalysisContext, ConcurrentChildRetentionPreservesParentLinks) {
  auto state = std::make_shared<AnalysisSession>();
  AnalysisContext preparation(state);
  auto* parent = &preparation.currentScope();
  constexpr size_t workerCount = 4;
  constexpr size_t childCount = 32;
  std::barrier start(static_cast<std::ptrdiff_t>(workerCount + 1));
  std::barrier finish(static_cast<std::ptrdiff_t>(workerCount + 1));
  std::vector<std::jthread> workers;
  for (size_t worker = 0; worker < workerCount; ++worker) {
    /** Contexts are prepared serially; each thread enters its own body scopes.
     */
    workers.emplace_back([&, context = std::make_unique<AnalysisContext>(state)] {
      for (size_t child = 0; child < childCount; ++child) {
        start.arrive_and_wait();
        context->createAndEnterScope();
        context->exitScope();
        finish.arrive_and_wait();
      }
    });
  }
  for (size_t child = 0; child < childCount; ++child) {
    start.arrive_and_wait();
    const auto snapshot = parent->getChildrenSnapshot();
    for (const auto& retained : snapshot) {
      EXPECT_EQ(retained->parent, parent);
    }
    finish.arrive_and_wait();
    EXPECT_EQ(parent->getChildrenSnapshot().size(), (child + 1) * workerCount);
  }
}

/** A child already retained by the session cannot be attached again. */
TEST(AnalysisContext, ChildRetentionRejectsReparenting) {
  auto state = std::make_shared<AnalysisSession>();
  AnalysisContext context(state);
  auto* parent = &context.currentScope();
  context.createAndEnterScope();
  const auto children = parent->getChildrenSnapshot();
  ASSERT_EQ(children.size(), 1u);
  EXPECT_THROW(parent->retainChild(children.front()), sun::support::SunError);
  EXPECT_THROW(context.rootScope().retainChild(children.front()),
               sun::support::SunError);
  EXPECT_EQ(parent->getChildrenSnapshot().size(), 1u);
  EXPECT_EQ(children.front()->parent, parent);
}

/** Imported module identities stay separate even in the same source file. */
TEST(AnalysisContext, ModuleFragmentSelectionPreservesArtifactBoundary) {
  auto state = std::make_shared<AnalysisSession>();
  AnalysisContext context(state);
  auto& first =
      context.currentScope().declareModule("$first$").declareModule("Shared");
  auto& second =
      context.currentScope().declareModule("$second$").declareModule("Shared");
  auto& firstFile = state->prepareModuleFragment(first, 11);
  EXPECT_THROW(state->getModuleFragment(second.declarationId, 11),
               sun::support::SunError);
  auto& secondFile = state->prepareModuleFragment(second, 11);
  EXPECT_NE(firstFile.declarationId, secondFile.declarationId);
  EXPECT_NE(firstFile.parent, secondFile.parent);
  EXPECT_EQ(firstFile.parent->parent, &state->getFileScope(11));
  EXPECT_EQ(secondFile.parent->parent, &state->getFileScope(11));
  AnalysisContext::ScopeSwitchGuard scope(context, &second);
  AnalysisContext::SourceFileGuard file(context, 11);
  EXPECT_EQ(&context.currentScope(), &secondFile);
}

/** Declaration preparation retains a partial member's class and parameters. */
TEST(AnalysisContext, RetainsPartialMemberDefinitionEnvironment) {
  auto state = std::make_shared<AnalysisSession>();
  AnalysisContext context(state);
  context.enterOrCreateModuleScope("Owner");
  auto* module = &context.currentScope();
  context.enterClassScope({{"Owner"}, "Box"});
  auto* parameters = &context.enterTypeParamScope({"T"}, {Types::Int32()});
  parameters->declareLifetimeParameter("this",
                                       LifetimeUse{LifetimeKind::Receiver, {}});
  std::istringstream input;
  sun::parsing::Parser parser(input);
  auto tree = parser.parseString("function member() i32 { return 0; }");
  auto& syntax = *tree->getBody()[0];
  syntax.setSourceFileId(11);
  const auto declaration = state->declarationRegistry.registerDeclaration(
      DeclarationKind::Function, "member");
  state->bindDeclarationSyntax(declaration, &syntax);
  state->registerDeclarationDefinitionScope(declaration, parameters);
  auto* member = state->getDeclarationDefinitionScope(declaration);
  EXPECT_EQ(member->getSourceFileId(), 11u);
  EXPECT_EQ(member->parent->getType(), ScopeType::Class);
  EXPECT_EQ(member->parent->parent,
            &state->getModuleFragment(module->getEnclosingModuleId(), 11));
  state->rootScope->freezeLookupBindings();
  state->registerDeclarationDefinitionScope(declaration, parameters);
  EXPECT_EQ(state->getDeclarationDefinitionScope(declaration), member);
  context.enterScope(*member);
  EXPECT_EQ(context.findTypeParameter("T"), Types::Int32());
  const auto receiver = member->findLifetime("this");
  ASSERT_TRUE(receiver);
  EXPECT_EQ(receiver->kind, LifetimeKind::Receiver);
}

/** Session ownership retains definition scopes after their creator exits. */
TEST(AnalysisContext, RetainsDefinitionScopesAfterContextDestruction) {
  auto state = std::make_shared<AnalysisSession>();
  DeclarationId declaration;
  DeclarationId module;
  {
    AnalysisContext creator(state);
    auto& fileScope = creator.prepareScopeForFile(11);
    AnalysisContext::ScopeSwitchGuard enterFile(creator, &fileScope);
    AnalysisContext::SourceFileGuard file(creator, 11);
    creator.enterOrCreateModuleScope("Retained");
    module = creator.currentModuleId();
    creator.enterTypeParamScope({"T"}, {Types::Int32()});
    declaration = state->declarationRegistry.registerDeclaration(
        DeclarationKind::Function, "retained", module, module);
    state->registerDeclarationDefinitionScope(declaration,
                                              &creator.currentScope());
  }
  AnalysisContext reader(state);
  AnalysisContext::DeclarationScopeGuard definition(reader, declaration);
  EXPECT_EQ(reader.currentModuleId(), module);
  EXPECT_EQ(reader.lookupModuleScope(module), reader.currentScope().parent);
  EXPECT_EQ(reader.findTypeParameter("T"), Types::Int32());
}

/** Separate requesters reuse a type contract while only its creator checks
 * bodies. */
TEST_F(TypeAnalysis_SpecializationBodies, KeepsTypeBodyWithFirstRequester) {
  prepare(R"(
    module A {
      /** Its contract and body belong to A regardless of the requester. */
      public class Box<T> {
        var value: T;
        /** Supplies a body that B must check exactly once. */
        method read() T { return this.value; }
      }
    }
    module B {}
    module C {}
  )",
          true);
  const auto generic = context.lookupGenericClass("A.Box");
  ASSERT_TRUE(generic);
  const auto declarationCount =
      results->declarationRegistry.getDeclarationCount();
  SemanticAnalyzer requesterB{results};
  SemanticAnalyzer requesterC{results};
  // New contexts must not replace the session's intrinsic identities.
  ASSERT_EQ(results->declarationRegistry.getDeclarationCount(),
            declarationCount);
  requesterB.analysisResult().setRecordingEnabled(true);
  AnalysisContext::ScopeSwitchGuard scopeB(requesterB.state(),
                                         context.lookupModuleScope("B"));
  AnalysisContext::ScopeSwitchGuard scopeC(requesterC.state(),
                                         context.lookupModuleScope("C"));
  auto& generics = analyzer.generics();
  const auto typeB =
      generics.instantiateGenericClass(requesterB, generic, {Types::Int32()});
  const auto typeC =
      generics.instantiateGenericClass(requesterC, generic, {Types::Int32()});
  ASSERT_EQ(typeB, typeC);
  const auto instance = typeB->getDeclarationId();
  EXPECT_EQ(results->declarationRegistry.getDeclarationRecord(instance).module,
            results->declarationRegistry.getDeclarationRecord(generic).module);
  const auto* read = typeB->getMethod("read");
  ASSERT_NE(read, nullptr);
  const auto method = read->declarationId;
  EXPECT_FALSE(requesterB.analysisResult().hasCheckedBody(method));
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(requesterC), 0u);
  ASSERT_EQ(generics.analyzeQueuedSpecializationBatch(requesterB), 1u);
  ASSERT_TRUE(requesterB.analysisResult().hasCheckedBody(method));
  EXPECT_EQ(
      generics.instantiateGenericClass(requesterC, generic, {Types::Int32()}),
      typeB);
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(requesterC), 0u);
  EXPECT_FALSE(generics.hasQueuedSpecializations());
}

/** Shared bindings use the requesting analyzer's visibility context. */
TEST_F(TypeAnalysis_SpecializationBodies, LookupUsesRequestingModule) {
  prepare(R"(
    module A {
      /** Visible only from A and its descendants. */
      function hidden() i32 { return 7; }
    }
    module B {}
  )",
          true);
  SemanticAnalyzer requester{results};
  auto* scopeA = context.lookupModuleScope("A");
  auto* scopeB = context.lookupModuleScope("B");
  ASSERT_NE(scopeA, nullptr);
  ASSERT_NE(scopeB, nullptr);
  AnalysisContext::ScopeSwitchGuard originalScope(context, scopeB);
  AnalysisContext::ScopeSwitchGuard requestingScope(requester.state(), scopeA);
  EXPECT_TRUE(requester.state().lookupFunction("hidden", {}));
  EXPECT_THROW(context.lookupQualifiedFunction("A.hidden"),
               sun::support::SunError);
  EXPECT_EQ(&context.currentScope(), scopeB);
  EXPECT_EQ(&requester.state().currentScope(), scopeA);
  {
    AnalysisContext::ScopeSwitchGuard originalAccess(context, scopeA);
    AnalysisContext::ScopeSwitchGuard requestingAccess(requester.state(), scopeB);
    EXPECT_TRUE(context.lookupFunction("hidden", {}));
    EXPECT_THROW(requester.state().lookupQualifiedFunction("A.hidden"),
                 sun::support::SunError);
  }
}

/** Retained lexical lookup keeps privacy independent of the service context. */
TEST_F(TypeAnalysis_SpecializationBodies, RetainedScopesKeepLookupAccess) {
  prepare(R"(
    /** Owns private contracts shared by its file fragments. */
    public module A {
      /** Private callable. */
      function hidden() i32 { return 7; }
      /** Private template. */
      function identity<T>(value: T) T { return value; }
      /** Private nominal contract. */
      class Secret {}
      /** Private enum contract. */
      enum Choice { Value }
    }
    /** Unrelated lookup origin. */
    module B {}
  )",
          true);
  auto* scopeA = context.lookupModuleScope("A");
  auto* scopeB = context.lookupModuleScope("B");
  ASSERT_NE(scopeA, nullptr);
  ASSERT_NE(scopeB, nullptr);
  auto& retained = results->prepareModuleFragment(*scopeA, 22);
  AnalysisContext::ScopeSwitchGuard services(context, scopeB);
  const auto function = retained.lookupFunction(context, "hidden", {});
  ASSERT_TRUE(function);
  EXPECT_EQ(retained.lookupQualifiedFunction(context, "A.hidden"), *function);
  EXPECT_EQ(retained.getAllFunctions(context, "hidden"),
            std::vector<DeclarationId>{*function});
  EXPECT_TRUE(retained.lookupGenericFunction(context, "identity"));
  EXPECT_TRUE(retained.lookupClass(context, "Secret"));
  EXPECT_TRUE(retained.lookupEnum(context, "A.Choice"));
  EXPECT_TRUE(retained.lookupTypeDeclaration(context, "A.Secret", *results));
  EXPECT_EQ(retained.resolveNameWithUsings(context, "hidden").display(),
            "A.hidden");
  {
    AnalysisContext::ScopeSwitchGuard privilegedServices(context, scopeA);
    scopeB->addUsingBinding(UsingBinding::wildcard(scopeA));
    scopeB->addUsingStatement(UsingStatementInfo("A", "*"));
    EXPECT_THROW(scopeB->lookupFunction(context, "hidden", {}),
                 sun::support::SunError);
    EXPECT_THROW(scopeB->lookupQualifiedFunction(context, "A.hidden"),
                 sun::support::SunError);
    EXPECT_THROW(scopeB->getAllFunctions(context, "hidden"),
                 sun::support::SunError);
    EXPECT_THROW(scopeB->lookupGenericFunction(context, "identity"),
                 sun::support::SunError);
    EXPECT_THROW(scopeB->lookupClass(context, "Secret"), sun::support::SunError);
    EXPECT_THROW(scopeB->lookupEnum(context, "A.Choice"), sun::support::SunError);
    EXPECT_THROW(scopeB->lookupTypeDeclaration(context, "A.Secret", *results),
                 sun::support::SunError);
    EXPECT_THROW(scopeB->resolveNameWithUsings(context, "hidden"),
                 sun::support::SunError);
  }
}

/** Renamed using bindings select overloads by source name in both matching
 * passes. */
TEST_F(TypeAnalysis_SpecializationBodies, RenamedCallableImportsSelectOverloads) {
  prepare(R"(
    /** Supplies the imported overloads. */
    module Source {
      /** Exact argument match. */
      public function value(input: i32) i32 { return input; }
      /** Alternative argument match. */
      public function value(input: i16) i16 { return input; }
    }
    /** Holds the renamed import. */
    module Target {}
  )",
          true);
  auto* source = context.lookupModuleScope("Source");
  auto* target = context.lookupModuleScope("Target");
  ASSERT_NE(source, nullptr);
  ASSERT_NE(target, nullptr);
  target->addUsingBinding(UsingBinding("local", source, "value"));
  const std::vector<FunctionArgumentType> exact{{Types::Int32(), {}}};
  const std::vector<FunctionArgumentType> alternative{
      {Types::Int64(), {Types::Int16()}}};
  const auto exactCall = target->lookupFunction(context, "local", exact);
  const auto alternativeCall =
      target->lookupFunction(context, "local", alternative);
  ASSERT_TRUE(exactCall);
  ASSERT_TRUE(alternativeCall);
  EXPECT_EQ(context.readCallable(*exactCall).returnType, Types::Int32());
  EXPECT_EQ(context.readCallable(*alternativeCall).returnType, Types::Int16());
  EXPECT_FALSE(target->lookupFunction(context, "value", exact));
}

/** Repeating the session boundary leaves new construction privately mutable. */
TEST(AnalysisSession, PreparationBoundaryPreservesNewConstruction) {
  AnalysisSession state;
  auto& registry = state.declarationRegistry;
  ASSERT_EQ(registry.size(), 0u);
  state.finishDeclarationPreparation();
  EXPECT_TRUE(state.getFileScope(0).areLookupBindingsFrozen());
  EXPECT_THROW(state.prepareFileScope(42), sun::support::SunError);
  auto child = std::make_shared<BlockScope>(registry, *state.types);
  state.rootScope->retainChild(child);
  auto& body = *child;
  const auto generated =
      registry.registerDeclaration(DeclarationKind::Function, "generated");
  const auto binder = registry.registerDeclaration(
      DeclarationKind::TypeParameter, "T", generated);
  const auto lifetime = registry.registerDeclaration(
      DeclarationKind::LifetimeParameter, "a", generated);
  EXPECT_NO_THROW(registry.setLifetimeParameters(generated, {lifetime}));
  state.finishDeclarationPreparation();
  EXPECT_FALSE(body.areLookupBindingsFrozen());
  EXPECT_NO_THROW(registry.setLifetimeParameters(generated, {}));
  EXPECT_NO_THROW(registry.setTypeParameters(generated, {binder}));
  EXPECT_NO_THROW(body.declareGenericFunction("generated", generated));
  EXPECT_EQ(body.findGenericFunction("generated"), generated);
  EXPECT_THROW(registry.registerModuleBinding({}, "generated", generated),
               sun::support::SunError);
  EXPECT_TRUE(registry.lookupModuleBindings({}, "generated").empty());
  body.freezeLookupBindings();
  EXPECT_THROW(body.declareGenericFunction("another", generated),
               sun::support::SunError);
}

/** Body entry freezes prepared using bindings while repeated binding stays
 * read-only. */
TEST_F(TypeAnalysis_SpecializationBodies,
       BodyEntryFreezesPreparedUsingBindings) {
  parse(R"(
    module Source {
      /** Imported contract used after freezing. */
      public function value() i32 { return 1; }
    }
    module Target { using Source; }
  )");
  const auto program =
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
  auto* source = context.lookupModuleScope("Source");
  auto* target = context.lookupModuleScope("Target");
  ASSERT_NE(source, nullptr);
  ASSERT_NE(target, nullptr);
  const auto selected = target->lookupFunction(context, "value", {});
  ASSERT_TRUE(selected);
  AnalysisContext::ScopeSwitchGuard scope(context, target);
  EXPECT_NO_THROW(context.addUsingBinding(UsingBinding::wildcard(source)));
  EXPECT_NO_THROW(context.addUsingStatement(UsingStatementInfo("Source", "*")));
  EXPECT_THROW(context.addUsingBinding(UsingBinding("alias", source, "value")),
               sun::support::SunError);
  EXPECT_THROW(context.addUsingStatement(UsingStatementInfo("Source", "value")),
               sun::support::SunError);
  EXPECT_EQ(target->getUsingBindings().size(), 1u);
  EXPECT_EQ(target->getActiveUsingStatements().size(), 1u);
  EXPECT_EQ(target->lookupFunction(context, "value", {}), selected);
}

/** Frozen parents can retain children that construct independent using
 * bindings. */
TEST_F(TypeAnalysis_SpecializationBodies,
       FrozenUsingBindingsPermitChildConstruction) {
  auto& parent = context.currentScope();
  parent.freezeLookupBindings();
  auto child = std::make_shared<BlockScope>(results->declarationRegistry,
                                            *results->types);
  parent.retainChild(child);
  const auto binding = UsingBinding::wildcard(&parent);
  EXPECT_NO_THROW(child->addUsingBinding(binding));
  EXPECT_TRUE(parent.getUsingBindings().empty());
  parent.freezeLookupBindings();
  EXPECT_THROW(child->addUsingBinding(UsingBinding("alias", &parent, "value")),
               sun::support::SunError);
}

/** Frozen type parameters reject new names and replacements without changing
 * the prepared type selected by lookup. */
TEST_F(TypeAnalysis_SpecializationBodies, FrozenTypeParametersPreserveLookup) {
  auto& scope = context.enterTypeParamScope({"T"}, {Types::Int32()});
  const auto prepared = context.findTypeParameter("T");
  scope.freezeLookupBindings();
  EXPECT_NO_THROW(scope.declareTypeParameters({"T"}, {Types::Int32()}));
  EXPECT_THROW(scope.declareTypeParameters({"T"}, {Types::Int64()}),
               sun::support::SunError);
  EXPECT_THROW(scope.declareTypeParameters({"U"}, {Types::Int64()}),
               sun::support::SunError);
  EXPECT_EQ(context.findTypeParameter("T"), prepared);
  EXPECT_EQ(context.findTypeParameter("U"), nullptr);
}

/** Body entry freezes parameter scopes and declaration relationships. */
TEST_F(TypeAnalysis_SpecializationBodies, BodyEntryFreezesDeclarationParameters) {
  parse(R"(
    /** Declares a lifetime before its body is checked. */
    function apply<'owner>(value: i32) i32 { return value; }
  )");
  const auto program =
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
  const auto declaration = results->declarationRegistry.getDeclarationId(
      *tree->getBody().front());
  auto* scope = results->getDeclarationParameterScope(declaration);
  const auto prepared = scope->findLifetime("owner");
  ASSERT_TRUE(prepared);
  EXPECT_EQ(results->prepareDeclarationParameterScope(declaration), scope);
  EXPECT_THROW(scope->declareLifetimeParameter(
                   "owner", LifetimeUse{LifetimeKind::Parameter, {}}),
               sun::support::SunError);
  EXPECT_THROW(scope->declareLifetimeParameter(
                   "owner",
                   LifetimeUse{LifetimeKind::Receiver, prepared->parameter}),
               sun::support::SunError);
  EXPECT_THROW(scope->declareLifetimeParameter("other", *prepared),
               sun::support::SunError);
  EXPECT_EQ(scope->findLifetime("owner")->parameter, prepared->parameter);
  EXPECT_EQ(scope->findLifetime("owner")->kind, prepared->kind);
  EXPECT_FALSE(scope->findLifetime("other"));
  auto& registry = results->declarationRegistry;
  const auto parameters = registry.getSourceParameters(declaration);
  ASSERT_EQ(parameters.size(), 1u);
  EXPECT_THROW(registry.setCallableParameters(declaration, {}, 0),
               sun::support::SunError);
  EXPECT_EQ(registry.getSourceParameters(declaration), parameters);
}

/** Specialization children can prepare parameters beneath frozen definitions
 * until the children themselves are frozen. */
TEST_F(TypeAnalysis_SpecializationBodies,
       FrozenParametersPermitChildConstruction) {
  auto& parent = context.enterTypeParamScope({"T"}, {Types::Int32()});
  parent.freezeLookupBindings();
  auto& child = context.enterTypeParamScope({"T"}, {Types::Int64()});
  child.declareLifetimeParameter("this",
                                 LifetimeUse{LifetimeKind::Receiver, {}});
  EXPECT_EQ(context.findTypeParameter("T"), Types::Int64());
  EXPECT_EQ(parent.getTypeParameters().at("T"), Types::Int32());
  EXPECT_FALSE(parent.findLifetime("this"));
  parent.freezeLookupBindings();
  EXPECT_THROW(child.declareTypeParameter("U", Types::Int32()),
               sun::support::SunError);
  EXPECT_THROW(child.declareLifetimeParameter(
                   "other", LifetimeUse{LifetimeKind::Receiver, {}}),
               sun::support::SunError);
}

/** Qualified lookup requires the module path separately from the base name. */
TEST_F(TypeAnalysis_SpecializationBodies, QualifiedVariablesRejectDottedBaseNames) {
  EXPECT_THROW(context.lookupQualifiedVariable(QualifiedName({}, "Values.value")),
               sun::support::SunError);
}

/** A module alias and its original path select the same declaration local ID. */
TEST_F(TypeAnalysis_SpecializationBodies,
       QualifiedVariableAliasesSelectSameDeclaration) {
  auto& file = context.currentScope();
  auto& original = file.declareModule("Original");
  file.declareModule("Alias", original.declarationId);
  const auto id = results->declarationRegistry.registerDeclaration(
      DeclarationKind::Variable, "value", original.declarationId,
      original.declarationId);
  original.declareVariable(context, "value", Types::Int32(), false, false, id);
  original.setModuleVariableMetadata(QualifiedName({"Original"}, "value"),
                                     Visibility::Public, false, id);
  const auto* selected =
      context.lookupQualifiedVariable(QualifiedName({"Alias"}, "value"));
  ASSERT_NE(selected, nullptr);
  EXPECT_EQ(selected->declarationId, id);
  EXPECT_EQ(context.lookupQualifiedVariable(
                QualifiedName({"Original"}, "value")),
            selected);
}

/** Variable bindings in new body children remain writable until frozen. */
TEST_F(TypeAnalysis_SpecializationBodies, FrozenLexicalVariablesPreserveLookup) {
  auto& parent = context.currentScope();
  parent.freezeLookupBindings();
  context.createAndEnterScope();
  auto& scope = context.currentScope();
  context.declareVariable("value", Types::Int32());
  parent.freezeLookupBindings();
  EXPECT_THROW(context.declareVariable("later", Types::Int32()),
               sun::support::SunError);
  EXPECT_FALSE(scope.findVariable("later"));
  const auto* value = scope.lookupVariable("value");
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(value->type, Types::Int32());
}

/** Body entry prevents variable additions and changes to prepared metadata. */
TEST_F(TypeAnalysis_SpecializationBodies, BodyEntryFreezesVariableBindings) {
  parse(R"(
    module Values {
      /** A prepared global binding. */
      public var value: i32 = 1;
    }
  )");
  const auto program =
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
  auto* scope = context.lookupModuleScope("Values");
  ASSERT_NE(scope, nullptr);
  const auto* original = scope->findVariable("value");
  ASSERT_NE(original, nullptr);
  const auto metadata = *original;
  EXPECT_NO_THROW(scope->declareImportedVariable(context, "value", metadata));
  EXPECT_NO_THROW(scope->setModuleVariableMetadata(
      metadata.qualifiedName, metadata.visibility, metadata.isCExtern,
      metadata.declarationId));
  EXPECT_THROW(scope->declareImportedVariable(context, "later", metadata),
               sun::support::SunError);
  EXPECT_TRUE(results->declarationRegistry.lookupModuleBindings(
      scope->getEnclosingModuleId(), "later").empty());
  EXPECT_THROW(scope->setModuleVariableMetadata(
      metadata.qualifiedName, Visibility::Private, metadata.isCExtern,
      metadata.declarationId),
      sun::support::SunError);
  EXPECT_EQ(original->visibility, Visibility::Public);
}

/** New children can bind aliases beneath a frozen parent until frozen in turn. */
TEST_F(TypeAnalysis_SpecializationBodies, FrozenLexicalAliasesPreserveLookup) {
  const auto alias = results->declarationRegistry.registerDeclaration(
      DeclarationKind::Alias, "Number");
  auto& parent = context.currentScope();
  parent.freezeLookupBindings();
  context.createAndEnterScope();
  auto& scope = context.currentScope();
  scope.registerTypeAliasDeclaration("Number", alias);
  parent.freezeLookupBindings();
  EXPECT_NO_THROW(scope.registerTypeAliasDeclaration("Number", alias));
  EXPECT_THROW(scope.registerTypeAliasDeclaration("Other", alias),
               sun::support::SunError);
  EXPECT_EQ(scope.findTypeAliasDeclaration("Number"), alias);
  EXPECT_FALSE(scope.findTypeAliasDeclaration("Other"));
}

/** Frozen nominal names cannot expose another declaration through lookup. */
TEST_F(TypeAnalysis_SpecializationBodies, FrozenLexicalTypesPreserveLookup) {
  prepare("/** Prepared nominal contract. */ class Original {}", true);
  const auto type = results->declarationRegistry.getDeclarationId(
      *tree->getBody().front());
  context.createAndEnterScope();
  auto& scope = context.currentScope();
  scope.registerTypeDeclaration("Value", type, "class");
  scope.freezeLookupBindings();
  EXPECT_NO_THROW(scope.registerTypeDeclaration("Value", type, "class"));
  EXPECT_THROW(scope.registerTypeDeclaration("Other", type, "class"),
               sun::support::SunError);
  const auto selected = scope.lookupTypeDeclaration(context, "Value", *results);
  ASSERT_TRUE(selected);
  EXPECT_EQ(selected->declaration, type);
  EXPECT_FALSE(scope.lookupTypeDeclaration(context, "Other", *results));
}

/** Rejected generic bindings leave ordinary declaration metadata unchanged. */
TEST_F(TypeAnalysis_SpecializationBodies, FrozenLexicalTemplatesPreserveRecords) {
  auto& registry = results->declarationRegistry;
  const auto generic =
      registry.registerDeclaration(DeclarationKind::Function, "identity");
  const auto ordinary =
      registry.registerDeclaration(DeclarationKind::Function, "ordinary");
  const auto definition = registry.getDeclarationRecord(ordinary).definition;
  context.createAndEnterScope();
  auto& scope = context.currentScope();
  scope.declareGenericFunction("identity", generic);
  scope.freezeLookupBindings();
  EXPECT_NO_THROW(scope.declareGenericFunction("identity", generic));
  EXPECT_THROW(scope.declareGenericFunction("other", ordinary),
               sun::support::SunError);
  EXPECT_EQ(scope.findGenericFunction("identity"), generic);
  EXPECT_FALSE(scope.findGenericFunction("other"));
  EXPECT_EQ(registry.getDeclarationRecord(ordinary).definition, definition);
}

/** Frozen overload indexes reject additions and otherwise valid replacements. */
TEST_F(TypeAnalysis_SpecializationBodies, FrozenLexicalFunctionsPreserveOverloads) {
  prepare(R"(
    /** Native callable used to prepare a lexical overload. */
    extern function first() i32;
    /** Another native callable with the same signature. */
    extern function second() i32;
    /** A distinct overload. */
    extern function third(value: i32) i32;
  )", true);
  const auto first = context.currentScope().findFunction(context, {"first", {}});
  const auto second = context.currentScope().findFunction(context, {"second", {}});
  const auto third = context.currentScope().findFunction(
      context, {"third", {Types::Int32()}});
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  ASSERT_TRUE(third);
  context.createAndEnterScope();
  auto& scope = context.currentScope();
  scope.declareFunction(context, "value", first);
  scope.freezeLookupBindings();
  EXPECT_NO_THROW(scope.declareFunction(context, "value", first));
  EXPECT_THROW(scope.declareFunction(context, "value", second),
               sun::support::SunError);
  EXPECT_THROW(scope.declareFunction(context, "value", third),
               sun::support::SunError);
  EXPECT_THROW(scope.declareFunction(context, "other", first),
               sun::support::SunError);
  EXPECT_EQ(scope.findFunctions("value"), std::vector<DeclarationId>{first});
  EXPECT_TRUE(scope.findFunctions("other").empty());
}

/** Body entry seals prepared file and module indexes without changing lookup.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       BodyEntryFreezesFileAndModuleIndexes) {
  parse("module Outer { module Inner {} }");
  const auto program =
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
  auto& root = *results->rootScope;
  auto* prepared = context.lookupModuleScope("Outer");
  ASSERT_NE(prepared, nullptr);
  const auto fileId = prepared->getSourceFileId();
  auto& file = results->getFileScope(fileId);
  auto& outer = file.getModuleScope("Outer");
  auto& inner = outer.getModuleScope("Inner");
  const auto files = root.getChildrenSnapshot().size();
  EXPECT_EQ(&results->prepareFileScope(fileId), &file);
  EXPECT_EQ(&file.declareModule("Outer"), &outer);
  EXPECT_THROW(results->prepareModuleFragment(inner, fileId + 1),
               sun::support::SunError);
  EXPECT_THROW(results->prepareFileScope(fileId + 1), sun::support::SunError);
  EXPECT_THROW(inner.declareModule("Late"), sun::support::SunError);
  EXPECT_EQ(root.getChildrenSnapshot().size(), files);
  EXPECT_TRUE(inner.getDeclaredModuleChildren().empty());
  EXPECT_FALSE(context.lookupModuleScope("Outer.Inner.Late"));
  EXPECT_TRUE(results->declarationRegistry
                  .lookupModuleBindings(inner.declarationId, "Late")
                  .empty());
  EXPECT_EQ(results->findModuleFragment(inner.declarationId, fileId), &inner);
}

/** Ordinary body scopes cannot prepare or own file scopes. */
TEST_F(TypeAnalysis_SpecializationBodies, BodyScopesCannotOwnFileScopes) {
  results->rootScope->freezeLookupBindings();
  context.createAndEnterScope();
  EXPECT_THROW(context.prepareScopeForFile(42), sun::support::SunError);
  EXPECT_THROW(context.currentScope().declareModule("Late"),
               sun::support::SunError);
  EXPECT_TRUE(context.currentScope().getChildrenSnapshot().empty());
  EXPECT_TRUE(context.currentScope().getDeclaredModuleChildren().empty());
}

/** Module metadata preparation cannot rewrite a frozen fragment's name. */
TEST_F(TypeAnalysis_SpecializationBodies,
       FrozenModuleMetadataRejectsPreparation) {
  prepare("module Existing {}");
  auto* prepared = context.lookupModuleScope("Existing");
  ASSERT_NE(prepared, nullptr);
  auto& file = *prepared->parent;
  auto& module = file.getModuleScope("Existing");
  const auto& syntax =
      static_cast<const sun::ast::ModuleAST&>(*tree->getBody()[0]);
  results->rootScope->freezeLookupBindings();
  EXPECT_THROW(file.declareModule(syntax, QualifiedName({}, "Changed"),
                                  module.declarationId),
               sun::support::SunError);
  EXPECT_EQ(module.qualifiedName.baseName, "Existing");
  EXPECT_FALSE(context.lookupModuleScope("Changed"));
}

/** Reopened module bindings select the requesting analyzer's source file. */
TEST_F(TypeAnalysis_SpecializationBodies, LookupUsesRequestingSourceFile) {
  prepare(R"(
    module First {
      /** First file's imported contract. */
      public function value() i32 { return 1; }
      /** First file's nominal type. */
      public class Value {}
    }
    module Second {
      /** Second file's imported contract. */
      public function value() i64 { return 2; }
      /** Second file's nominal type. */
      public class Value {}
    }
    module Shared {}
  )",
          true);
  auto* shared = context.lookupModuleScope("Shared");
  ASSERT_NE(shared, nullptr);
  results->prepareModuleFragment(*shared, 11);
  results->prepareModuleFragment(*shared, 22);
  AnalysisContext::ScopeSwitchGuard originalScope(context, shared);
  AnalysisContext::SourceFileGuard originalFile(context, 11);
  context.addUsingBinding(
      UsingBinding::wildcard(context.lookupModuleScope("First")));
  context.addUsingStatement(UsingStatementInfo("First", "*"));
  {
    AnalysisContext::SourceFileGuard secondFile(context, 22);
    context.addUsingBinding(
        UsingBinding::wildcard(context.lookupModuleScope("Second")));
    context.addUsingStatement(UsingStatementInfo("Second", "*"));
  }
  SemanticAnalyzer requester{results};
  AnalysisContext::SourceFileGuard requestingFile(requester.state(), 22);
  requester.state().enterModuleScope("Shared");
  const auto first = context.lookupFunction("value", {});
  const auto second = requester.state().lookupFunction("value", {});
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);
  EXPECT_NE(first, second);
  EXPECT_EQ(context.readCallable(*first).returnType, Types::Int32());
  EXPECT_EQ(requester.state().readCallable(*second).returnType, Types::Int64());
  EXPECT_EQ(requester.state().getAllFunctions("value"),
            std::vector<DeclarationId>{*second});
  const auto statements = requester.state().getActiveUsingStatements();
  ASSERT_EQ(statements.size(), 1u);
  EXPECT_EQ(statements.front().namespacePath, "Second");
  EXPECT_EQ(requester.state().resolveNameWithUsings("value").display(),
            "Second.value");
  EXPECT_EQ(requester.state().lookupClass("Value"),
            context.lookupClass("Second.Value"));
  EXPECT_EQ(context.currentSourceFileId(), 11u);
}

/** Retained file environments select using bindings without an active access
 * context.
 */
TEST_F(TypeAnalysis_SpecializationBodies, FileScopesRetainVariableImports) {
  prepare(R"(
    /** First file's imported value. */
    module First { public var value: i32 = 1; }
    /** Second file's imported value. */
    module Second { public var value: i64 = 3; }
    /** Reopened namespace with file-specific using bindings. */
    module Shared {}
  )",
          true);
  auto* shared = context.lookupModuleScope("Shared");
  auto* first = context.lookupModuleScope("First");
  auto* second = context.lookupModuleScope("Second");
  ASSERT_NE(shared, nullptr);
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  const auto firstFileId = shared->getSourceFileId() + 1;
  const auto secondFileId = firstFileId + 1;
  results->prepareModuleFragment(*shared, firstFileId);
  results->prepareModuleFragment(*shared, secondFileId);
  AnalysisContext::ScopeSwitchGuard scope(context, shared);
  LexicalScope* body = nullptr;
  {
    AnalysisContext::SourceFileGuard file(context, firstFileId);
    context.addUsingBinding(UsingBinding("local", first, "value"));
    context.createAndEnterScope(ScopeType::Function);
    body = &context.currentScope();
    context.exitScope();
  }
  {
    AnalysisContext::SourceFileGuard file(context, secondFileId);
    context.addUsingBinding(UsingBinding("local", second, "value"));
  }
  auto& firstFile = context.analysisSession().getModuleFragment(
      shared->getEnclosingModuleId(), firstFileId);
  auto& secondFile = context.analysisSession().getModuleFragment(
      shared->getEnclosingModuleId(), secondFileId);
  EXPECT_NE(&firstFile, &secondFile);
  EXPECT_EQ(firstFile.getType(), ScopeType::Module);
  EXPECT_EQ(secondFile.getType(), ScopeType::Module);
  EXPECT_EQ(firstFile.parent,
            &context.analysisSession().getFileScope(firstFileId));
  EXPECT_EQ(secondFile.parent,
            &context.analysisSession().getFileScope(secondFileId));
  EXPECT_EQ(firstFile.getEnclosingModuleId(),
            secondFile.getEnclosingModuleId());
  EXPECT_EQ(&firstFile.parent->getModuleScope("Shared"), &firstFile);
  EXPECT_EQ(&secondFile.parent->getModuleScope("Shared"), &secondFile);
  EXPECT_EQ(results->declarationRegistry.lookupModuleBindings({}, "Shared"),
            std::vector<DeclarationId>{firstFile.getEnclosingModuleId()});
  EXPECT_EQ(body->parent, &firstFile);
  EXPECT_EQ(firstFile.lookupVariable("local"), first->lookupVariable("value"));
  EXPECT_EQ(secondFile.lookupVariable("local"),
            second->lookupVariable("value"));
  EXPECT_EQ(body->lookupVariable("local"), first->lookupVariable("value"));
  EXPECT_TRUE(shared->getUsingBindings().empty());
}

/** File boundaries preserve module privacy and retained definition origins. */
TEST_F(TypeAnalysis_SpecializationBodies,
       FileScopesShareModulePrivateVariables) {
  parse(R"(
    /** Both declarations belong to this module despite different source files. */
    module app {
      var secret: i32 = 7;
      /** Resolves a private variable from the other file. */
      function read() i32 { return secret; }
    }
  )");
  const auto& module =
      static_cast<const sun::ast::ModuleAST&>(*tree->getBody()[0]);
  auto& variable = *module.getBody().getBody()[0];
  auto& function = *module.getBody().getBody()[1];
  variable.setSourceFileId(11);
  function.setSourceFileId(22);
  const auto program =
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
  auto* scope = context.lookupModuleScope("app");
  ASSERT_NE(scope, nullptr);
  auto& declarations = results->declarationRegistry;
  const auto moduleId = scope->getEnclosingModuleId();
  auto& firstFile = results->getModuleFragment(moduleId, 11);
  auto& secondFile = results->getModuleFragment(moduleId, 22);
  EXPECT_EQ(results->getDeclarationDefinitionScope(
                declarations.getDeclarationId(variable)),
            &firstFile);
  EXPECT_EQ(results->getDeclarationDefinitionScope(
                declarations.getDeclarationId(function)),
            &secondFile);
  auto* secret = firstFile.lookupVariable("secret");
  ASSERT_NE(secret, nullptr);
  EXPECT_EQ(secondFile.lookupVariable("secret"), secret);
  EXPECT_EQ(secondFile.lookupVariable("app.secret"), secret);
  EXPECT_EQ(declarations.lookupModuleBindings(moduleId, "secret"),
            std::vector<DeclarationId>{secret->declarationId});
  EXPECT_EQ(secondFile.getVariables().at("secret").declarationId,
            secret->declarationId);
  EXPECT_THROW(
      context.analysisSession().getFileScope(22).lookupVariable("app.secret"),
      sun::support::SunError);
}

/** Deferred bodies use definition-site access even on a different analyzer. */
TEST_F(TypeAnalysis_SpecializationBodies, RequesterBodyUsesDefinitionAccess) {
  prepare(R"(
    module A {
      /** Private helper used only by the template body. */
      function hidden() i32 { return 7; }
      /** Its body is checked by the analyzer requesting the instance. */
      public function fetch<T>() i32 { return hidden(); }
    }
    module B {}
  )",
          true);
  DeclarationId generic;
  {
    AnalysisContext::ScopeSwitchGuard definitionScope(
        context, context.lookupModuleScope("A"));
    generic = context.lookupGenericFunction("fetch");
  }
  ASSERT_TRUE(generic);
  auto* scopeB = context.lookupModuleScope("B");
  AnalysisContext::ScopeSwitchGuard originalScope(context, scopeB);
  SemanticAnalyzer requester{results};
  AnalysisContext::ScopeSwitchGuard requestingScope(requester.state(), scopeB);
  requester.analysisResult().setRecordingEnabled(true);
  const auto instance = analyzer.generics().instantiateGenericFunction(
      requester, generic, {Types::Int32()});
  ASSERT_TRUE(instance);
  auto* definition = results->getDeclarationDefinitionScope(generic);
  auto* specialization = results->getDeclarationDefinitionScope(*instance);
  EXPECT_EQ(specialization->parent, definition);
  EXPECT_EQ(results->declarationRegistry.getDeclarationRecord(*instance).owner,
            definition->getEnclosingModuleId());
  EXPECT_EQ(analyzer.generics().analyzeQueuedSpecializationBatch(requester),
            1u);
  EXPECT_TRUE(requester.analysisResult().hasCheckedBody(*instance));
  EXPECT_EQ(&context.currentScope(), scopeB);
  EXPECT_EQ(&requester.state().currentScope(), scopeB);
}

/** Parameter lookup requires preparation and leaves retained scopes unchanged. */
TEST_F(TypeAnalysis_SpecializationBodies, ReadsPreparedParameterScope) {
  const auto declaration = results->declarationRegistry.registerDeclaration(
      DeclarationKind::Function, "apply");
  auto* definition = &context.currentScope();
  results->registerDeclarationDefinitionScope(declaration, definition);
  const auto childCount = definition->getChildrenSnapshot().size();
  const AnalysisSession& session = *results;
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      session.getDeclarationParameterScope(declaration),
      "declaration parameter scope was not prepared");
  EXPECT_EQ(definition->getChildrenSnapshot().size(), childCount);
  auto* parameters = results->prepareDeclarationParameterScope(declaration);
  EXPECT_EQ(session.getDeclarationParameterScope(declaration), parameters);
  EXPECT_EQ(definition->getChildrenSnapshot().size(), childCount + 1);
}

/** A nested lambda publishes the enclosing binder selected by lexical lookup.
 */
TEST_F(TypeAnalysis_SpecializationBodies, PublishesEnclosingLambdaLifetime) {
  parse(R"(
    /** Supplies the lifetime used by the nested lambda's parameter. */
    function outer<'a>() i32 {
      var inner = (callback: <'a>() => i32) => i32 { return callback(); };
      return 0;
    }
  )");
  const auto unit =
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
  const auto& outer =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody()[0]);
  const auto& variable = static_cast<const sun::ast::VariableCreationAST&>(
      *outer.getBody().getBody()[0]);
  const auto outerId = results->declarationRegistry.getDeclarationId(outer);
  const auto lambdaId =
      results->declarationRegistry.getDeclarationId(*variable.getValue());
  const auto& outerRecord = unit->declarations().getDeclarationRecord(outerId);
  const auto& lambdaRecord =
      unit->declarations().getDeclarationRecord(lambdaId);
  ASSERT_EQ(outerRecord.getLifetimeParameters().size(), 1u);
  ASSERT_EQ(lambdaRecord.getLifetimes().parameters.size(), 1u);
  EXPECT_EQ(lambdaRecord.getLifetimes().parameters[0].lifetime.parameter,
            outerRecord.getLifetimeParameters()[0]);
}

/** A lambda inherits the receiver lifetime from its lexical member definition.
 */
TEST_F(TypeAnalysis_SpecializationBodies, InheritsReceiverLifetimeInLambda) {
  parse(R"(
    /** Supplies the implicit receiver lifetime. */
    class Runner {
      /** A nested lambda may name this method's receiver lifetime. */
      method run() i32 {
        var inner = (callback: <'this>() => i32) => i32 { return callback(); };
        return 0;
      }
    }
  )");
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
}

/** A sibling declaration cannot see another method's lifetime parameters. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsSiblingLifetime) {
  parse(R"(
    /** Keeps each method's declared lifetime names separate. */
    class Runner {
      /** Owns a lifetime unavailable to the next method. */
      method first<'a>() i32 { return 0; }
      /** Cannot refer to first's lifetime parameter. */
      method second(callback: <'a>() => i32) i32 { return callback(); }
    }
  )");
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')),
      "undeclared lifetime 'a");
}

/** Lexical lookup retains the language's rejection of enclosing-name shadowing.
 */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsEnclosingLifetimeShadowing) {
  parse(R"(
    /** Owns a binder that cannot be redeclared by a nested lambda. */
    function outer<'a>() i32 {
      var inner = <'a>(callback: <'a>() => i32) => i32 { return callback(); };
      return 0;
    }
  )");
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')),
      "already declared by an enclosing declaration");
}

/** Deferred functions restore their own lifetime binders during body checking.
 */
TEST_F(TypeAnalysis_SpecializationBodies, RestoresFunctionBodyLifetimes) {
  prepare(R"(
    /** Uses its signature's lifetime in a body-local annotation. */
    function apply<'definition, T>() i32 {
      var callback: <'definition>() => i32 = () => i32 { return 1; };
      return callback();
    }
  )",
          true);
  const auto instance = analyzer.generics().instantiateGenericFunction(
      analyzer, context.lookupGenericFunction("apply"), {Types::Int32()});
  ASSERT_TRUE(instance);
  const AnalysisSession& session = *results;
  EXPECT_TRUE(session.getDeclarationParameterScope(*instance)
                  ->findLifetime("definition"));
  AnalysisContext::ScopeSwitchGuard caller(context, &context.currentScope());
  enterCallerParameterScope();
  EXPECT_EQ(analyzer.generics().analyzeQueuedSpecializationBatch(analyzer), 1u);
  EXPECT_TRUE(analyzer.analysisResult().hasCheckedBody(instance.value()));
  EXPECT_TRUE(context.currentScope().findLifetime("caller"));
  EXPECT_TRUE(context.currentScope().findLifetime("this"));
}

/** Deferred class methods see both class and method lifetime binders. */
TEST_F(TypeAnalysis_SpecializationBodies, RestoresClassBodyLifetimes) {
  prepare(R"(
    /** Supplies an enclosing lifetime for its specialized methods. */
    class Box<'owner, T> {
      /** Uses the enclosing lifetime and its own distinct binder. */
      method apply<'method>() i32 {
        var first: <'owner>() => i32 = () => i32 { return 1; };
        var second: <'method>() => i32 = () => i32 { return 2; };
        var receiver: <'this>() => i32 = () => i32 { return 3; };
        return first() + second() + receiver();
      }
    }
  )",
          true);
  const auto generic = context.lookupGenericClass("Box");
  ASSERT_TRUE(generic);
  const auto instance = analyzer.generics().instantiateGenericClass(
      analyzer, generic, {Types::Int32()});
  EXPECT_EQ(analyzer.generics().analyzeQueuedSpecializationBatch(analyzer), 1u);
  const auto method = instance->getMethod("apply")->declarationId;
  EXPECT_TRUE(analyzer.analysisResult().hasCheckedBody(method));
  const auto& ownerRecord = results->declarationRegistry.getDeclarationRecord(
      instance->getDeclarationId());
  ASSERT_EQ(ownerRecord.getLifetimeParameters().size(), 1u);
  const auto selected =
      results->getDeclarationParameterScope(method)->findLifetime("owner");
  ASSERT_TRUE(selected);
  EXPECT_EQ(selected->parameter, ownerRecord.getLifetimeParameters()[0]);
  EXPECT_FALSE(context.currentScope().findLifetime("owner"));
  EXPECT_FALSE(context.currentScope().findLifetime("this"));
}

/** A requester's lifetime cannot make an invalid template body valid. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsRequesterBodyLifetime) {
  prepare(R"(
    /** Has no declaration for the lifetime used in its body. */
    function invalid<T>() i32 {
      var callback: <'caller>() => i32 = () => i32 { return 1; };
      return callback();
    }
  )",
          true);
  analyzer.generics().instantiateGenericFunction(
      analyzer, context.lookupGenericFunction("invalid"), {Types::Int32()});
  AnalysisContext::ScopeSwitchGuard caller(context, &context.currentScope());
  enterCallerParameterScope();
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      analyzer.generics().analyzeQueuedSpecializationBatch(analyzer),
      "undeclared lifetime 'caller");
  EXPECT_TRUE(context.currentScope().findLifetime("caller"));
  EXPECT_TRUE(context.currentScope().findLifetime("this"));
}

/** A free specialization cannot borrow the draining caller's receiver lifetime.
 */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsRequesterReceiverLifetime) {
  prepare(R"(
    /** Has no receiver even when requested from a method. */
    function invalid<T>() i32 {
      var callback: <'this>() => i32 = () => i32 { return 1; };
      return callback();
    }
  )",
          true);
  function("invalid");
  AnalysisContext::ScopeSwitchGuard caller(context, &context.currentScope());
  enterCallerParameterScope();
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      analyzer.generics().analyzeQueuedSpecializationBatch(analyzer),
      "the 'this lifetime is only usable inside class and interface members");
  EXPECT_TRUE(context.currentScope().findLifetime("this"));
}

/** Generated interface defaults retain their enclosing lifetime environment. */
TEST_F(TypeAnalysis_SpecializationBodies, RestoresInterfaceDefaultLifetimes) {
  prepare(R"(
    /** Declares a lifetime used only inside its default method. */
    interface Provider<'owner, T> {
      /** Sees interface and method binders after deferred scheduling. */
      method value<'method>() i32 {
        var first: <'owner>() => i32 = () => i32 { return 1; };
        var second: <'method>() => i32 = () => i32 { return 2; };
        return first() + second();
      }
    }
  )",
          true);
  const auto generic = context.lookupGenericInterface("Provider");
  ASSERT_TRUE(generic);
  analyzer.generics().instantiateGenericInterface(analyzer, generic,
                                                  {Types::Int32()});
  EXPECT_EQ(analyzer.generics().analyzeQueuedSpecializationBatch(analyzer), 1u);
  EXPECT_FALSE(context.currentScope().findLifetime("owner"));
  EXPECT_FALSE(context.currentScope().findLifetime("this"));
}

/** Reusing a collected interface claims its generated default bodies as well.
 */
TEST_F(TypeAnalysis_SpecializationBodies, ClaimsCollectedInterfaceDefaults) {
  prepare(R"(
    /** Supplies a generated body distinct from the interface contract itself. */
    interface Provider<T> {
      /** Must remain with the first body requester. */
      method value() i32 { return 7; }
    }
  )");
  auto& generics = analyzer.generics();
  const auto generic = context.lookupGenericInterface("Provider");
  ASSERT_TRUE(generic);
  std::shared_ptr<sun::types::InterfaceType> collected;
  {
    AnalysisContext::CollectDeclarationsGuard collection(context);
    collected = generics.instantiateGenericInterface(analyzer, generic,
                                                     {Types::Int32()});
  }
  SemanticAnalyzer requesterB{results};
  SemanticAnalyzer requesterC{results};
  EXPECT_EQ(generics.instantiateGenericInterface(requesterB, generic,
                                                 {Types::Int32()}),
            collected);
  EXPECT_EQ(generics.instantiateGenericInterface(requesterC, generic,
                                                 {Types::Int32()}),
            collected);
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(requesterC), 0u);
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(analyzer), 0u);
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(requesterB), 1u);
  EXPECT_FALSE(generics.hasQueuedSpecializations());
}

/** A creator's failed body invalidates reuse and other requesters' pending
 * work. */
TEST_F(TypeAnalysis_SpecializationBodies, RetainsBodyFailureAcrossRequesters) {
  prepare(R"(
    /** Publishes a valid contract before a generated default body fails. */
    interface Broken<T> {
      /** Fails only when the requesting analyzer checks its body. */
      method value() i32 { return missing; }
    }
    /** Belongs to another requester when the first body fails. */
    function waiting<T>() i32 { return 1; }
  )");
  auto& generics = analyzer.generics();
  const auto brokenTemplate = context.lookupGenericInterface("Broken");
  ASSERT_TRUE(brokenTemplate);
  const auto waitingTemplate = context.lookupGenericFunction("waiting");
  SemanticAnalyzer requesterB{results};
  SemanticAnalyzer requesterC{results};
  const auto broken = generics.instantiateGenericInterface(
      requesterB, brokenTemplate, {Types::Int32()});
  ASSERT_TRUE(broken);
  EXPECT_EQ(generics.instantiateGenericInterface(requesterC, brokenTemplate,
                                                 {Types::Int32()}),
            broken);
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(requesterC), 0u);
  ASSERT_TRUE(generics.instantiateGenericFunction(requesterC, waitingTemplate,
                                                  {Types::Int32()}));
  std::exception_ptr failure;
  try {
    generics.analyzeQueuedSpecializationBatch(requesterB);
    FAIL() << "The creator must diagnose the invalid body";
  } catch (const sun::support::SunError&) {
    failure = std::current_exception();
  }
  ASSERT_NE(failure, nullptr);
  try {
    generics.instantiateGenericInterface(requesterC, brokenTemplate,
                                         {Types::Int32()});
    FAIL() << "A cached interface must retain its default body's failure";
  } catch (const sun::support::SunError&) {
    EXPECT_EQ(std::current_exception(), failure);
  }
  try {
    generics.instantiateGenericFunction(requesterC, waitingTemplate,
                                        {Types::Int32()});
    FAIL() << "Cancelled work must retain the original failure";
  } catch (const sun::support::SunError&) {
    EXPECT_EQ(std::current_exception(), failure);
  }
  EXPECT_FALSE(generics.hasQueuedSpecializations());
}

/** The first body requester keeps collected and recursively discovered work. */
TEST_F(TypeAnalysis_SpecializationBodies, DefersDiscoveredBodiesToNextBatch) {
  prepare(R"(
    /** Discovers the second specialization while checking its body. */
    function first<T>() i32 { return second<T>(); }
    /** Reuses the first contract without queuing it again. */
    function second<T>() i32 { return first<T>(); }
  )",
          true);
  auto& generics = analyzer.generics();
  DeclarationId first;
  {
    AnalysisContext::CollectDeclarationsGuard collection(context);
    first = function("first");
  }
  SemanticAnalyzer requester{results};
  requester.analysisResult().setRecordingEnabled(true);
  ASSERT_EQ(
      generics.instantiateGenericFunction(
          requester, context.lookupGenericFunction("first"), {Types::Int32()}),
      first);
  const auto module =
      results->declarationRegistry.getDeclarationRecord(first).module;
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(analyzer), 0u);
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(requester, module), 1u);
  EXPECT_TRUE(requester.analysisResult().hasCheckedBody(first));
  const auto instances =
      generics.getFunctionInstances(context.lookupGenericFunction("second"));
  ASSERT_EQ(instances.size(), 1u);
  const auto second = instances.begin()->first;
  EXPECT_FALSE(requester.analysisResult().hasCheckedBody(second));

  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(analyzer), 0u);
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(requester, module), 1u);
  EXPECT_TRUE(requester.analysisResult().hasCheckedBody(second));
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(requester, module), 0u);
  EXPECT_FALSE(generics.hasQueuedSpecializations());
}

/** A discovered invalid body fails its own batch after the caller is complete. */
TEST_F(TypeAnalysis_SpecializationBodies, DefersDiscoveredFailureToNextBatch) {
  prepare(R"(
    /** Uses the valid signature of a specialization with an invalid body. */
    function first<T>() i32 { return broken<T>(); }
    /** Reports an error only when its queued body is checked. */
    function broken<T>() i32 { return missing; }
  )",
          true);
  auto& generics = analyzer.generics();
  const auto first = function("first");
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(analyzer), 1u);
  EXPECT_TRUE(analyzer.analysisResult().hasCheckedBody(first));
  const auto instances =
      generics.getFunctionInstances(context.lookupGenericFunction("broken"));
  ASSERT_EQ(instances.size(), 1u);
  const auto broken = instances.begin()->first;
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(broken));
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      generics.analyzeQueuedSpecializationBatch(analyzer), "missing");
  EXPECT_FALSE(generics.hasQueuedSpecializations());
  EXPECT_SUN_ERROR_WITH_MESSAGE(function("broken"), "missing");
  EXPECT_TRUE(analyzer.analysisResult().hasCheckedBody(first));
}

/** Module batches leave newly discovered foreign work for the next dispatch. */
TEST_F(TypeAnalysis_SpecializationBodies, BatchesBodiesByDefinitionModule) {
  prepare(R"(
    module caller {
      /** Requests a specialization owned by another logical module. */
      public function first<T>() i32 { return library.second<T>(); }
    }
    module library {
      /** Reuses the caller's prepared contract without requeuing its body. */
      public function second<T>() i32 { return caller.first<T>(); }
    }
  )");
  DeclarationId first;
  {
    AnalysisContext::ScopeSwitchGuard scope(context,
                                          context.lookupModuleScope("caller"));
    first = function("first");
  }
  auto& generics = analyzer.generics();
  const auto callerModule =
      results->declarationRegistry.getDeclarationRecord(first).module;
  ASSERT_TRUE(callerModule);
  const auto initialModules = generics.getQueuedSpecializationModules();
  EXPECT_EQ(initialModules, (std::vector<DeclarationId>{callerModule}));
  EXPECT_EQ(
      generics.analyzeQueuedSpecializationBatch(analyzer, callerModule), 1u);
  const auto remainingModules = generics.getQueuedSpecializationModules();
  ASSERT_EQ(remainingModules.size(), 1u);
  EXPECT_NE(remainingModules.front(), callerModule);
  EXPECT_EQ(initialModules, (std::vector<DeclarationId>{callerModule}));

  // Repeating a completed module cannot consume another module's queued work.
  EXPECT_EQ(
      generics.analyzeQueuedSpecializationBatch(analyzer, callerModule), 0u);
  EXPECT_EQ(generics.getQueuedSpecializationModules(), remainingModules);
  EXPECT_EQ(generics.analyzeQueuedSpecializationBatch(
                analyzer, remainingModules.front()),
            1u);
  EXPECT_TRUE(generics.getQueuedSpecializationModules().empty());
}

/** Root and nested modules stay distinct while reopened fragments share work.
 */
TEST_F(TypeAnalysis_SpecializationBodies, GroupsReopenedModuleBodies) {
  prepare(R"(
    /** Supplies a specialization outside any explicit module. */
    function root<T>() i32 { return 0; }
    module library {
      /** Belongs to the first fragment. */
      function first<T>() i32 { return 1; }
      module nested {
        /** Belongs to its own logical module. */
        function inner<T>() i32 { return 2; }
      }
    }
    module library {
      /** Belongs to the reopened fragment. */
      function second<T>() i32 { return 3; }
    }
  )");
  const auto root = function("root");
  DeclarationId first;
  DeclarationId second;
  DeclarationId inner;
  {
    AnalysisContext::ScopeSwitchGuard scope(context,
                                          context.lookupModuleScope("library"));
    first = function("first");
    second = function("second");
    AnalysisContext::ScopeSwitchGuard nestedScope(
        context, context.lookupModuleScope("nested"));
    inner = function("inner");
  }
  const auto& declarations = results->declarationRegistry;
  const auto rootModule = declarations.getDeclarationRecord(root).module;
  const auto libraryModule = declarations.getDeclarationRecord(first).module;
  const auto nestedModule = declarations.getDeclarationRecord(inner).module;
  EXPECT_EQ(declarations.getDeclarationRecord(second).module, libraryModule);
  EXPECT_NE(rootModule, libraryModule);
  EXPECT_NE(nestedModule, libraryModule);
  auto& generics = analyzer.generics();
  ASSERT_EQ(generics.getQueuedSpecializationModules().size(), 3u);
  ASSERT_NO_THROW(
      generics.analyzeQueuedSpecializations(analyzer, libraryModule));
  EXPECT_EQ(generics.getQueuedSpecializationModules().size(), 2u);
  ASSERT_NO_THROW(generics.analyzeQueuedSpecializations(analyzer, rootModule));
  EXPECT_EQ(generics.getQueuedSpecializationModules(),
            (std::vector<DeclarationId>{nestedModule}));
  ASSERT_NO_THROW(generics.analyzeQueuedSpecializations(analyzer));
  EXPECT_FALSE(generics.hasQueuedSpecializations());
}

/** A failure follows request order and is retained for owned and pending work.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       PreservesBodyFailureAcrossModuleQueues) {
  prepare(R"(
    module earlier {
      /** Must inherit the failure from the body requested before it. */
      function bad<T>() i32 { return missingEarlier; }
    }
    module later {
      /** Adds work to the fresh pending queue before the next body fails. */
      function discover<T>() i32 { return next<T>(); }
      /** Remains pending when checking the original queue fails. */
      function next<T>() i32 { return 1; }
      /** Fails before the body in the earlier module. */
      function bad<T>() i32 { return missingLater; }
    }
  )");
  {
    AnalysisContext::ScopeSwitchGuard scope(context,
                                          context.lookupModuleScope("later"));
    function("discover");
    function("bad");
  }
  {
    AnalysisContext::ScopeSwitchGuard scope(context,
                                          context.lookupModuleScope("earlier"));
    function("bad");
  }
  auto& generics = analyzer.generics();
  ASSERT_EQ(generics.getQueuedSpecializationModules().size(), 2u);
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      generics.analyzeQueuedSpecializationBatch(analyzer), "missingLater");
  EXPECT_TRUE(generics.getQueuedSpecializationModules().empty());
  {
    AnalysisContext::ScopeSwitchGuard scope(context,
                                          context.lookupModuleScope("later"));
    EXPECT_SUN_ERROR_WITH_MESSAGE(function("next"), "missingLater");
  }
  AnalysisContext::ScopeSwitchGuard scope(context,
                                        context.lookupModuleScope("earlier"));
  EXPECT_SUN_ERROR_WITH_MESSAGE(function("bad"), "missingLater");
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
  ASSERT_NO_THROW(analyzer.generics().instantiateGenericClass(
      analyzer, "Box", {Types::Int32()}));
  EXPECT_THROW(analyzer.generics().analyzeQueuedSpecializations(analyzer),
               sun::support::SunError);
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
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
  EXPECT_TRUE(analyzer.generics().hasQueuedSpecializations());
  EXPECT_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')),
      sun::support::SunError);
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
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
  const auto generic = context.lookupGenericClass("Box");
  ASSERT_TRUE(generic);
  const auto* syntax =
      results->getDeclarationSyntax<sun::ast::ClassDefinitionAST>(generic);
  ASSERT_NE(syntax, nullptr);
  auto parameter = sun::semantic_analysis::makeTypeParameter(
      syntax->getTypeParameters()[0], results->declarationRegistry,
      results->declarationRegistry.getDeclarationRecord(generic)
          .getTypeParameters()[0]);
  ASSERT_NO_THROW(analyzer.generics().instantiateGenericClass(analyzer, generic,
                                                              {parameter}));
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());

  PersistentDeclarationId::assignOriginals(*tree, results->declarationRegistry,
                                           std::string(64, 'a'));
  auto& ast = const_cast<sun::ast::ClassDefinitionAST&>(*syntax);
  ast.setPrecompiled(true);
  ast.addCompiledSpecialization(
      PersistentDeclarationId::specialization(
          PersistentDeclarationId::fromDeclaration(
              results->declarationRegistry.getDeclarationId(ast),
              results->declarationRegistry),
          {PersistentTypeId::primitive("i32")})
          .encoding());
  ASSERT_NO_THROW(analyzer.generics().instantiateGenericClass(
      analyzer, generic, {Types::Int32()}));
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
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
  ASSERT_NO_THROW(analyzer.generics().analyzeQueuedSpecializations(analyzer));
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
  function("finish");
  auto box = analyzer.generics().instantiateGenericClass(analyzer, "Box",
                                                         {Types::Int32()});
  auto method = analyzer.generics().instantiateGenericMethod(
      analyzer, box, "answer", {Types::Int32()});
  ASSERT_TRUE(method);
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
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
  const auto box = context.lookupGenericClass("Box");
  const auto* syntax =
      results->getDeclarationSyntax<sun::ast::ClassDefinitionAST>(box);
  ASSERT_NE(syntax, nullptr);
  auto parameter = sun::semantic_analysis::makeTypeParameter(
      syntax->getTypeParameters()[0], results->declarationRegistry,
      results->declarationRegistry.getDeclarationRecord(box)
          .getTypeParameters()[0]);
  auto callable = analyzer.generics().instantiateGenericFunction(
      analyzer, context.lookupGenericFunction("identity"), {parameter});
  EXPECT_FALSE(callable);
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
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
  analyzer.generics().instantiateGenericMethod(
      analyzer, context.lookupClass("Owner"), "call", {Types::Int32()});
  EXPECT_THROW(analyzer.generics().analyzeQueuedSpecializations(analyzer),
               sun::support::SunError);
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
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
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
  EXPECT_EQ(analyzer.phase(), SemanticAnalysisPhase::OutsideProgramAnalysis);
}

/** A failed body restores phase state and closes its timing records. */
TEST_F(TypeAnalysis_SpecializationBodies, FailedBodyRestoresPhaseAndTiming) {
  parse(R"(
    /** Fails after preparation has completed. */
    function invalid() i32 { return missing; }
  )");
  sun::support::TimingSession session(true, false);
  EXPECT_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')),
      sun::support::SunError);
  EXPECT_EQ(analyzer.phase(), SemanticAnalysisPhase::OutsideProgramAnalysis);
  bool foundBodies = false;
  for (const auto& record : session.records()) {
    EXPECT_GE(record.end, record.start);
    foundBodies |=
        record.stage == &sun::support::timing_stages::SemanticAnalyzeBodies;
    EXPECT_NE(record.stage,
              &sun::support::timing_stages::SemanticFinishAnalysis);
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
    ASSERT_NO_THROW(
        sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
  }
  namespace stages = sun::support::timing_stages;
  const std::vector<const stages::StageDefinition*> expected{
      &stages::SemanticImportMoonLibraries,
      &stages::SemanticRegisterDeclarations,
      &stages::SemanticBindUsingStatements,
      &stages::SemanticMergePartialClasses,
      &stages::SemanticCollectDeclarations,
      &stages::SemanticEvaluateConstants,
      &stages::SemanticAnalyzeBodies,
      &stages::SemanticCheckLibraryAssertions,
      &stages::SemanticFinishAnalysis};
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
    if (record.stage == &stages::SemanticAnalyzeBodies) {
      bodies = record.stageId;
    }
    if (record.stage == &stages::SemanticAnalyzeSpecializationBodies) {
      ASSERT_NE(bodies, 0);
      EXPECT_EQ(record.parentStageId, bodies);
      ++drains;
    }
  }
  EXPECT_EQ(actual, expected);
  EXPECT_GT(drains, 0u);
}

/** Completed constants remain reusable after the producer clears its facts. */
TEST_F(TypeAnalysis_SpecializationBodies, WorkersReuseCompletedConstants) {
  parse(R"(
    /** Computes the global constant's value. */
    function calculate() i32 { return 42; }
    const answer: i32 = calculate();
  )");
  AnalysisContext consumer(results);
  sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f'));
  const auto& global =
      static_cast<const sun::ast::VariableCreationAST&>(*tree->getBody()[1]);
  const auto* cached = consumer.analysisSession().getGlobalInitializer(global);
  ASSERT_NE(cached, nullptr);
  EXPECT_EQ(cached, context.analysisSession().getGlobalInitializer(global));
  ASSERT_EQ(cached->kind, constants::GlobalInitKind::Image);
  ASSERT_TRUE(cached->value);
  context.expressionFacts().clearTree(*tree);
  EXPECT_FALSE(consumer.expressionFacts().get(global));

  constants::ConstantEvaluator evaluator(consumer);
  EXPECT_EQ(&evaluator.evaluateGlobalInitializer(global), cached);
}

/** Preparation returns a const interface before an ordinary body can fail. */
TEST_F(TypeAnalysis_SpecializationBodies,
       PreparationReturnsInterfaceBeforeCheckingOrdinaryBodies) {
  parse(R"(
    /** Its signature is valid but its body is intentionally invalid. */
    function invalid() i32 { return missing; }
  )");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  static_assert(std::is_same_v<typename decltype(prepared)::element_type,
                               const AnalysisSession>);
  ASSERT_TRUE(prepared->isDeclarationPreparationFinished());
  const auto& function =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody()[0]);
  const auto id = prepared->declarationRegistry.getDeclarationId(function);
  EXPECT_EQ(prepared->declarationRegistry.getDeclarationState(id),
            DeclarationState::Declared);
  EXPECT_FALSE(context.expressionFacts().get(*function.getBody().getBody()[0]));
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(id));

  auto outcome =
      analyzer.analyzeModule(*prepared, AnalysisSession::getGlobalModuleId());
  ASSERT_FALSE(outcome.hasSucceeded());
  ASSERT_TRUE(outcome.error);
  EXPECT_NE(outcome.error->getMessage().find("missing"), std::string::npos);
  EXPECT_NE(outcome.partial, nullptr);
  EXPECT_FALSE(analyzer.analysisResult().isRecordingEnabled());
  EXPECT_EQ(analyzer.phase(), SemanticAnalysisPhase::OutsideProgramAnalysis);
}

/** A prerequisite body retains its exact operations across the driver handoff.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       PreparedProgramReusesPrerequisiteBody) {
  parse(R"(
    /** Supplies a dimension required during interface construction. */
    function size() i64 { return 2; }
    const count: i64 = size();
    declare Pair = array<i32, count>;
    var values: Pair = [3, 4];
  )");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  const auto& function =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody()[0]);
  ASSERT_TRUE(analyzer.hasPrerequisiteBody(function));
  const auto id = prepared->declarationRegistry.getDeclarationId(function);
  ASSERT_TRUE(analyzer.analysisResult().hasCheckedBody(id));
  const auto* prerequisite = &analyzer.analysisResult().operations.at(
      function.getBody().getBody().front().get());
  analyzer.analyzeModule(*prepared, AnalysisSession::getGlobalModuleId())
      .takeResult();
  const auto checked = analyzer.finishProgram(*prepared).takeResult();
  const auto output = program::SemanticUnitBuilder::build(*checked);
  EXPECT_EQ(&checked->operations.at(function.getBody().getBody().front().get()),
            prerequisite);
  EXPECT_TRUE(output->getCallableBody(id));
}

/** Preparation computes constants even when no declaration contract needs them. */
TEST_F(TypeAnalysis_SpecializationBodies,
       PreparationEvaluatesConstantsWithoutContractDependencies) {
  parse(R"(
    module Values {
      const count: i64 = size();
      /** Called only by an initializer, with a forward dependency. */
      function size() i64 { return base + 1; }
      const base: i64 = 3;
      /** Ordinary module analysis still owns this body. */
      function unrelated() i64 { return 9; }
    }
  )");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  const auto& module =
      static_cast<const sun::ast::ModuleAST&>(*tree->getBody()[0]);
  const auto& declarations = module.getBody().getBody();
  const auto* decision = prepared->getGlobalInitializer(*declarations[0]);
  ASSERT_NE(decision, nullptr);
  ASSERT_EQ(decision->kind, constants::GlobalInitKind::Image);
  ASSERT_TRUE(decision->value);
  EXPECT_EQ(decision->value->getInteger().getSExtValue(), 4);
  const auto& function =
      static_cast<const sun::ast::FunctionAST&>(*declarations[1]);
  const auto id = prepared->declarationRegistry.getDeclarationId(function);
  ASSERT_TRUE(analyzer.analysisResult().hasCheckedBody(id));
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(
      prepared->declarationRegistry.getDeclarationId(*declarations[3])));
}

/** A runtime-dependent constant retains its startup decision through the join. */
TEST_F(TypeAnalysis_SpecializationBodies,
       PreparationRetainsRuntimeInitialization) {
  parse(R"(
    var input: i32 = 7;
    /** Reading mutable storage cannot produce a compile-time constant. */
    function readInput() i32 { return input; }
    const result: i32 = readInput();
  )");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  const auto& plan = analyzer.analysisResult().globals;
  ASSERT_EQ(plan.size(), 2u);
  EXPECT_EQ(plan[0].first, tree->getBody()[0].get());
  EXPECT_EQ(plan[1].first, tree->getBody()[2].get());
  EXPECT_EQ(plan[0].second.kind, constants::GlobalInitKind::Image);
  EXPECT_EQ(plan[1].second.kind, constants::GlobalInitKind::Startup);
  EXPECT_FALSE(plan[1].second.value);
  EXPECT_TRUE(plan[1].second.reason);
  analyzer.analyzeModule(*prepared, AnalysisSession::getGlobalModuleId())
      .takeResult();
  const auto checked = analyzer.finishProgram(*prepared).takeResult();
  ASSERT_EQ(checked->globals.size(), 2u);
  EXPECT_EQ(checked->globals[0].first, tree->getBody()[0].get());
  EXPECT_EQ(checked->globals[1].first, tree->getBody()[2].get());
  const auto output = program::SemanticUnitBuilder::build(*checked);
  const auto id = prepared->declarationRegistry.getDeclarationId(
      *tree->getBody()[2]);
  EXPECT_TRUE(output->getGlobalInitializer(id));
}

/** Planning requires an evaluated result even for a simple literal. */
TEST_F(TypeAnalysis_SpecializationBodies,
       InitializationPlanRequiresCompletedResults) {
  prepare("const value: i32 = 1;");
  auto& global = *tree->getBody()[0];
  analyzer.analyzeExpr(global);
  const passes::GlobalInitializationPlanningPass planning(
      *results, context.expressionFacts());
  EXPECT_SUN_ERROR_WITH_MESSAGE(planning.run(*tree),
                               "Missing completed global initialization result");
  EXPECT_EQ(results->getGlobalInitializer(global), nullptr);
}

/** Invalid runtime initialization order fails before module analysis begins. */
TEST_F(TypeAnalysis_SpecializationBodies,
       PreparationRejectsInvalidStartupOrder) {
  parse(R"(
    var input: i32 = 7;
    var first: i32 = second;
    var second: i32 = readInput();
    /** Reading mutable storage requires runtime initialization. */
    function readInput() i32 { return input; }
  )");
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult(),
      "'first' is initialized before 'second'");
  EXPECT_FALSE(results->isDeclarationPreparationFinished());
}

/** Completion detects lost initialization work instead of rebuilding the plan. */
TEST_F(TypeAnalysis_SpecializationBodies,
       CompletionRequiresPreparedInitializationPlan) {
  parse("const value: i32 = 7;");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  analyzer.analyzeModule(*prepared, AnalysisSession::getGlobalModuleId())
      .takeResult();
  analyzer.analysisResult().globals.clear();
  auto outcome = analyzer.finishProgram(*prepared);
  ASSERT_FALSE(outcome.hasSucceeded());
  ASSERT_TRUE(outcome.error);
  EXPECT_NE(outcome.error->getMessage().find(
                "Global initializer was not included in preparation"),
            std::string::npos);
  EXPECT_FALSE(outcome.result);
  ASSERT_TRUE(outcome.partial);
  EXPECT_FALSE(outcome.partial->complete);
  EXPECT_NO_THROW(
      program::SemanticUnitBuilder::buildSnapshot(*outcome.partial));
}

/** Passing another session's interface does not consume valid prepared work. */
TEST_F(TypeAnalysis_SpecializationBodies,
       PreparedProgramRejectsForeignInterface) {
  parse(R"(
    /** Supplies a valid body for the intended session. */
    function value() i32 { return 7; }
  )");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  AnalysisSession unrelated;
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      analyzer.analyzeModule(unrelated, AnalysisSession::getGlobalModuleId())
          .takeResult(),
      "another analysis session");
  EXPECT_NO_THROW(
      analyzer.analyzeModule(*prepared, AnalysisSession::getGlobalModuleId())
          .takeResult());
  EXPECT_NO_THROW(analyzer.finishProgram(*prepared).takeResult());
}

/** A downstream entry point cannot silently perform interface preparation. */
TEST_F(TypeAnalysis_SpecializationBodies,
       PreparedProgramRejectsUnpreparedInterface) {
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      analyzer.analyzeModule(*results, AnalysisSession::getGlobalModuleId())
          .takeResult(),
      "unconsumed prepared program interface");
  EXPECT_FALSE(results->isDeclarationPreparationFinished());
  EXPECT_FALSE(analyzer.analysisResult().isRecordingEnabled());
}

/** Publication consumes the serial analyzer's retained construction exactly
 * once.
 */
TEST_F(TypeAnalysis_SpecializationBodies, FinishConsumesPreparedProgram) {
  parse(R"(
    /** Supplies a body to publish once. */
    function value() i32 { return 7; }
  )");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  analyzer.analyzeModule(*prepared, AnalysisSession::getGlobalModuleId())
      .takeResult();
  ASSERT_NO_THROW(analyzer.finishProgram(*prepared).takeResult());
  EXPECT_SUN_ERROR_WITH_MESSAGE(analyzer.finishProgram(*prepared).takeResult(),
                                "unconsumed prepared program interface");
}

/** Reopened fragments share a task while nested modules retain their own task.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       SourceModuleTasksGroupReopenedFragments) {
  parse(R"(
    module A { function first() i32 { return 1; }
      module Child { function child() i32 { return 2; } }
    }
    module A { function second() i32 { return 3; } }
    module B { function sibling() i32 { return 4; } }
  )");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  const auto& modules = prepared->getSourceModuleIds();
  ASSERT_EQ(modules.size(), 4u);
  EXPECT_EQ(modules.front(), AnalysisSession::getGlobalModuleId());
  EXPECT_EQ(prepared->getSourceModuleFragments(modules[1]).size(), 2u);
  for (const auto module : modules) {
    analyzer.analyzeModule(*prepared, module).takeResult();
  }
  EXPECT_NO_THROW(analyzer.finishProgram(*prepared).takeResult());
}

/** Checking a parent module does not check invalid bodies in its child. */
TEST_F(TypeAnalysis_SpecializationBodies,
       SourceModuleTaskExcludesNestedBodies) {
  parse(R"(
    module A { function valid() i32 { return 1; }
      module Child { function invalid() i32 { return missing; } }
    }
  )");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  const auto modules = prepared->getSourceModuleIds();
  ASSERT_EQ(modules.size(), 3u);
  EXPECT_NO_THROW(analyzer.analyzeModule(*prepared, modules[0]).takeResult());
  EXPECT_NO_THROW(analyzer.analyzeModule(*prepared, modules[1]).takeResult());
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      analyzer.analyzeModule(*prepared, modules[2]).takeResult(), "missing");
}

/** An incomplete finish leaves the remaining module available for analysis. */
TEST_F(TypeAnalysis_SpecializationBodies, FinishRequiresEverySourceModule) {
  parse("module A { function value() i32 { return 1; } }");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  const auto modules = prepared->getSourceModuleIds();
  analyzer.analyzeModule(*prepared, modules[0]).takeResult();
  EXPECT_SUN_ERROR_WITH_MESSAGE(analyzer.finishProgram(*prepared).takeResult(),
                                "every source module");
  analyzer.analyzeModule(*prepared, modules[1]).takeResult();
  EXPECT_NO_THROW(analyzer.finishProgram(*prepared).takeResult());
}

/** Rejecting a duplicate task preserves the completed body for publication. */
TEST_F(TypeAnalysis_SpecializationBodies, SourceModuleTaskRejectsDuplicate) {
  parse("function value() i32 { return 1; }");
  const auto prepared =
      analyzer.prepareAnalysisSession(*tree, std::string(64, 'f')).takeResult();
  const auto global = AnalysisSession::getGlobalModuleId();
  analyzer.analyzeModule(*prepared, global).takeResult();
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      analyzer.analyzeModule(*prepared, global).takeResult(),
      "already been analyzed");
  EXPECT_NO_THROW(analyzer.finishProgram(*prepared).takeResult());
}

/** Abandoning a prepared analyzer releases queued jobs while retaining its
 * handle.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       AbandonedPreparationDiscardsQueuedWork) {
  parse(R"(
    /** Its concrete method is queued while preparing the signature below. */
    class Box<T> {
      var value: T;
      /** Remains unchecked until the subsequent body stage. */
      method read() T { return this.value; }
    }
    /** Requests a concrete class while preparing its parameter contract. */
    function read(value: ref Box<i32>) i32 { return value.read(); }
  )");
  std::shared_ptr<const AnalysisSession> prepared;
  {
    SemanticAnalyzer producer{
        std::make_shared<sun::semantic_analysis::AnalysisSession>()};
    prepared = producer.prepareAnalysisSession(*tree, std::string(64, 'f'))
                   .takeResult();
    ASSERT_TRUE(prepared->specializer.hasQueuedSpecializations());
  }
  EXPECT_TRUE(prepared->isDeclarationPreparationFinished());
  EXPECT_FALSE(prepared->specializer.hasQueuedSpecializations());
}

/** Closing preparation prevents another analyzer from restarting source setup.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       RejectsInitialPreparationAfterSharedBoundary) {
  prepare(R"(
    /** Its signature is prepared without checking the body. */
    function value() i32 { return 7; }
  )",
          true);
  const auto& prepared = context.finishDeclarationPreparation();
  EXPECT_EQ(&prepared, results.get());
  ASSERT_TRUE(prepared.isDeclarationPreparationFinished());
  const auto count = prepared.declarationRegistry.getDeclarationCount();
  SemanticAnalyzer later(results);
  EXPECT_THROW(sun::test::analyzeAndBuild(later, *tree, std::string(64, 'f')),
               sun::support::SunError);
  EXPECT_FALSE(later.analysisResult().isRecordingEnabled());
  EXPECT_EQ(prepared.declarationRegistry.getDeclarationCount(), count);
}

/** Body-local closures and new specializations use late construction services.
 */
TEST_F(TypeAnalysis_SpecializationBodies,
       ConstructsLateDeclarationsAfterSharedBoundary) {
  prepare(R"(
    /** Supplies a specialization first requested during body checking. */
    function identity<T>(value: T) T { return value; }
    /** Introduces a closure and requests a concrete generic callable. */
    function value() i32 {
      var read = []() => i32 { return identity<i32>(7); };
      return read();
    }
  )",
          true);
  context.finishDeclarationPreparation();
  const auto before = results->declarationRegistry.getDeclarationCount();
  analyzer.analyzeExpr(*tree);
  analyzer.generics().analyzeQueuedSpecializations(analyzer);
  const auto program = sun::test::buildChecked(analyzer, *tree);
  ASSERT_TRUE(program);
  EXPECT_GT(results->declarationRegistry.getDeclarationCount(), before);
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
  const auto id =
      results->declarationRegistry.getDeclarationId(*tree->getBody()[1]);
  EXPECT_TRUE(program->getCallableBody(id));
}

/** Separate builders publish bodies while preserving prepared signatures. */
TEST_F(TypeAnalysis_SpecializationBodies,
       ModuleBuildersPublishIndependentBodies) {
  prepare(R"(
    /** Owns the first ordinary function. */
    module first {
      /** Return a value checked by the first worker. */
      function value(input: i32) i32 { return input + 11; }
    }
    /** Owns the second ordinary function. */
    module second {
      /** Return a value checked by the second worker. */
      function value(input: i32) i32 { return input + 22; }
    }
  )",
          true);
  SemanticAnalyzer first(results);
  SemanticAnalyzer second(results);
  static_assert(std::is_same_v<decltype(first.state().analysisSession()),
                               const AnalysisSession&>);
  EXPECT_EQ(&first.state().analysisSession(), results.get());
  EXPECT_EQ(&second.state().analysisSession(), results.get());
  results->finishDeclarationPreparation();
  auto& firstModule =
      static_cast<sun::ast::ModuleAST&>(*tree->getBody()[0]);
  auto& secondModule =
      static_cast<sun::ast::ModuleAST&>(*tree->getBody()[1]);
  auto& firstFunction =
      static_cast<sun::ast::FunctionAST&>(*firstModule.getBody().getBody()[0]);
  auto& secondFunction =
      static_cast<sun::ast::FunctionAST&>(*secondModule.getBody().getBody()[0]);
  auto* firstScope = &first.state().currentScope();
  auto* secondScope = &second.state().currentScope();

  auto& registry = results->declarationRegistry;
  const auto firstId = registry.getDeclarationId(firstFunction);
  const auto secondId = registry.getDeclarationId(secondFunction);
  const auto firstContract =
      registry.getDeclarationRecord<FunctionDeclarationRecord>(firstId);
  const auto secondContract =
      registry.getDeclarationRecord<FunctionDeclarationRecord>(secondId);
  first.analysisResult().setRecordingEnabled(true);
  second.analysisResult().setRecordingEnabled(true);

  first.analyzeExpr(firstModule);
  EXPECT_EQ(&first.state().currentScope(), firstScope);
  EXPECT_EQ(&second.state().currentScope(), secondScope);
  const auto& firstStatement = *firstFunction.getBody().getBody()[0];
  const auto& secondStatement = *secondFunction.getBody().getBody()[0];
  ASSERT_TRUE(first.state().expressionFacts().get(firstStatement));
  EXPECT_FALSE(second.state().expressionFacts().get(firstStatement));

  second.analyzeExpr(secondModule);
  EXPECT_EQ(&first.state().currentScope(), firstScope);
  EXPECT_EQ(&second.state().currentScope(), secondScope);
  ASSERT_TRUE(second.state().expressionFacts().get(secondStatement));
  EXPECT_FALSE(first.state().expressionFacts().get(secondStatement));

  EXPECT_FALSE(second.analysisResult().hasCheckedBody(firstId));
  EXPECT_FALSE(first.analysisResult().hasCheckedBody(secondId));
  const auto firstProgram =
      sun::test::buildChecked(first, firstModule.getBody());
  const auto secondProgram =
      sun::test::buildChecked(second, secondModule.getBody());
  EXPECT_TRUE(firstProgram->getCallableBody(firstId));
  EXPECT_TRUE(secondProgram->getCallableBody(secondId));
  for (const auto& [id, original] : {std::pair{firstId, &firstContract},
                                     std::pair{secondId, &secondContract}}) {
    const auto& prepared =
        registry.getDeclarationRecord<FunctionDeclarationRecord>(id);
    EXPECT_EQ(prepared.getType(), original->getType());
    EXPECT_EQ(prepared.getExternalSymbol(), original->getExternalSymbol());
    EXPECT_EQ(prepared.owner, original->owner);
    EXPECT_EQ(prepared.module, original->module);
    EXPECT_EQ(prepared.parameters, original->parameters);
    EXPECT_EQ(prepared.receiver, original->receiver);
  }

  first.state().expressionFacts().clearTree(firstFunction);
  EXPECT_FALSE(first.state().expressionFacts().get(firstStatement));
  EXPECT_TRUE(second.state().expressionFacts().get(secondStatement));
}

/** Module construction combines reopened fragments without nested definitions. */
TEST_F(TypeAnalysis_SpecializationBodies, BuildsLogicalModuleUnits) {
  parse(R"(
    /** Belongs to the global module. */
    function root() i32 { return 0; }
    /** Combines definitions from multiple fragments. */
    module A {
      /** Belongs to the first fragment. */
      function first() i32 { return 1; }
      /** Owns definitions independently of its parent. */
      module Child {
        /** Belongs to a separate nested module. */
        function child() i32 { return 2; }
      }
    }
    /** Reopens the same logical module. */
    module A {
      /** Belongs to the reopened fragment. */
      function second() i32 { return 3; }
    }
  )");
  const auto checked =
      analyzer.analyzeProgram(*tree, std::string(64, 'f')).takeResult();
  const auto& modules = checked->analysisSession().getSourceModuleIds();
  const std::vector<std::set<std::string>> expected = {
      {"root"}, {"first", "second"}, {"child"}};
  ASSERT_EQ(modules.size(), expected.size());
  for (size_t index = 0; index < modules.size(); ++index) {
    const auto unit = program::SemanticUnitBuilder::buildModule(
        *checked->extractModuleResult(modules[index]));
    std::set<std::string> functions;
    for (const auto id : unit->declarations().getDeclarationIds()) {
      const auto& record = unit->declarations().getDefinedRecord(id);
      if (record.getKind() == DeclarationKind::Function) {
        EXPECT_TRUE(unit->getCallableBody(id));
        functions.insert(record.name);
      }
    }
    EXPECT_EQ(functions, expected[index]);
    EXPECT_NO_THROW(sun::borrow_checker::BorrowChecker().check(*unit));
  }
}

/** Module decisions survive release of the aggregate and exclude other bodies. */
TEST_F(TypeAnalysis_SpecializationBodies, RetainsIndependentModuleDecisions) {
  parse(R"(
    /** Owns the retained function. */
    module A {
      /** Reads a contract from a different module. */
      function first() i32 {
        var value: i32 = B.second();
        var read = [const ref value]() => i32 { return value; };
        return read();
      }
    }
    /** Owns decisions that must not enter A's result. */
    module B {
      /** Supplies a callable dependency. */
      public function second() i32 { return 7; }
    }
  )");
  std::unique_ptr<const ModuleAnalysisResult> retained;
  const sun::ast::ExprAST* excludedExpression = nullptr;
  DeclarationId firstId, secondId;
  {
    SemanticAnalyzer producer{
        std::make_shared<sun::semantic_analysis::AnalysisSession>()};
    const auto checked =
        producer.analyzeProgram(*tree, std::string(64, 'f')).takeResult();
    ASSERT_EQ(checked->functionOrder.size(), 2u);
    const auto* first = checked->functionOrder[0];
    const auto* second = checked->functionOrder[1];
    firstId = checked->declarationRegistry().getDeclarationId(*first);
    secondId = checked->declarationRegistry().getDeclarationId(*second);
    const auto& returned = static_cast<const sun::ast::ReturnExprAST&>(
        *second->getBody().getBody().front());
    excludedExpression = returned.getValue();
    ASSERT_TRUE(checked->facts.get(*excludedExpression));
    retained = checked->extractModuleResult(
        checked->analysisSession().getSourceModuleIds()[1]);
  }
  EXPECT_FALSE(retained->expressionFacts().get(*excludedExpression));
  const auto unit = program::SemanticUnitBuilder::buildModule(*retained);
  retained.reset();
  tree.reset();
  EXPECT_TRUE(unit->getCallableBody(firstId));
  EXPECT_FALSE(unit->getCallableBody(secondId));
  EXPECT_NO_THROW(sun::borrow_checker::BorrowChecker().check(*unit));
}

/** Module extraction cannot mistake an interrupted program for completed work. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsIncompleteModuleResults) {
  ProgramAnalysisResult checked(std::make_shared<AnalysisSession>());
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      checked.extractModuleResult(AnalysisSession::getGlobalModuleId()),
      "completed program analysis");
}

/** Cross-module calls retain signatures after all frontend storage is released. */
TEST_F(TypeAnalysis_SpecializationBodies, ModuleUnitsRetainMutualCallContracts) {
  parse(R"(
    /** Supplies one side of the mutual dependency. */
    module A {
      /** Calls a function whose body belongs to B. */
      public function first(value: i32) i32 { return B.second(value); }
    }
    /** Supplies the other side of the mutual dependency. */
    module B {
      /** Calls a function whose body belongs to A. */
      public function second(value: i32) i32 { return A.first(value); }
    }
  )");
  std::unique_ptr<const program::SemanticUnit> firstUnit, secondUnit;
  DeclarationId firstId, secondId;
  std::weak_ptr<const AnalysisSession> interface;
  {
    SemanticAnalyzer producer{
        std::make_shared<sun::semantic_analysis::AnalysisSession>()};
    const auto checked =
        producer.analyzeProgram(*tree, std::string(64, 'f')).takeResult();
    interface = checked->session;
    const auto& modules = checked->analysisSession().getSourceModuleIds();
    ASSERT_EQ(checked->functionOrder.size(), 2u);
    firstId = checked->declarationRegistry().getDeclarationId(
        *checked->functionOrder[0]);
    secondId = checked->declarationRegistry().getDeclarationId(
        *checked->functionOrder[1]);
    firstUnit = program::SemanticUnitBuilder::buildModule(
        *checked->extractModuleResult(modules[1]));
    secondUnit = program::SemanticUnitBuilder::buildModule(
        *checked->extractModuleResult(modules[2]));
    EXPECT_EQ(checked->declarationRegistry()
                  .getDeclarationRecord(firstId).definition,
              DefinitionKind::Executable);
    EXPECT_EQ(checked->declarationRegistry()
                  .getDeclarationRecord(secondId).definition,
              DefinitionKind::Executable);
  }
  tree.reset();
  EXPECT_TRUE(interface.expired());
  EXPECT_TRUE(firstUnit->getCallableBody(firstId));
  EXPECT_FALSE(firstUnit->getCallableBody(secondId));
  EXPECT_TRUE(secondUnit->getCallableBody(secondId));
  EXPECT_FALSE(secondUnit->getCallableBody(firstId));
  EXPECT_EQ(firstUnit->declarations().getDefinedRecord(secondId).definition,
            DefinitionKind::Imported);
  EXPECT_EQ(secondUnit->declarations().getDefinedRecord(firstId).definition,
            DefinitionKind::Imported);
  EXPECT_NO_THROW(sun::borrow_checker::BorrowChecker().check(*firstUnit));
  EXPECT_NO_THROW(sun::borrow_checker::BorrowChecker().check(*secondUnit));
}

/** Late specializations are defined in the origin module, not the caller's. */
TEST_F(TypeAnalysis_SpecializationBodies, ModuleUnitsOwnLateSpecializations) {
  parse(R"(
    /** Owns the generic function and its specializations. */
    module A {
      /** Specializations belong to A even when requested while checking B. */
      public function identity<T>(value: T) T { return value; }
    }
    /** Requests generated work after the origin module has been checked. */
    module B {
      /** Requests a specialization after A's source task finishes. */
      function use() i32 { return A.identity<i32>(3); }
    }
  )");
  const auto checked =
      analyzer.analyzeProgram(*tree, std::string(64, 'f')).takeResult();
  const auto& modules = checked->analysisSession().getSourceModuleIds();
  DeclarationId specialization;
  for (const auto* function : checked->functionOrder) {
    const auto id = checked->declarationRegistry().getDeclarationId(*function);
    const auto& record = checked->declarationRegistry().getDeclarationRecord(id);
    if (record.getSpecialization()) {
      specialization = id;
    }
  }
  ASSERT_TRUE(specialization);
  const auto origin = program::SemanticUnitBuilder::buildModule(
      *checked->extractModuleResult(modules[1]));
  const auto caller = program::SemanticUnitBuilder::buildModule(
      *checked->extractModuleResult(modules[2]));
  EXPECT_TRUE(origin->getCallableBody(specialization));
  EXPECT_FALSE(caller->getCallableBody(specialization));
  EXPECT_EQ(caller->declarations().getDefinedRecord(specialization).definition,
            DefinitionKind::Imported);
  EXPECT_NO_THROW(sun::borrow_checker::BorrowChecker().check(*origin));
  EXPECT_NO_THROW(sun::borrow_checker::BorrowChecker().check(*caller));
}

/** Module initializers preserve prepared order and borrow external globals. */
TEST_F(TypeAnalysis_SpecializationBodies, ModuleUnitsRetainOwnedInitializers) {
  parse(R"(
    /** Owns storage read by another module's initializer. */
    module A {
      public var input: i32 = 7;
    }
    /** Owns two ordered runtime initializers. */
    module B {
      var first: i32 = A.input;
      var second: i32 = first + 1;
    }
  )");
  const auto checked =
      analyzer.analyzeProgram(*tree, std::string(64, 'f')).takeResult();
  const auto& modules = checked->analysisSession().getSourceModuleIds();
  const std::vector<std::vector<std::string>> expected = {
      {}, {"input"}, {"first", "second"}};
  ASSERT_EQ(modules.size(), expected.size());
  for (size_t index = 0; index < modules.size(); ++index) {
    const auto unit = program::SemanticUnitBuilder::buildModule(
        *checked->extractModuleResult(modules[index]));
    std::vector<std::string> initializers;
    for (const auto& initialization : unit->initializationOrder()) {
      initializers.push_back(unit->declarations()
                                 .getDefinedRecord(initialization.declaration)
                                 .name);
    }
    EXPECT_EQ(initializers, expected[index]);
    EXPECT_NO_THROW(sun::borrow_checker::BorrowChecker().check(*unit));
  }
}

/** A module retains a dependency's nominal layout and method signatures. */
TEST_F(TypeAnalysis_SpecializationBodies, ModuleUnitsRetainNominalDependencies) {
  parse(R"(
    /** Owns the class implementation. */
    module A {
      /** Supplies a layout and callable contract used by B. */
      public class Box {
        var value: i32;
        /** Reads the stored value. */
        public method read() i32 { return this.value; }
      }
    }
    /** Uses the class through its prepared contract. */
    module B {
      /** Calls a method whose implementation remains in A. */
      function use(value: ref A.Box) i32 { return value.read(); }
    }
  )");
  const auto checked =
      analyzer.analyzeProgram(*tree, std::string(64, 'f')).takeResult();
  const auto& modules = checked->analysisSession().getSourceModuleIds();
  const auto unit = program::SemanticUnitBuilder::buildModule(
      *checked->extractModuleResult(modules[2]));
  for (const auto* function : checked->functionOrder) {
    const auto id = checked->declarationRegistry().getDeclarationId(*function);
    EXPECT_EQ(unit->declarations().contains(id) && bool(unit->getCallableBody(id)),
              checked->declarationRegistry().getDeclarationRecord(id).module ==
                  modules[2]);
  }
  EXPECT_NO_THROW(sun::borrow_checker::BorrowChecker().check(*unit));
}

/** Declaration collection rejects body entry before visiting its statements. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsFunctionBodyDuringCollection) {
  prepare(R"(
    /** Must remain untouched while declarations are being collected. */
    function invalid() i32 { return missing; }
  )");
  auto& function =
      static_cast<sun::ast::FunctionAST&>(*tree->getBody().front());
  auto* scope = &context.currentScope();
  {
    AnalysisContext::CollectDeclarationsGuard collection(context);
    try {
      analyzer.bodies().analyzeFunction(function);
      FAIL() << "Expected body entry to fail during declaration collection";
    } catch (const sun::support::SunError& error) {
      EXPECT_NE(std::string(error.what()).find("while collecting declarations"),
                std::string::npos);
    }
    EXPECT_EQ(&context.currentScope(), scope);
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
  AnalysisContext::CollectDeclarationsGuard collection(context);
  try {
    analyzer.generics().analyzeQueuedSpecializations(analyzer);
    FAIL() << "Expected the specialization drain to reject body entry";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what()).find("while collecting declarations"),
              std::string::npos);
  }
  EXPECT_FALSE(analyzer.generics().hasQueuedSpecializations());
  EXPECT_FALSE(context.expressionFacts().get(
      *results->getDeclarationSyntax<sun::ast::FunctionAST>(callable)
           ->getBody()
           .getBody()
           .front()));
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
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
}

/** The specialization handler accepts bodies during the normal drain. */
TEST_F(TypeAnalysis_SpecializationBodies, AllowsSpecializationInBodyPhase) {
  parse(R"(
    /** Supplies a template body and a concrete specialization body. */
    function specialized<T>() i32 { return 7; }
    /** Requests the concrete body while checking ordinary source. */
    function value() i32 { return specialized<i32>(); }
  )");
  ASSERT_NO_THROW(
      sun::test::analyzeAndBuild(analyzer, *tree, std::string(64, 'f')));
}

/** Lambda entry rejects declaration collection before creating a body scope. */
TEST_F(TypeAnalysis_SpecializationBodies, RejectsLambdaBodyDuringCollection) {
  sun::ast::LambdaAST lambda(
      std::make_unique<sun::ast::PrototypeAST>(
          "", std::vector<std::pair<std::string, sun::ast::TypeAnnotation>>{}),
      std::make_unique<sun::ast::BlockExprAST>());
  auto* scope = &context.currentScope();
  AnalysisContext::CollectDeclarationsGuard collection(context);
  try {
    analyzer.bodies().analyzeLambda(lambda);
    FAIL() << "Expected lambda entry to fail during declaration collection";
  } catch (const sun::support::SunError& error) {
    EXPECT_NE(std::string(error.what()).find("while collecting declarations"),
              std::string::npos);
  }
  EXPECT_EQ(&context.currentScope(), scope);
}

/** Invalid generic payloads are diagnosed after their constant dimensions
 * resolve. */
TEST_F(TypeAnalysis_SpecializationBodies, DefersGenericEnumPayloadDimensions) {
  prepare(R"(
    enum Packet<T> { Data(array<T, count>) }
    /** The body must remain unchecked while preparing its signature. */
    function packet() Packet<i32> { return missing; }
    const count: i64 = 2;
  )",
          true);
  const auto packetId =
      results->declarationRegistry.getDeclarationId(*tree->getBody()[1]);
  EXPECT_GT(analyzer.declarations().pendingDeclarationCount(), 0u);
  try {
    analyzer.declarations().resolvePendingDeclarations();
    FAIL() << "Array payloads must be rejected";
  } catch (const sun::support::SunError& error) {
    EXPECT_EQ(results->declarationRegistry.getDeclarationState(packetId),
              DeclarationState::Failed);
    EXPECT_NE(
        std::string(error.what()).find("unsupported type 'array<i32, 2>'"),
        std::string::npos);
  }
}

/** Reading a forward global completes and removes its pending type inference.
 */
TEST_F(TypeAnalysis_SpecializationBodies, RemovesForwardGlobalPrerequisite) {
  prepare(R"(
    const earlier = later;
    const later = 42;
  )",
          true);
  ASSERT_EQ(analyzer.declarations().pendingDeclarationCount(), 2u);
  ASSERT_NO_THROW(analyzer.declarations().resolvePendingDeclaration(
      results->declarationRegistry.getDeclarationId(*tree->getBody().front())));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
  EXPECT_NO_THROW(analyzer.declarations().resolvePendingDeclarations());
}

/** Repeated requests for a failed contract preserve its original exception. */
TEST_F(TypeAnalysis_SpecializationBodies, RetainsPendingDeclarationFailure) {
  prepare(R"(
    declare Values = array<i32, missing>;
  )",
          true);
  const auto& declaration = *tree->getBody().front();
  const auto id = results->declarationRegistry.getDeclarationId(declaration);
  std::exception_ptr originalFailure;
  try {
    analyzer.declarations().resolvePendingDeclarations();
    FAIL() << "An unknown array dimension must fail declaration resolution";
  } catch (const sun::support::SunError&) {
    originalFailure = std::current_exception();
  }
  ASSERT_NE(originalFailure, nullptr);
  ASSERT_EQ(results->declarationRegistry.getDeclarationState(id),
            DeclarationState::Failed);
  try {
    analyzer.declarations().resolvePendingDeclaration(id);
    FAIL() << "A failed declaration must not be retried";
  } catch (const sun::support::SunError&) {
    EXPECT_EQ(std::current_exception(), originalFailure);
  }
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
  try {
    analyzer.declarations().resolvePendingDeclarations();
    FAIL() << "Draining again must preserve a prior declaration failure";
  } catch (const sun::support::SunError&) {
    EXPECT_EQ(std::current_exception(), originalFailure);
  }
}

/** Immediate contract failures retain their state and original exception. */
TEST_F(TypeAnalysis_SpecializationBodies, RetainsImmediateDeclarationFailure) {
  std::exception_ptr originalFailure;
  try {
    prepare(R"(
      /** Its signature references an unknown type. */
      function value(input: Missing) i32 { return 7; }
    )",
            true);
    FAIL() << "An unknown parameter type must fail contract collection";
  } catch (const sun::support::SunError&) {
    originalFailure = std::current_exception();
  }
  ASSERT_NE(originalFailure, nullptr);
  const auto id =
      results->declarationRegistry.getDeclarationId(*tree->getBody().front());
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(id),
            DeclarationState::Failed);
  try {
    analyzer.declarations().collectDeclarations(*tree);
    FAIL() << "A failed declaration must not be retried";
  } catch (const sun::support::SunError&) {
    EXPECT_EQ(std::current_exception(), originalFailure);
  }
}

/** A queued specialization is declared before its body begins construction. */
TEST_F(TypeAnalysis_SpecializationBodies,
       SpecializationSignatureMarksDeclarationReady) {
  prepare(R"(
    /** Its invalid body must remain unchecked during signature preparation. */
    function value<T>() i32 { return missing; }
  )",
          true);
  const auto specialized = function("value");
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(specialized),
            DeclarationState::Declared);
}

/** Checking template syntax does not start constructing its semantic body. */
TEST_F(TypeAnalysis_SpecializationBodies,
       TemplateValidationPreservesDeclarationState) {
  prepare(R"(
    /** Its body can be checked before any concrete instance is requested. */
    function value<T>() i32 { return 7; }
  )",
          true);
  auto& function =
      static_cast<sun::ast::FunctionAST&>(*tree->getBody().front());
  const auto id = results->declarationRegistry.getDeclarationId(function);
  const auto state = results->declarationRegistry.getDeclarationState(id);
  ASSERT_NO_THROW(analyzer.analyzeTemplateBody(function));
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(id), state);
  EXPECT_TRUE(analyzer.analysisResult().isRecordingEnabled());
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(id));
}

/** A failed body leaves its declaration failed rather than still defining. */
TEST_F(TypeAnalysis_SpecializationBodies, RecordsFailedFunctionDefinition) {
  prepare(R"(
    /** Its signature is valid but its body references an unknown name. */
    function value() i32 { return missing; }
  )",
          true);
  auto& function =
      static_cast<sun::ast::FunctionAST&>(*tree->getBody().front());
  const auto id = results->declarationRegistry.getDeclarationId(function);
  ASSERT_EQ(results->declarationRegistry.getDeclarationState(id),
            DeclarationState::Declared);
  EXPECT_THROW(analyzer.analyzeExpr(function), sun::support::SunError);
  EXPECT_EQ(results->declarationRegistry.getDeclarationState(id),
            DeclarationState::Failed);
  EXPECT_FALSE(results->declarationRegistry.isDeclarationDeclared(id));
  ASSERT_TRUE(results->declarationRegistry.getDeclarationRecord(id).getType());
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      results->declarationRegistry.getDeclaredRecord(id), "previously failed");
  EXPECT_SUN_ERROR_WITH_MESSAGE(results->getCallableSignature(id),
                                "previously failed");
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      results->getCallableReturnType(
          results->declarationRegistry.getDeclarationId(function.getProto())),
      "previously failed");
}

/** An unnamed instantiation request can wait for a compile-time array size. */
TEST_F(TypeAnalysis_SpecializationBodies, DefersUnnamedTypeRequest) {
  prepare(R"(
    /** Its field type depends on a constant. */
    class Box<T> { public var values: array<T, count>; }
    declare Box<i32>;
    const count: i64 = 2;
  )",
          true);
  const auto id =
      results->declarationRegistry.getDeclarationId(*tree->getBody()[1]);
  ASSERT_GT(analyzer.declarations().pendingDeclarationCount(), 0u);
  EXPECT_FALSE(results->declarationRegistry.isDeclarationDeclared(id));
  ASSERT_NO_THROW(analyzer.declarations().resolvePendingDeclarations());
  EXPECT_TRUE(results->declarationRegistry.isDeclarationDeclared(id));
  EXPECT_EQ(analyzer.declarations().pendingDeclarationCount(), 0u);
}

/** Constraint failure retains the first request's identity and diagnostic. */
TEST_P(TypeAnalysis_SpecializationReservation,
       ReservesBeforeConstraintFailure) {
  prepare(GetParam());
  const auto source =
      results->declarationRegistry.getDeclarationId(*tree->getBody().front());
  auto& specializer = analyzer.generics();
  const SpecializationKey key{source, {}, {Types::Bool()}, std::nullopt};
  ASSERT_FALSE(specializer.findSpecialization(key));
  sun::ast::TypeAnnotation annotation("Constrained");
  annotation.typeArguments.push_back(
      std::make_unique<sun::ast::TypeAnnotation>("bool"));
  /** Resolve the written type through the selected nominal specialization path.
   */
  const auto request = [&] {
    analyzer.typeResolver().typeAnnotationToType(annotation);
  };
  EXPECT_SUN_ERROR_WITH_MESSAGE(request(), "does not satisfy constraint");
  DeclarationId reserved;
  for (const auto id : results->declarationRegistry.getDeclarationIds()) {
    if (specializer.getSpecialization(id) == key) {
      EXPECT_FALSE(reserved) << "A request must reserve only one local ID";
      reserved = id;
    }
  }
  ASSERT_TRUE(reserved);
  EXPECT_FALSE(specializer.isPreparing(reserved));
  EXPECT_FALSE(specializer.hasQueuedSpecializations());
  const auto count = results->declarationRegistry.size();
  EXPECT_SUN_ERROR_WITH_MESSAGE(request(), "does not satisfy constraint");
  EXPECT_SUN_ERROR_WITH_MESSAGE(specializer.reserveSpecialization(key),
                                "does not satisfy constraint");
  EXPECT_EQ(results->declarationRegistry.size(), count);
}

INSTANTIATE_TEST_SUITE_P(
    NominalKinds, TypeAnalysis_SpecializationReservation,
    ::testing::Values(
        R"(
          /** Rejects a nonnumeric argument before preparing members. */
          class Constrained<T: _Numeric> { var value: T; }
        )",
        R"(
          /** Rejects a nonnumeric argument before preparing requirements. */
          interface Constrained<T: _Numeric> { public var value: T; }
        )",
        R"(
          /** Rejects a nonnumeric argument before preparing payloads. */
          enum Constrained<T: _Numeric> { Some(T), None }
        )"));

/** Instance snapshots select retained syntax for one template. */
TEST_F(TypeAnalysis_SpecializationBodies, IndexesRetainedInstancesByTemplate) {
  prepare(R"(
    /** Supplies multiple callable instances. */
    function first<T>() i32 { return 1; }
    /** Supplies an unrelated callable instance. */
    function second<T>() i32 { return 2; }
  )");
  auto& specializer = results->specializer;
  const auto firstTemplate = context.lookupGenericFunction("first");
  const auto secondTemplate = context.lookupGenericFunction("second");
  ASSERT_TRUE(firstTemplate);
  ASSERT_TRUE(secondTemplate);
  const auto reserved = specializer.reserveSpecialization(
      {firstTemplate, {}, {Types::Int32()}, std::nullopt});
  EXPECT_TRUE(specializer.getFunctionInstances(firstTemplate).empty());

  const auto first = function("first");
  EXPECT_EQ(first, reserved);
  const auto snapshot = specializer.getFunctionInstances(firstTemplate);
  ASSERT_EQ(snapshot.size(), 1u);
  EXPECT_EQ(snapshot.at(first), specializer.getFunctionSyntax(first));
  const auto second = function("second");
  const auto wide = specializer.instantiateGenericFunction(
      analyzer, firstTemplate, {Types::Int64()});
  ASSERT_TRUE(wide);
  const auto functions = specializer.getFunctionInstances(firstTemplate);
  ASSERT_EQ(functions.size(), 2u);
  EXPECT_TRUE(functions.contains(first));
  EXPECT_TRUE(functions.contains(*wide));
  EXPECT_FALSE(functions.contains(second));
  EXPECT_EQ(snapshot.size(), 1u);
  EXPECT_EQ(specializer.getFunctionInstances(secondTemplate).size(), 1u);
  EXPECT_TRUE(specializer.getClassInstances(firstTemplate).empty());
  EXPECT_TRUE(specializer.getFunctionInstances({}).empty());
}

/** Concurrent requests share one reservation, AST, and set of members. */
TEST_F(TypeAnalysis_SpecializationBodies, ConcurrentRequestsShareClassSyntax) {
  prepare(R"(
    /** Supplies a generated field and method to check single construction. */
    class Box<T> {
      var value: T;
      /** Returns the stored value. */
      method read() T { return this.value; }
    }
  )");
  const auto generic = context.lookupGenericClass("Box");
  ASSERT_TRUE(generic);
  const auto argument = Types::Int32();
  const SpecializationKey key{generic, {}, {argument}, std::nullopt};
  constexpr size_t workerCount = 8;
  std::barrier start(static_cast<std::ptrdiff_t>(workerCount));
  std::vector<DeclarationId> ids(workerCount);
  std::vector<std::shared_ptr<sun::ast::ClassDefinitionAST>> syntax(
      workerCount);
  std::vector<std::exception_ptr> failures(workerCount);
  std::vector<std::jthread> workers;
  for (size_t i = 0; i < workerCount; ++i) {
    /** Request the same instance after all workers are ready. */
    workers.emplace_back([&, i] {
      start.arrive_and_wait();
      try {
        ids[i] = results->specializer.reserveSpecialization(key);
        const auto type = results->specializer.instantiateGenericClass(
            analyzer, generic, {argument});
        syntax[i] =
            results->specializer.getClassSyntax(type->getDeclarationId());
      } catch (...) {
        failures[i] = std::current_exception();
      }
    });
  }
  workers.clear();
  for (size_t i = 0; i < workerCount; ++i) {
    ASSERT_EQ(failures[i], nullptr);
    EXPECT_EQ(ids[i], ids.front());
    EXPECT_EQ(syntax[i], syntax.front());
  }
  ASSERT_NE(syntax.front(), nullptr);
  EXPECT_EQ(results->specializer.getClassInstances(generic).size(), 1u);
  EXPECT_EQ(results->declarationRegistry.getDeclarationId(*syntax.front()),
            ids.front());
  EXPECT_EQ(results->types->getClass(ids.front())->getFields().size(), 1u);
}

/** Failed specialization requests rethrow the original error to every worker.
 */
TEST_F(TypeAnalysis_SpecializationBodies, ConcurrentRequestsRetainBodyFailure) {
  prepare(R"(
    /** Its valid signature lets construction finish before body checking fails. */
    function broken<T>() i32 { return missing; }
  )",
          true);
  const auto generic = context.lookupGenericFunction("broken");
  const auto argument = Types::Int32();
  ASSERT_TRUE(results->specializer.instantiateGenericFunction(analyzer, generic,
                                                              {argument}));
  const auto instances = results->specializer.getFunctionInstances(generic);
  ASSERT_EQ(instances.size(), 1u);
  std::exception_ptr original;
  try {
    results->specializer.analyzeQueuedSpecializations(analyzer);
  } catch (const sun::support::SunError&) {
    original = std::current_exception();
  }
  ASSERT_NE(original, nullptr);
  EXPECT_EQ(results->specializer.getFunctionInstances(generic), instances);
  std::barrier start(2);
  std::vector<std::exception_ptr> failures(2);
  std::vector<std::jthread> workers;
  for (size_t i = 0; i < failures.size(); ++i) {
    /** Retry a failed specialization without restarting its construction. */
    workers.emplace_back([&, i] {
      start.arrive_and_wait();
      try {
        results->specializer.instantiateGenericFunction(analyzer, generic,
                                                        {argument});
      } catch (...) {
        failures[i] = std::current_exception();
      }
    });
  }
  workers.clear();
  for (const auto& failure : failures) {
    EXPECT_EQ(failure, original);
  }
  EXPECT_FALSE(results->specializer.hasQueuedSpecializations());
}

/** Checked decisions survive analyzer destruction and construction is
 * repeatable. */
TEST_F(TypeAnalysis_SpecializationBodies, ConstructAfterReleasingAnalyzer) {
  parse(R"(
    /** Supplies a checked function with parameter and local storage. */
    function identity(value: i32) i32 {
      var local: i32 = value;
      return local;
    }
  )");
  std::unique_ptr<const ProgramAnalysisResult> checked;
  {
    SemanticAnalyzer independent{
        std::make_shared<sun::semantic_analysis::AnalysisSession>()};
    checked =
        independent.analyzeProgram(*tree, std::string(64, 'f')).takeResult();
  }
  ASSERT_TRUE(checked->complete);
  const auto id =
      checked->declarationRegistry().getDeclarationId(*tree->getBody().front());
  const auto& contract =
      checked->declarationRegistry()
          .getDeclarationRecord<FunctionDeclarationRecord>(id);
  const auto parameters = contract.parameters;
  const auto signature = contract.type;
  const auto declarationCount = checked->declarationRegistry().size();
  const auto typeCount = checked->types().size();
  const auto first = program::SemanticUnitBuilder::build(*checked);
  const auto second = program::SemanticUnitBuilder::build(*checked);
  EXPECT_TRUE(first->getCallableBody(id));
  EXPECT_TRUE(second->getCallableBody(id));
  EXPECT_EQ(first->tree().size(), second->tree().size());
  EXPECT_EQ(checked->declarationRegistry().size(), declarationCount);
  EXPECT_EQ(checked->types().size(), typeCount);
  EXPECT_EQ(contract.parameters, parameters);
  EXPECT_EQ(contract.type, signature);
  EXPECT_TRUE(contract.origins.empty());
}

/** Requester draining leaves unclaimed work and another producer's claims
 * alone. */
TEST_F(TypeAnalysis_SpecializationBodies, DrainsOnlyRequesterClaims) {
  prepare(R"(
    /** Remains unclaimed after collection. */
    function pending<T>() i32 { return 1; }
    /** Belongs to the first requester. */
    function requested<T>() i32 { return 2; }
    /** Belongs to a different active requester. */
    function other<T>() i32 { return 3; }
  )",
          true);
  auto& generics = analyzer.generics();
  DeclarationId pending;
  {
    AnalysisContext::CollectDeclarationsGuard collection(context);
    pending = function("pending");
  }
  analyzer.analysisResult().setRecordingEnabled(true);
  const auto requested = function("requested");
  SemanticAnalyzer peer(results);
  peer.analysisResult().setRecordingEnabled(true);
  const auto other = generics.instantiateGenericFunction(
      peer, context.lookupGenericFunction("other"), {Types::Int32()});
  ASSERT_TRUE(other);
  generics.analyzeRequestedSpecializations(analyzer);
  EXPECT_TRUE(analyzer.analysisResult().hasCheckedBody(requested));
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(pending));
  EXPECT_FALSE(analyzer.analysisResult().hasCheckedBody(*other));
  EXPECT_FALSE(peer.analysisResult().hasCheckedBody(*other));
  generics.analyzeRequestedSpecializations(peer);
  EXPECT_TRUE(peer.analysisResult().hasCheckedBody(*other));
  EXPECT_FALSE(peer.analysisResult().hasCheckedBody(pending));
  EXPECT_TRUE(generics.hasQueuedSpecializations());
}
