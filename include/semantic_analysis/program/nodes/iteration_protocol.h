/** @file IterationProtocol semantic representation. */
#pragma once

#include "semantic_analysis/program/ids.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A resolved iteration protocol, including the direct-iterator case. */
struct IterationProtocol {
  DeclarationId factory;
  DeclarationId next;
  TypeId iteratorType;
  TypeId resultType;
  DeclarationId someVariant;
  DeclarationId noneVariant;
};

}  // namespace sun::semantic_analysis::program
