/** @file Coordinates initial preparation independently of module checking. */
#pragma once

#include <memory>
#include <string>

#include "ast/ast_fwd.h"

/** Coordinates preparation using the common semantic checking operations. */
namespace sun::semantic_analysis {
struct AnalysisSession;
class ProgramAnalysisResult;
class ProgramInterface;

/** Produces immutable initial contracts and retains prerequisite work.
 * For example, destroy this coordinator before checking the first module;
 * the session retains constant prerequisites and generated syntax.
 */
class ProgramInterfacePreparer {
 private:
  std::shared_ptr<AnalysisSession> session_;

 public:
  /** Select the driver-owned session; perform no analysis in the constructor.
   */
  explicit ProgramInterfacePreparer(std::shared_ptr<AnalysisSession> session);
  /** Prepare contracts and constants, then publish an immutable interface.
   * @param source Driver-retained source and imported syntax.
   * @param artifactHash Stable identity for this compilation.
   * @param partial Optional checked decisions after a diagnostic.
   * @param groupModuleInitializers Preserve file-list startup ordering.
   * @return Immutable initial contracts independent of the preparer's lifetime.
   */
  std::shared_ptr<const ProgramInterface> prepare(
      ast::BlockExprAST& source, const std::string& artifactHash,
      std::unique_ptr<const ProgramAnalysisResult>* partial = nullptr,
      bool groupModuleInitializers = false);
};
}  // namespace sun::semantic_analysis
