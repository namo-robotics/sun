/** @file Checks preparation, module checking, and shared session lifetimes. */
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <sstream>
#include <string>

#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/function_ast.h"
#include "borrow_checker/borrow_checker.h"
#include "driver/execution_utils.h"
#include "parsing/lowering_pass.h"
#include "parsing/parser.h"
#include "semantic_analysis/analysis_session.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/module_analyzer.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/program_interface_preparer.h"
#include "semantic_analysis/semantic_analyzer.h"

/** Keeps source parsing local to the session ownership tests. */
namespace {
using namespace sun::semantic_analysis;

/** Parse and lower source retained through checking and construction.
 * @param source Source text for one isolated compilation.
 * @return Owned syntax with the normal lowering pass applied.
 */
std::unique_ptr<sun::ast::BlockExprAST> parseSource(const std::string& source) {
  std::istringstream input;
  sun::parsing::Parser parser(input);
  auto tree = parser.parseString(source);
  sun::parsing::LoweringPass().run(*tree);
  return tree;
}
}  // namespace

/** Frozen contracts exclude frontend aliases and survive late declarations. */
TEST(TypeAnalysis_AnalysisSession, PreparedInterfaceRemainsImmutable) {
  auto session = std::make_shared<AnalysisSession>();
  auto tree = parseSource(R"(
    /** Supplies a contract retained by the frozen interface. */
    function entry() i32 {
      var callback = (value: i32) => i32 { return value; };
      return callback(7);
    }
    /** Supplies a mutable frontend definition to exclude from the interface. */
    class Box { var value: i32; }
  )");
  const auto interface = ProgramInterfacePreparer(session)
                             .prepare(*tree, std::string(64, 'f'))
                             .takeResult();
  const auto& box =
      static_cast<const sun::ast::ClassDefinitionAST&>(*tree->getBody()[1]);
  const auto boxId = interface->declarations().getDeclarationId(box);
  EXPECT_FALSE(interface->declarations()
                   .getDeclarationRecord<ClassDeclarationRecord>(boxId)
                   .frontend);
  EXPECT_TRUE(session->declarationRegistry
                  .getDeclarationRecord<ClassDeclarationRecord>(boxId)
                  .frontend);
  const auto declarationCount = interface->declarations().getDeclarationCount();
  const auto typeCount = interface->getTypeCount();
  const auto id =
      interface->declarations().getDeclarationId(*tree->getBody()[0]);
  const auto initialState = interface->declarations().getDeclarationState(id);
  const auto initialType =
      interface->declarations().getDeclarationRecord(id).getType();
  for (const auto module : interface->getSourceModuleIds()) {
    ModuleAnalyzer(interface, session, module).analyze().takeResult();
  }
  const auto checked = session->finalizeProgramAnalysis().takeResult();
  const auto unit = program::SemanticUnitBuilder::build(*checked);
  EXPECT_EQ(interface->declarations().getDeclarationCount(), declarationCount);
  EXPECT_EQ(interface->getTypeCount(), typeCount);
  EXPECT_EQ(interface->declarations().getDeclarationState(id), initialState);
  EXPECT_EQ(interface->declarations().getDeclarationRecord(id).getType(),
            initialType);
  EXPECT_GT(session->types->size(), typeCount);
  EXPECT_NO_THROW(sun::borrow_checker::BorrowChecker().check(*unit));
}

/** Fresh module contexts reuse prerequisite bodies after preparation is
 * released. */
