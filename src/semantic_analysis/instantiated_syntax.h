/** @file Analysis-session ownership of concrete generic syntax instances. */
#pragma once

#include <map>
#include <memory>

#include "semantic_analysis/declaration_id.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

/** Owns temporary syntax generated while analyzing generic declarations.
 * For example, identity<i32> keeps its instantiated body until analysis ends.
 * Source templates do not own these instances, and published programs retain
 * only their semantic records and source mappings.
 */
template <typename Syntax>
class InstantiatedSyntax {
 public:
  /** Concrete syntax indexed by its local instance declaration identity. */
  using Instances = std::map<DeclarationId, std::shared_ptr<Syntax>>;

 private:
  std::map<DeclarationId, Instances> templates_;

 public:
  /** Retain the syntax used to analyze one selected generic instance.
   * @param source Declaration of the source template.
   * @param instance Declaration of the concrete instance.
   * @param syntax Syntax generated for this analysis session.
   */
  void retain(DeclarationId source, DeclarationId instance,
              std::shared_ptr<Syntax> syntax) {
    templates_[source].insert_or_assign(instance, std::move(syntax));
  }

  /** Read instances already created for a template without changing storage. */
  const Instances& instances(DeclarationId source) const {
    static const Instances empty;
    const auto found = templates_.find(source);
    return found == templates_.end() ? empty : found->second;
  }

  /** Find previously generated syntax, or null when the instance is absent. */
  std::shared_ptr<Syntax> find(DeclarationId source,
                               DeclarationId instance) const {
    const auto& selected = instances(source);
    const auto found = selected.find(instance);
    return found == selected.end() ? nullptr : found->second;
  }
};

}  // namespace sun::semantic_analysis
