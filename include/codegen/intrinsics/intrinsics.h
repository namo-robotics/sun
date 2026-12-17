// intrinsics/intrinsics.h — Compiler intrinsic function definitions
//
// Intrinsics are built-in functions that the compiler handles specially.
// They start with underscore and are recognized during parsing/codegen.
//
// Organization:
//   generic.h  — Type-parameterized intrinsics: _sizeof<T>, _load<T>, etc.
//   memory.h   — Heap allocation: _malloc, _free
//   atomic.h   — Atomics and futex: _atomic_*, _futex_*
//   print.h    — Debug output: _print_*
//   io.h       — File I/O syscalls: __file_*, __read, __write
//   network.h  — Socket syscalls: __socket, __bind, __listen, etc.

#pragma once

#include <string>

// Include scoped headers for documentation and type traits
#include "codegen/intrinsics/atomic.h"
#include "codegen/intrinsics/generic.h"
#include "codegen/intrinsics/io.h"
#include "codegen/intrinsics/memory.h"
#include "codegen/intrinsics/network.h"
#include "codegen/intrinsics/print.h"
#include "intrinsics/intrinsic.h"

/** Retains generator access to the shared intrinsic identities and rules. */
namespace sun::codegen::intrinsics {
using sun::intrinsics::getIntrinsic;
using sun::intrinsics::Intrinsic;
using sun::intrinsics::isGenericIntrinsic;
using sun::intrinsics::isIntrinsic;
using sun::intrinsics::requiresUnsafeBlock;
}  // namespace sun::codegen::intrinsics