TEST(TypeAnalysis_AnalysisSession, RetainsPrerequisiteBodies) {
  auto session = std::make_shared<AnalysisSession>();
  auto tree = parseSource(R"(
    /** Provides a prerequisite body before source tasks start. */
    function seed() i32 { return 7; }
    const answer: i32 = seed();
    /** Reads the prepared constant from a separate task. */
    module Reader {
      /** Reuses the prepared constant. */
      function value() i32 { return answer; }
    }
  )");
  std::shared_ptr<const ProgramInterface> interface;
  {
    ProgramInterfacePreparer preparer(session);
    interface = preparer.prepare(*tree, std::string(64, 'f')).takeResult();
  }
  ASSERT_EQ(interface->initializers().size(), 1u);
  ASSERT_TRUE(interface->initializers()[0].constantEvalResult);
  EXPECT_EQ(interface->initializers()[0].constantEvalResult->bits, 7u);
  const auto& seed =
      static_cast<const sun::ast::FunctionAST&>(*tree->getBody()[0]);
  for (const auto module : interface->getSourceModuleIds()) {
    ModuleAnalyzer(interface, session, module).analyze().takeResult();
  }
  const auto checked = session->finalizeProgramAnalysis().takeResult();
  EXPECT_EQ(std::count(checked->functionOrder.begin(),
                       checked->functionOrder.end(), &seed),
            1);
  EXPECT_TRUE(checked->hasCheckedBody(
      session->declarationRegistry.getDeclarationId(seed)));
  EXPECT_NO_THROW(program::SemanticUnitBuilder::build(*checked));
}

/** A module must use its own session's interface even when both are prepared.
 */
TEST(TypeAnalysis_AnalysisSession, RejectsForeignInterface) {
  auto session = std::make_shared<AnalysisSession>();
  auto tree = parseSource(
      "/** Returns a literal. */ function value() i32 { return 1; }");
  const auto interface = ProgramInterfacePreparer(session)
                             .prepare(*tree, std::string(64, 'f'))
                             .takeResult();
  auto foreign = std::make_shared<AnalysisSession>();
  auto foreignSource = parseSource(
      "/** Returns a different literal. */ function other() i32 { return 2; }");
  ProgramInterfacePreparer(foreign)
      .prepare(*foreignSource, std::string(64, 'e'))
      .takeResult();
  EXPECT_SUN_ERROR_WITH_MESSAGE(
      ModuleAnalyzer(interface, foreign, AnalysisSession::getGlobalModuleId()),
      "its session's prepared interface");
  EXPECT_NO_THROW(
      ModuleAnalyzer(interface, session, AnalysisSession::getGlobalModuleId())
          .analyze()
          .takeResult());
  EXPECT_NO_THROW(session->finalizeProgramAnalysis().takeResult());
}

/** Retained work cannot keep an abandoned session alive through a cycle. */
TEST(TypeAnalysis_AnalysisSession, PreparedInterfaceOutlivesAnalysisSession) {
  auto tree = parseSource(
      "/** Returns a literal. */ function value() i32 { return 1; }");
  std::weak_ptr<AnalysisSession> lifetime;
  std::shared_ptr<const ProgramInterface> interface;
  {
    auto session = std::make_shared<AnalysisSession>();
    lifetime = session;
    interface = ProgramInterfacePreparer(session)
                    .prepare(*tree, std::string(64, 'f'))
                    .takeResult();
  }
  EXPECT_TRUE(lifetime.expired());
  const auto id =
      interface->declarations().getDeclarationId(*tree->getBody()[0]);
  tree.reset();
  EXPECT_TRUE(interface->declarations().getDeclaredRecord(id).getType());
}

/** Failed module checking preserves decisions for separate editor construction.
 */
TEST(TypeAnalysis_AnalysisSession, ModuleFailureRetainsSnapshot) {
  auto session = std::make_shared<AnalysisSession>();
  auto tree = parseSource(R"(
    /** Completes before the following body reports an error. */
    function valid() i32 { return 7; }
    /** Fails after preparation has finished. */
    function invalid() i32 { return missing; }
  )");
  const auto interface = ProgramInterfacePreparer(session)
                             .prepare(*tree, std::string(64, 'f'))
                             .takeResult();
  auto outcome =
      ModuleAnalyzer(interface, session, AnalysisSession::getGlobalModuleId())
          .analyze();
  ASSERT_FALSE(outcome.hasSucceeded());
  ASSERT_TRUE(outcome.error);
  EXPECT_NE(outcome.error->getMessage().find("missing"), std::string::npos);
  auto partial = std::move(outcome.partial);
  ASSERT_TRUE(partial);
  EXPECT_FALSE(partial->complete);
  EXPECT_TRUE(partial->hasCheckedBody(
      session->declarationRegistry.getDeclarationId(*tree->getBody()[0])));
  auto construction = program::SemanticUnitBuilder::constructProgram(
      {.partial = std::move(partial), .error = std::move(outcome.error)});
  EXPECT_FALSE(construction.hasSucceeded());
  EXPECT_FALSE(construction.result);
  ASSERT_TRUE(construction.error);
  EXPECT_NE(construction.error->getMessage().find("missing"),
            std::string::npos);
  EXPECT_TRUE(construction.partial);
}

