/** Collects tests and generates the compiled test runner. */
#include <filesystem>
#include <fstream>
#include <inja/inja.hpp>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/expr_ast.h"
#include "ast/function_ast.h"
#include "ast/module_ast.h"
#include "driver/driver.h"
#include "generated/test_runner_template.h"
#include "lsp/name_ranges.h"
#include "lsp/text_positions.h"
#include "nlohmann/json.hpp"
#include "parsing/parser.h"
#include "semantic_analysis/visibility.h"
#include "stdlib_support.h"
#include "support/display_path.h"
#include "support/error.h"
#include "support/source_location.h"
#include "support/source_manager.h"
#include "support/terminal.h"

using sun::ast::ASTNodeType;
using sun::ast::BlockExprAST;
using sun::ast::ExprAST;
using sun::ast::FunctionAST;
using sun::ast::ModuleAST;
using sun::parsing::Parser;
using sun::support::logAndThrowError;
using sun::support::SourceManager;

/** Coordinates compilation, dependency loading, linking, and execution. */
namespace sun::driver {

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/** Records a test name, source location, and result adapter for the generated
 * runner.
 */
struct TestEntry {
  std::string name;
  std::string runner;
  sun::support::SourceLocation location;
  std::string label;
};

/** Retain every fragment so test visibility changes apply to the whole module. */
struct TestModule {
  std::vector<ModuleAST*> fragments;
  bool hasTests = false;
};

/**
 * Walk retained files and module bodies to strip or collect test functions.
 * Collection makes test functions public and records every module fragment;
 * the caller then exposes all fragments on each test's module path so the
 * root-level runner can call it. Runs before imported Moon scopes are inserted.
 * For example, a test in one fragment exposes every fragment of its module.
 * @param block Statements to inspect and, in strip mode, remove tests from.
 * @param modulePath Enclosing module names, restored before returning.
 * @param strip Whether to remove tests instead of collecting them.
 * @param found Receives runnable tests when collecting.
 * @param modules Tracks fragments and test presence for each module path.
 * @return Whether this block or its descendants contained a test function.
 */
bool visitTests(BlockExprAST& block, std::vector<std::string>& modulePath,
                bool strip, std::vector<TestEntry>& found,
                std::map<std::vector<std::string>, TestModule>& modules) {
  bool sawAny = false;
  auto& body = block.mutableBody();
  for (auto it = body.begin(); it != body.end();) {
    ExprAST* stmt = it->get();
    if (stmt && stmt->getType() == ASTNodeType::SOURCE_FILE) {
      sawAny |= visitTests(static_cast<BlockExprAST&>(*stmt), modulePath, strip,
                           found, modules);
      ++it;
      continue;
    }
    if (stmt && stmt->getType() == ASTNodeType::MODULE) {
      auto& module = static_cast<ModuleAST&>(*stmt);
      modulePath.push_back(module.getName());
      auto& shared = modules[modulePath];
      if (!shared.fragments.empty() &&
          shared.fragments.front()->getVisibility() != module.getVisibility()) {
        logAndThrowError("module '" + module.getName() +
                             "' has conflicting visibility; all declarations "
                             "of a module must agree on its visibility",
                         module.getLocation());
      }
      shared.fragments.push_back(&module);
      const bool sawInModule =
          visitTests(module.mutableBody(), modulePath, strip, found, modules);
      shared.hasTests |= sawInModule;
      sawAny |= sawInModule;
      modulePath.pop_back();
      ++it;
      continue;
    }
    if (stmt && stmt->getType() == ASTNodeType::FUNCTION &&
        static_cast<FunctionAST&>(*stmt).isTest()) {
      sawAny = true;
      if (strip) {
        it = body.erase(it);
        continue;
      }
      auto& func = static_cast<FunctionAST&>(*stmt);
      func.setVisibility(sun::semantic_analysis::Visibility::Public);
      std::string path;
      for (const auto& segment : modulePath) {
        path += segment + ".";
      }
      path += func.getProto().getName();
      found.push_back(
          {path, "run_one", func.getLocation(), func.getProto().getName()});
    }
    ++it;
  }
  return sawAny;
}

/**
 * Remove a root-level `main` so the synthesized runner can take its place.
 */
void removeRootMain(BlockExprAST& block) {
  auto& body = block.mutableBody();
  for (auto it = body.begin(); it != body.end(); ++it) {
    ExprAST* stmt = it->get();
    if (stmt && stmt->getType() == ASTNodeType::SOURCE_FILE) {
      removeRootMain(static_cast<BlockExprAST&>(*stmt));
    }
    if (stmt && stmt->getType() == ASTNodeType::FUNCTION &&
        static_cast<FunctionAST&>(*stmt).getProto().getName() == "main") {
      body.erase(it);
      return;
    }
  }
}

/**
 * The test binary's entry point, rendered from the embedded runner template
 * (src/driver/test_runner_template.inja.sun) with the collected dotted test
 * names and runner adapters. JSON is used only at the template boundary.
 */
std::string synthesizeTestRunner(const std::vector<TestEntry>& tests) {
  inja::Environment env;
  // Jinja-style whitespace handling, so the template's {% for %} lines
  // leave no blank lines behind in the rendered runner.
  env.set_trim_blocks(true);
  env.set_lstrip_blocks(true);
  nlohmann::json data;
  data["tests"] = nlohmann::json::array();
  nlohmann::json listing = {{"version", 1}, {"tests", nlohmann::json::array()}};
  for (const auto& test : tests) {
    data["tests"].push_back({{"name", test.name}, {"runner", test.runner}});
    const auto file = test.location.filePath.value_or("");
    const auto source =
        sun::support::SourceManager::instance().getSource(file).value_or("");
    const auto range = sun::lsp::nameRange(test.location, test.label, source);
    const auto start =
        sun::lsp::lspPositionFromByteOffset(source, range.offset);
    const auto end = sun::lsp::lspPositionFromByteOffset(
        source, range.endOffset.value_or(range.offset));
    listing["tests"].push_back(
        {{"id", test.name},
         {"label", test.label},
         {"file", file},
         {"range",
          {{"start", {{"line", start.line}, {"character", start.character}}},
           {"end", {{"line", end.line}, {"character", end.character}}}}}});
  }
  // JSON-encode twice: once for the wire payload, then for a Sun string
  // literal.
  data["listing_literal"] = nlohmann::json(listing.dump()).dump();
  return env.render(kTestRunnerTemplate, data);
}

}  // namespace

