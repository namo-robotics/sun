/** @file ValueCategory semantic representation. */
#pragma once

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Distinguishes assignable storage from computed values and statements. */
enum class ValueCategory { Storage, Value, Statement };

}  // namespace sun::semantic_analysis::program
