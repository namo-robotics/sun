/** Keeps semantic type headers independent of LLVM IR representation headers.
 */
#include "types/types.h"

#ifdef LLVM_IR_TYPE_H
#error "Semantic type headers must not depend on LLVM IR types"
#endif
