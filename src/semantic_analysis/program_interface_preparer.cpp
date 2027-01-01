/** @file Runs initial preparation through shared semantic operations. */
#include "semantic_analysis/program_interface_preparer.h"

#include <utility>

#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/error.h"

/** Coordinates preparation using the common semantic checking operations. */
namespace sun::semantic_analysis {
ProgramInterfacePreparer::ProgramInterfacePreparer(
    std::shared_ptr<AnalysisSession> session)
    : session_(std::move(session)) {
  if (!session_) {
    support::logAndThrowError(
        "Interface preparation requires an analysis session");
  }
}

AnalysisOutcome<std::shared_ptr<const ProgramInterface>>
ProgramInterfacePreparer::prepare(ast::BlockExprAST& source,
                                  const std::string& artifactHash,
                                  bool groupModuleInitializers) {
  if (session_->isDeclarationPreparationFinished()) {
    support::logAndThrowError(
        "Program interface preparation is already finished");
  }
  SemanticAnalyzer checker(session_);
  auto outcome = checker.prepareAnalysisSession(source, artifactHash,
                                                groupModuleInitializers);
  if (!outcome.hasSucceeded()) {
    return {.partial = std::move(outcome.partial),
            .error = std::move(outcome.error)};
  }
  auto interface = ProgramInterface::retainPreparedContracts(
      *session_, checker.analysisResult().globals);
  session_->publishInterface(interface);
  checker.retainSessionWork();
  return {.result = std::move(interface)};
}
}  // namespace sun::semantic_analysis
