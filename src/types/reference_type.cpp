/** Implements borrow representation queries that require complete array types.
 */
#include "types/reference_type.h"

#include "types/array_type.h"

/** Implements shared type descriptions and queries. */
namespace sun::types {
bool ReferenceType::isUnsizedArrayRef() const {
  if (referencedType->isArray()) {
    return static_cast<const ArrayType*>(referencedType.get())->isUnsized();
  }
  return false;
}

}  // namespace sun::types
