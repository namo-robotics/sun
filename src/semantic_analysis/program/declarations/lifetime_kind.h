/** @file Semantic declaration metadata and records. */
#pragma once

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved lifetime source; inference state remains inside borrow checking. */
enum class LifetimeKind { Elided, Anonymous, Static, Parameter, Receiver };

}  // namespace sun::semantic_analysis::program
