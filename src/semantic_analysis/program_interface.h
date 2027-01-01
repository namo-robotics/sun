/** @file Immutable declaration and type contracts produced by preparation. */
#pragma once

#include <cstddef>
#include <memory>
#include <vector>

#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/program/initialization.h"
#include "semantic_analysis/type_registry.h"

/** Separates prepared contracts from mutable analysis coordination. */
namespace sun::semantic_analysis {
struct AnalysisSession;

/** Owns frozen preparation output without mutable frontend aliases.
 * For example, publishing a specialization into AnalysisSession cannot change
 * the declarations or types visible through this interface. Source syntax and
 * frontend environments remain with the driver and session respectively.
 */
class ProgramInterface {
 private:
  std::unique_ptr<DeclarationRegistry> declarations_;
  std::shared_ptr<TypeRegistry> types_;
  std::vector<DeclarationId> modules_;
  std::vector<program::Initialization> initializers_;

 public:
  /** Copy completed preparation records, removing all mutable frontend aliases.
   * @param session Session whose initial registration is closed.
   * @param globals Validated global initialization decisions.
   * @return Immutable independent preparation output.
   */
  static std::shared_ptr<const ProgramInterface> retainPreparedContracts(
      const AnalysisSession& session,
      const constants::GlobalInitializationPlan& globals);

  /** Inspect independently retained initial declaration contracts. */
  const DeclarationRegistry& declarations() const { return *declarations_; }

  /** Inspect canonical type records without exposing mutable frontend views. */
  const program::TypeRecord& getType(program::TypeId id) const {
    return types_->getTypeRecord(id);
  }

  /** Read the number of types retained at the preparation boundary. */
  size_t getTypeCount() const { return types_->size(); }

  /** Read logical source modules in preparation order, global scope first. */
  const std::vector<DeclarationId>& getSourceModuleIds() const {
    return modules_;
  }

  /** Read the prepared initialization order and detached constant values. */
  const std::vector<program::Initialization>& initializers() const {
    return initializers_;
  }

 private:
  /** Take ownership of independently copied contracts and startup decisions.
   * @param declarations Private copies without nominal frontend definitions.
   * @param types Private type records bound to those declarations.
   * @param modules Logical source module local IDs in source order.
   * @param initializers Prepared startup order and exact image constants.
   */
  ProgramInterface(std::unique_ptr<DeclarationRegistry> declarations,
                   std::shared_ptr<TypeRegistry> types,
                   std::vector<DeclarationId> modules,
                   std::vector<program::Initialization> initializers);
};
}  // namespace sun::semantic_analysis
