/** @file Semantic declaration metadata and records. */
#pragma once

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Resolved lifetime source; inference state remains inside borrow checking. */
enum class LifetimeKind { Elided, Anonymous, Static, Parameter, Receiver };

}  // namespace sun::semantic_analysis
