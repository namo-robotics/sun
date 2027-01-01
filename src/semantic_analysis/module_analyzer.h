/** @file Coordinates one source module against immutable initial contracts. */
#pragma once

#include <memory>

#include "semantic_analysis/analysis_outcome.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/program_analysis_result.h"

/** Checks module bodies with private checking operations and shared identity.
 */
namespace sun::semantic_analysis {
struct AnalysisSession;
class ProgramInterface;

/** Checks one logical module without owning initial interface preparation.
 * Reopened source fragments share one task; nested modules have separate tasks.
 * Results are retained in the session for the current serial completion
 * adapter.
 */
class ModuleAnalyzer {
 private:
  std::shared_ptr<AnalysisSession> session_;
  DeclarationId module_;

 public:
  /** Bind a module to its prepared interface and driver-owned session.
   * @param interface Immutable initial contracts, never modified by checking.
   * @param session Shared registries and generated work for this interface.
   * @param module Source module local ID, including the absent global ID.
   */
  ModuleAnalyzer(std::shared_ptr<const ProgramInterface> interface,
                 std::shared_ptr<AnalysisSession> session,
                 DeclarationId module);
  /** Check this module with a fresh private context and retain its decisions.
   * Shared frontend inputs require serial access. Later tasks may request
   * additional definitions owned by this module; finalization still joins them.
   * Extract a snapshot from the session only when module construction is
   * needed.
   * @return Success, or a diagnostic with incomplete work.
   */
  AnalysisOutcome<> analyze();
};
}  // namespace sun::semantic_analysis