void Driver::applyTestHandling(BlockExprAST& blockAst) {
  std::vector<std::string> modulePath;
  std::vector<TestEntry> tests;
  std::map<std::vector<std::string>, TestModule> modules;
  const bool strip = testHandling_ == TestHandling::Strip;
  hasTests_ |= visitTests(blockAst, modulePath, strip, tests, modules);
  if (strip) {
    return;
  }

  for (const auto& [path, module] : modules) {
    if (module.hasTests) {
      for (auto* fragment : module.fragments) {
        fragment->setVisibility(sun::semantic_analysis::Visibility::Public);
      }
    }
  }

  // The runner and its assertions live in std.test, so the test build needs
  // the standard library (same rule as string interpolation).
  if (!hasStdlibImport(moonImports_) && !declaresStdlibString(blockAst)) {
    logAndThrowError(
        "test functions require the standard library. Add "
        "'moon \"stdlib.moon\"' to your manifest or use --moon stdlib.moon");
  }

  removeRootMain(blockAst);

  std::string runnerSrc = synthesizeTestRunner(tests);

  if (debugMode_ && !debugFolder_.empty()) {
    std::string runnerPath = debugFolder_ + "/test_runner.sun";
    std::ofstream runnerFile(runnerPath);
    if (runnerFile) {
      runnerFile << runnerSrc;
      sun::support::logPathMessage("debug", "  Generated: ", runnerPath);
    } else {
      sun::support::messageStream("warning")
          << "Could not write " << sun::support::displayPath(runnerPath)
          << "\n";
    }
  }

  static constexpr const char* kRunnerPath = "<test-runner>";
  SourceManager::instance().addSource(kRunnerPath, runnerSrc);
  auto runnerParser = Parser::createStringParser(runnerSrc);
  runnerParser.setFilePath(kRunnerPath);
  auto runnerAst = runnerParser.parseProgram();
  blockAst.addExpression(std::move(runnerAst));
}

}  // namespace sun::driver
