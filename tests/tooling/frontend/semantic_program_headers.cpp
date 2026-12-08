/** @file Checks semantic storage headers independently of the test PCH. */
#include "semantic_analysis/program/semantic_program_builder.h"

#ifdef LLVM_IR_TYPE_H
#error "Semantic storage must not depend on LLVM IR types"
#endif

#include <type_traits>

static_assert(
    !std::is_constructible_v<sun::semantic_analysis::program::TypeId, size_t>);
static_assert(!std::is_convertible_v<sun::semantic_analysis::program::NodeId,
                                     sun::semantic_analysis::program::TypeId>);
static_assert(!std::is_copy_constructible_v<
              sun::semantic_analysis::program::SemanticProgram>);
static_assert(!std::is_copy_constructible_v<
              sun::semantic_analysis::program::SemanticProgramBuilder>);

static_assert(!std::is_copy_constructible_v<
              sun::semantic_analysis::program::SemanticTree>);
static_assert(
    !std::is_copy_constructible_v<sun::semantic_analysis::program::TypeTable>);
static_assert(!std::is_copy_constructible_v<
              sun::semantic_analysis::program::DeclarationTable>);
static_assert(
    std::is_same_v<
        decltype(std::declval<
                     const sun::semantic_analysis::program::SemanticProgram&>()
                     .tree()),
        const sun::semantic_analysis::program::SemanticTree&>);
static_assert(
    std::is_same_v<
        decltype(std::declval<
                     const sun::semantic_analysis::program::SemanticProgram&>()
                     .types()),
        const sun::semantic_analysis::program::TypeTable&>);
static_assert(
    std::is_same_v<
        decltype(std::declval<
                     const sun::semantic_analysis::program::SemanticProgram&>()
                     .declarations()),
        const sun::semantic_analysis::program::DeclarationTable&>);

static_assert(std::has_virtual_destructor_v<
              sun::semantic_analysis::program::SemanticNode>);
static_assert(
    std::is_abstract_v<sun::semantic_analysis::program::SemanticNode>);
static_assert(
    std::is_same_v<
        decltype(std::declval<
                     const sun::semantic_analysis::program::SemanticTree&>()
                     .node(std::declval<
                           sun::semantic_analysis::program::NodeId>())),
        const sun::semantic_analysis::program::SemanticNode&>);
