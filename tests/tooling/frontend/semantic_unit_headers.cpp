/** @file Checks semantic storage headers independently of the test PCH. */
#include <cstddef>
#include <utility>

#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declarations/records/declaration_record.h"
#include "semantic_analysis/declarations/records/function_declaration_record.h"
#include "semantic_analysis/declarations/records/lifetime_parameter_declaration_record.h"
#include "semantic_analysis/declarations/records/module_declaration_record.h"
#include "semantic_analysis/declarations/records/variable_declaration_record.h"
#include "semantic_analysis/declarations/records/variant_declaration_record.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/semantic_node.h"
#include "semantic_analysis/program/semantic_tree.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/type_registry.h"

#ifdef LLVM_IR_TYPE_H
#error "Semantic storage must not depend on LLVM IR types"
#endif

#include <type_traits>

/** Short name for the storage API under test. */
namespace program = sun::semantic_analysis::program;

static_assert(!std::is_constructible_v<program::TypeId, size_t>);
static_assert(!std::is_convertible_v<program::SemanticNodeId, program::TypeId>);
static_assert(!std::is_copy_constructible_v<program::SemanticUnit>);
static_assert(!std::is_copy_constructible_v<program::SemanticUnitBuilder>);

static_assert(!std::is_copy_constructible_v<program::SemanticTree>);
static_assert(
    !std::is_copy_constructible_v<sun::semantic_analysis::TypeRegistry>);
static_assert(
    !std::is_copy_constructible_v<sun::semantic_analysis::DeclarationRegistry>);
static_assert(std::is_same_v<
              decltype(std::declval<const program::SemanticUnit&>().tree()),
              const program::SemanticTree&>);
static_assert(std::is_same_v<
              decltype(std::declval<const program::SemanticUnit&>().types()),
              const sun::semantic_analysis::TypeRegistry&>);
static_assert(
    std::is_same_v<
        decltype(std::declval<const program::SemanticUnit&>().declarations()),
        const sun::semantic_analysis::DeclarationRegistry&>);

static_assert(std::has_virtual_destructor_v<program::SemanticNode>);
static_assert(std::is_abstract_v<program::SemanticNode>);
static_assert(
    std::is_same_v<decltype(std::declval<const program::SemanticTree&>().node(
                       std::declval<program::SemanticNodeId>())),
                   const program::SemanticNode&>);

/** Detect either equality operator between record kinds. */
template <typename Left, typename Right>
concept ComparableRecordIds = requires(const Left& left, const Right& right) {
  left == right;
} || requires(const Left& left, const Right& right) { left != right; };

static_assert(!ComparableRecordIds<program::TypeId, program::SemanticNodeId>);
static_assert(!ComparableRecordIds<program::TypeId, program::DeclarationId>);
static_assert(!ComparableRecordIds<program::TypeId, program::SyntaxId>);
static_assert(
    !ComparableRecordIds<program::SemanticNodeId, program::DeclarationId>);
static_assert(!ComparableRecordIds<program::SemanticNodeId, program::SyntaxId>);
static_assert(!ComparableRecordIds<program::DeclarationId, program::SyntaxId>);

static_assert(
    std::has_virtual_destructor_v<sun::semantic_analysis::DeclarationRecord>);
static_assert(std::is_abstract_v<sun::semantic_analysis::DeclarationRecord>);
static_assert(
    std::is_same_v<
        decltype(std::declval<
                     const sun::semantic_analysis::DeclarationRegistry&>()
                     .getDeclarationRecord<
                         sun::semantic_analysis::FunctionDeclarationRecord>(
                         std::declval<program::DeclarationId>(),
                         sun::semantic_analysis::DeclarationState::Defined)),
        const sun::semantic_analysis::FunctionDeclarationRecord&>);

/** Detect whether a declaration stores a type-use lifetime contract. */
template <typename Record>
concept HasLifetimeContract = requires(Record record) { record.lifetimes; };

/** Detect whether a declaration stores an executable body. */
template <typename Record>
concept HasDeclarationBody = requires(Record record) { record.body; };

/** Detect whether a declaration stores an enum payload layout. */
template <typename Record>
concept HasVariantPayload = requires(Record record) { record.payloadTypes; };

static_assert(!HasLifetimeContract<sun::semantic_analysis::DeclarationRecord>);
static_assert(
    !HasLifetimeContract<sun::semantic_analysis::ModuleDeclarationRecord>);
static_assert(!HasLifetimeContract<
              sun::semantic_analysis::LifetimeParameterDeclarationRecord>);
static_assert(
    HasLifetimeContract<sun::semantic_analysis::VariableDeclarationRecord>);
static_assert(
    HasLifetimeContract<sun::semantic_analysis::FunctionDeclarationRecord>);
static_assert(
    !HasDeclarationBody<sun::semantic_analysis::VariableDeclarationRecord>);
static_assert(
    !HasDeclarationBody<sun::semantic_analysis::FunctionDeclarationRecord>);
static_assert(
    !HasDeclarationBody<sun::semantic_analysis::LambdaDeclarationRecord>);
static_assert(
    !HasVariantPayload<sun::semantic_analysis::FunctionDeclarationRecord>);
static_assert(
    HasVariantPayload<sun::semantic_analysis::VariantDeclarationRecord>);
