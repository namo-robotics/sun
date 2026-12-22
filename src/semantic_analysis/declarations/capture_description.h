/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/capture_mode.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** A closure environment slot in stable capture order. */
struct CaptureDescription {
  DeclarationId declaration;
  program::TypeId type;
  /** Whether the captured slot is read-only inside the callable. */
  bool isConst = false;
  /** How the callable acquired this environment slot. */
  program::CaptureMode mode = program::CaptureMode::Copy;
};

}  // namespace sun::semantic_analysis
