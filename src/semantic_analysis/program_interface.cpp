/** @file Retains immutable preparation records independently of the session. */
#include "semantic_analysis/program_interface.h"

#include <utility>

#include "semantic_analysis/analysis_session.h"

/** Separates prepared contracts from mutable analysis coordination. */
namespace sun::semantic_analysis {
std::shared_ptr<const ProgramInterface>
ProgramInterface::retainPreparedContracts(
    const AnalysisSession& session,
    const constants::GlobalInitializationPlan& globals) {
  if (!session.isDeclarationPreparationFinished()) {
    support::logAndThrowError(
        "Program interface requires completed preparation");
  }
  auto declarations = session.declarationRegistry.copyRecords();
  auto types = session.types->copyRecords(*declarations);
  std::vector<program::Initialization> initializers;
  for (const auto& [syntax, decision] : globals) {
    program::Initialization initializer;
    initializer.declaration =
        session.declarationRegistry.getDeclarationId(*syntax);
    initializer.isConst = decision.isConst;
    if (decision.value) {
      initializer.constantEvalResult = constants::retainConstantResult(
          *decision.value, [&](const sun::types::TypePtr& type) {
            return types->internFrontendType(type);
          });
    }
    if (decision.reason) {
      initializer.startupReason = decision.reason->message;
    }
    initializers.push_back(std::move(initializer));
  }
  return std::shared_ptr<const ProgramInterface>(new ProgramInterface(
      std::move(declarations), std::move(types), session.getSourceModuleIds(),
      std::move(initializers)));
}

ProgramInterface::ProgramInterface(
    std::unique_ptr<DeclarationRegistry> declarations,
    std::shared_ptr<TypeRegistry> types, std::vector<DeclarationId> modules,
    std::vector<program::Initialization> initializers)
    : declarations_(std::move(declarations)),
      types_(std::move(types)),
      modules_(std::move(modules)),
      initializers_(std::move(initializers)) {}
}  // namespace sun::semantic_analysis
