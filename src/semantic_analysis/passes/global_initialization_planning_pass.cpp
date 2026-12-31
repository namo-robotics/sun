#include "semantic_analysis/passes/global_initialization_planning_pass.h"

#include <string>
#include <unordered_map>

#include "ast/ast_children.h"
#include "ast/ast_common.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/globals.h"
#include "semantic_analysis/program_interface.h"
#include "support/error.h"

/** Provides the ordered passes for semantic analysis. */
namespace sun::semantic_analysis::passes {
using sun::ast::ASTNodeType;
using sun::ast::ExprAST;
using constants::GlobalInitKind;

/** Collect the initialization order formerly established by file merging.
 * For example, fragments of `app` initialize together before root globals.
 * Only top-level module fragments are grouped; their bodies retain source order.
 * @param block Program or bundle containing retained source files.
 * @param globals Receives globals in initialization order, including imports.
 */
static void collectModuleOrderedGlobals(
    const sun::ast::BlockExprAST& block,
    std::vector<const sun::ast::VariableCreationAST*>& globals) {
  std::vector<const ExprAST*> statements;
  std::vector<std::vector<const sun::ast::ModuleAST*>> moduleFragments;
  std::unordered_map<std::string, size_t> modulePositions;
  for (const auto& node : block.getBody()) {
    if (node->getType() != ASTNodeType::SOURCE_FILE) {
      statements.push_back(node.get());
      continue;
    }
    for (const auto& statement :
         static_cast<const sun::ast::BlockExprAST&>(*node).getBody()) {
      if (statement->getType() == ASTNodeType::MODULE) {
        const auto& module = static_cast<const sun::ast::ModuleAST&>(*statement);
        auto [position, inserted] = modulePositions.try_emplace(
            module.getName(), moduleFragments.size());
        if (inserted) {
          moduleFragments.emplace_back();
        }
        moduleFragments[position->second].push_back(&module);
      } else {
        statements.push_back(statement.get());
      }
    }
  }
  /** Append each declaration without changing its fragment's source order. */
  const auto append = [&](const sun::ast::VariableCreationAST& global) {
    globals.push_back(&global);
  };
  // Imported globals precede source initialization, as their bundle scopes did
  // before source files were retained in the tree.
  for (const auto* statement : statements) {
    if (sun::ast::isImportedMoon(*statement)) {
      collectModuleOrderedGlobals(
          static_cast<const sun::ast::MoonScopeAST&>(*statement).getBody(),
          globals);
    }
  }
  for (const auto& fragments : moduleFragments) {
    for (const auto* fragment : fragments) {
      forEachGlobalDeclaration(fragment->getBody(), append);
    }
  }
  for (const auto* statement : statements) {
    switch (statement->getType()) {
      case ASTNodeType::MODULE:
        forEachGlobalDeclaration(
            static_cast<const sun::ast::ModuleAST&>(*statement).getBody(), append);
        break;
      case ASTNodeType::MOON_SCOPE:
        if (!sun::ast::isImportedMoon(*statement)) {
          collectModuleOrderedGlobals(
              static_cast<const sun::ast::MoonScopeAST&>(*statement).getBody(),
              globals);
        }
        break;
      case ASTNodeType::VARIABLE_CREATION:
        append(static_cast<const sun::ast::VariableCreationAST&>(*statement));
        break;
      default:
        break;
    }
  }
}

constants::GlobalInitializationPlan GlobalInitializationPlanningPass::run(
    const sun::ast::BlockExprAST& block) const {
  GlobalOrder order;
  if (analysis_.groupModuleInitializers) {
    collectModuleOrderedGlobals(block, order);
  } else {
    /** Retain declaration order when module grouping is disabled. */
    forEachGlobalDeclaration(
        block, [&](const sun::ast::VariableCreationAST& global) {
          order.push_back(&global);
        });
  }
  constants::GlobalInitializationPlan plan;
  plan.reserve(order.size());
  for (const auto* global : order) {
    const auto* result = analysis_.getGlobalInitializer(*global);
    if (!result) {
      sun::support::logAndThrowError(
          "Missing completed global initialization result for '" +
              global->getName() + "'",
          global->getLocation());
    }
    plan.emplace_back(global, *result);
  }
  checkStartupOrder(order);
  return plan;
}

void GlobalInitializationPlanningPass::checkStartupOrder(
    const GlobalOrder& order) const {
  std::unordered_map<const sun::ast::VariableCreationAST*, size_t> position;
  for (size_t i = 0; i < order.size(); ++i) {
    position[order[i]] = i;
  }

  /** Imported and C globals are initialized outside this program's startup. */
  const auto initializedAtStartup =
      [this](const sun::ast::VariableCreationAST& global) {
        const auto* result = analysis_.getGlobalInitializer(global);
        return result && result->kind == GlobalInitKind::Startup &&
               !global.isPrecompiled() && !global.isCExtern();
      };

  // Only reads the initializer performs itself: a lambda's body runs
  // whenever the lambda is called, which may be much later.
  size_t readerIndex = 0;
  /** Check direct initializer reads, leaving nested lambda bodies untouched. */
  sun::ast::ChildFn visit = [&](const ExprAST& expr) {
    if (expr.getType() == ASTNodeType::LAMBDA) {
      return;
    }
    if (expr.getType() == ASTNodeType::VARIABLE_REFERENCE ||
        expr.getType() == ASTNodeType::MEMBER_ACCESS ||
        expr.getType() == ASTNodeType::QUALIFIED_NAME) {
      const auto* read =
          findVariableNode(analysis_, expressionFacts_.target(expr));
      auto found = read ? position.find(read) : position.end();
      if (found != position.end() && found->second > readerIndex &&
          initializedAtStartup(*read)) {
        const std::string& reader = order[readerIndex]->getName();
        sun::support::logAndThrowError(
            "'" + reader + "' is initialized before '" + read->getName() +
                "', which it reads; move '" + read->getName() + "' above '" +
                reader + "'",
            expr.getLocation());
      }
    }
    sun::ast::forEachChild(expr, visit);
  };

  for (; readerIndex < order.size(); ++readerIndex) {
    const auto& reader = *order[readerIndex];
    if (initializedAtStartup(reader) && reader.getValue()) {
      visit(*reader.getValue());
    }
  }
}

}  // namespace sun::semantic_analysis::passes
