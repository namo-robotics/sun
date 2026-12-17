/** @file Serialization of published semantic types and constants. */
#pragma once

#include "ast.pb.h"
#include "semantic_analysis/program/semantic_program.h"
#include "types.pb.h"

/** Builds and loads compiled Moon libraries and their declaration metadata. */
namespace sun::moon_bundling {

/** Export a resolved type without consulting syntax annotations.
 * For example, a specialized class exports its template identity and arguments.
 * @param program Published declarations and language types.
 * @param type Selected type to serialize.
 * @param lifetimes Lifetime contract at this use of the type.
 * @return The existing Moon type annotation representation.
 */
sun::proto::ast::TypeAnnotation exportSemanticType(
    const semantic_analysis::program::SemanticProgram& program,
    semantic_analysis::program::TypeId type,
    const semantic_analysis::program::LifetimeContract& lifetimes = {});

/** Export an exact compile-time value to the existing Moon constant format.
 * @param program Published types supplying scalar precision.
 * @param value Exact scalar bits, string bytes, or array elements.
 * @param output Destination constant metadata.
 */
void exportSemanticConstant(
    const semantic_analysis::program::SemanticProgram& program,
    const semantic_analysis::program::ConstantEvalResult& value,
    sun::proto::ast::ConstantValue& output);

}  // namespace sun::moon_bundling
