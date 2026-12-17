/** @file Temporary source mappings and pending records owned by the builder. */
#pragma once
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

#include "ast/ast_fwd.h"
#include "semantic_analysis/program/semantic_program.h"

/** Owns resolved compiler data independently of published syntax. */
namespace sun::semantic_analysis::program {
/** Retains source-to-node mappings while checked input becomes owned records.
 * For example, a pending loop reserves its target before its body is supplied.
 * This state is discarded with the builder and never enters a published
 * program.
 */
struct SourceConstructionState {
  /** Whether analysis is currently supplying concrete operations. */
  bool enabled = false;

  /** Imported module roots whose semantic records are constructed on demand.
   */
  std::set<DeclarationId> importedRoots;
  /** Active requests reuse reservations when contracts refer to each other.
   */
  std::set<DeclarationId> completingImports;
  /** Requests already completed during this traversal. */
  std::set<DeclarationId> completedImports;
  std::set<DeclarationId> declarations;
  std::map<DeclarationId, program::FunctionDeclarationRecord> functions;
  std::map<DeclarationId, program::EnumDeclarationRecord> enumTemplates;
  std::map<DeclarationId, program::InterfaceDeclarationRecord>
      interfaceTemplates;
  std::set<DeclarationId> completedInterfaces;
  std::map<DeclarationId, program::ClassDeclarationRecord> classTemplates;
  std::map<DeclarationId, program::ClassDeclarationRecord> classDefinitions;
  std::map<size_t, std::vector<DeclarationId>> classLifetimeScopes;
  std::set<DeclarationId> completedEnums;
  std::map<DeclarationId, program::TypeId> classes;
  std::set<size_t> interfaceTypes;
  std::map<DeclarationId, program::TypeId> interfaces;
  std::map<DeclarationId, DeclarationId> receivers;
  std::vector<DeclarationId> activeFunctions;
  std::map<DeclarationId, program::ModuleDeclarationRecord> modules;
  /** Nominal identities and integer representations reserved before function
   * signatures. */
  std::map<DeclarationId, program::TypeId> enums;
  /** Selected enum patterns retain metadata instead of executable pattern
   * values. */
  std::map<const ast::ExprAST *, program::MatchArm> enumPatterns;

  /** Resolved class indexing operands, completed only when a read is
   * required.
   */
  struct ClassIndex {
    DeclarationId getter;
    program::TypeId resultType;
    program::SemanticNodeId receiverStorage;
    program::SemanticNodeId indicesStorage;
  };

  std::map<const ast::ExprAST *, ClassIndex> classIndices;
  std::map<const ast::ExprAST *, program::SemanticNodeId> nodes;
  /** Places are loaded only when a consumer asks for their value. */
  std::map<const ast::ExprAST *, program::SemanticNodeId> places;
  /** Named callees become values only when their parent consumes them as
   * values. */
  std::map<const ast::ExprAST *, DeclarationId> functionValues;
  /** Literal bits and types remain replaceable until their parent is
   * recorded.
   */
  std::map<const ast::ExprAST *, program::ConstantEvalResult> literals;
  std::map<const ast::ExprAST *, program::SourceOrigin> origins;
  std::map<DeclarationId, program::TypeId> declarationTypes;
  std::vector<program::SemanticNodeId> loops;
  DeclarationId currentInstance;
  /** Concrete clones share source syntax identities while keeping instance
   * IDs.
   */
  std::map<std::tuple<std::optional<std::string>, size_t, size_t, unsigned,
                      unsigned>,
           program::SyntaxId>
      instanceSources;
};
}  // namespace sun::semantic_analysis::program