/** Requesters finish nested specializations and later tasks reuse the bodies.
 */
TEST(TypeAnalysis_AnalysisSession, RequestersCompleteAndReuseSpecializations) {
  auto session = std::make_shared<AnalysisSession>();
  auto tree = parseSource(R"(
    /** Owns the specialization generated by a later module. */
    module Origin {
      /** Is discovered while checking the requested specialization. */
      function nested<T>(value: T) T { return value; }
      /** Requests another body from the same origin. */
      public function identity<T>(value: T) T { return nested<T>(value); }
    }
    /** Requests work after the origin module task has completed. */
    module Caller {
      /** Produces the specialization before its own task finishes. */
      function value() i32 { return Origin.identity<i32>(9); }
    }
    /** Reuses the same specialization from a separate checking context. */
    module Later {
      /** Requires neither a new identity nor a second body check. */
      function value() i32 { return Origin.identity<i32>(10); }
    }
  )");
  const auto interface = ProgramInterfacePreparer(session)
                             .prepare(*tree, std::string(64, 'f'))
                             .takeResult();
  const auto origin = interface->getSourceModuleIds()[1];
  std::unique_ptr<const ModuleAnalysisResult> earlyOrigin;
  for (const auto module : interface->getSourceModuleIds()) {
    ModuleAnalyzer(interface, session, module).analyze().takeResult();
    EXPECT_FALSE(session->specializer.hasQueuedSpecializations());
    if (module == origin) {
      earlyOrigin = session->extractModuleResult(module);
    }
  }
  const auto checked = session->finalizeProgramAnalysis().takeResult();
  EXPECT_FALSE(session->specializer.hasQueuedSpecializations());
  EXPECT_NO_THROW(program::SemanticUnitBuilder::build(*checked));
  const auto earlyUnit =
      program::SemanticUnitBuilder::buildModule(*earlyOrigin);
  const auto finalUnit = program::SemanticUnitBuilder::buildModule(
      *checked->extractModuleResult(origin));
  size_t generatedBodies = 0;
  for (const auto* function : checked->functionOrder) {
    const auto id = checked->declarationRegistry().getDeclarationId(*function);
    const auto& record =
        checked->declarationRegistry().getDeclarationRecord(id);
    if (record.module == origin && record.getSpecialization()) {
      ++generatedBodies;
      EXPECT_FALSE(earlyUnit->declarations().contains(id));
      EXPECT_TRUE(finalUnit->getCallableBody(id));
    }
  }
  EXPECT_EQ(generatedBodies, 2u);
}

/** Handoff rejects unprepared work instead of dereferencing a missing source.
 */
TEST(TypeAnalysis_AnalysisSession, RejectsUnpreparedHandoff) {
  auto session = std::make_shared<AnalysisSession>();
  SemanticAnalyzer checker(session);
  EXPECT_SUN_ERROR_WITH_MESSAGE(checker.retainSessionWork(),
                                "unconsumed prepared program interface");
}

/** A source task can construct its output before a dependent task starts. */
TEST(TypeAnalysis_AnalysisSession, ConstructsBeforeLaterModuleAnalysis) {
  auto session = std::make_shared<AnalysisSession>();
  auto tree = parseSource(R"(
    /** Supplies a checked prerequisite to the first module. */
    module A {
      /** Evaluated during preparation and retained exactly once. */
      public function seed() i32 { return 7; }
      const answer: i32 = seed();
      /** Calls a signature whose body has not been checked. */
      public function value() i32 { return B.value(); }
    }
    /** Remains unchecked while A constructs its output. */
    module B {
      /** Supplies the other side of a mutual call. */
      public function value() i32 { return A.seed(); }
    }
  )");
  const auto interface = ProgramInterfacePreparer(session)
                             .prepare(*tree, std::string(64, 'f'))
                             .takeResult();
  const auto& modules = interface->getSourceModuleIds();
  ASSERT_EQ(modules.size(), 3u);
  EXPECT_SUN_ERROR_WITH_MESSAGE(session->extractModuleResult(modules[1]),
                                "completed source module");
  ModuleAnalyzer(interface, session, modules[0]).analyze().takeResult();
  ModuleAnalyzer(interface, session, modules[1]).analyze().takeResult();
  auto first = session->extractModuleResult(modules[1]);
  EXPECT_FALSE(session->analyzedSourceModules().contains(modules[2]));
  const auto firstUnit = program::SemanticUnitBuilder::buildModule(*first);
  EXPECT_NO_THROW(sun::borrow_checker::BorrowChecker().check(*firstUnit));
  ModuleAnalyzer(interface, session, modules[2]).analyze().takeResult();
  const auto checked = session->finalizeProgramAnalysis().takeResult();
  EXPECT_EQ(checked->functionOrder.size(), 3u);
  EXPECT_NO_THROW(program::SemanticUnitBuilder::build(*checked));
}

/** A failed later task does not invalidate an earlier module's decisions. */
TEST(TypeAnalysis_AnalysisSession, RetainsModuleAcrossLaterFailure) {
  auto session = std::make_shared<AnalysisSession>();
  auto tree = parseSource(R"(
    /** Completes before the later diagnostic. */
    module A {
      /** Owns a body retained independently of the interrupted aggregate. */
      function value() i32 { return 7; }
    }
    /** Fails only when its source task runs. */
    module B {
      /** References an unknown value. */
      function invalid() i32 { return missing; }
    }
  )");
  auto interface = ProgramInterfacePreparer(session)
                       .prepare(*tree, std::string(64, 'f'))
                       .takeResult();
  const auto modules = interface->getSourceModuleIds();
  ASSERT_EQ(modules.size(), 3u);
  ModuleAnalyzer(interface, session, modules[0]).analyze().takeResult();
  ModuleAnalyzer(interface, session, modules[1]).analyze().takeResult();
  auto first = session->extractModuleResult(modules[1]);
  auto outcome = ModuleAnalyzer(interface, session, modules[2]).analyze();
  ASSERT_FALSE(outcome.hasSucceeded());
  auto partial = std::move(outcome.partial);
  ASSERT_TRUE(partial);
  EXPECT_SUN_ERROR_WITH_MESSAGE(partial->extractModuleResult(modules[2]),
                                "completed source module");
  partial.reset();
  interface.reset();
  std::weak_ptr<AnalysisSession> lifetime = session;
  session.reset();
  const auto unit = program::SemanticUnitBuilder::buildModule(*first);
  first.reset();
  tree.reset();
  EXPECT_TRUE(lifetime.expired());
  EXPECT_NO_THROW(sun::borrow_checker::BorrowChecker().check(*unit));
}

/** Preparation diagnostics return incomplete work without publishing an
 * interface. */
TEST(TypeAnalysis_AnalysisSession, PreparationReturnsFailureOutcome) {
  auto session = std::make_shared<AnalysisSession>();
  auto tree = parseSource(R"(
    /** Uses an annotation that cannot be resolved during preparation. */
    function invalid() MissingType { return 7; }
  )");
  auto outcome =
      ProgramInterfacePreparer(session).prepare(*tree, std::string(64, 'f'));
  ASSERT_FALSE(outcome.hasSucceeded());
  ASSERT_TRUE(outcome.error);
  EXPECT_NE(outcome.error->getMessage().find("MissingType"), std::string::npos);
  EXPECT_TRUE(outcome.error->getLocation());
  EXPECT_FALSE(outcome.result);
  ASSERT_TRUE(outcome.partial);
  EXPECT_FALSE(outcome.partial->complete);
  EXPECT_FALSE(session->isDeclarationPreparationFinished());
  EXPECT_SUN_ERROR_WITH_MESSAGE(std::move(outcome).takeResult(), "MissingType");
}
