/** Selects concrete frontend types without depending on syntax or codegen. */
#pragma once

#include "types/types.h"

/** Describes Sun language types during semantic analysis. */
namespace sun::types {

/** Return the requested concrete type when its kind matches, otherwise null.
 * For example, tryGetType<ClassType>(type) recognizes a class without
 * unwrapping a reference to it.
 * @param type Optional resolved frontend type.
 * @return Borrowed concrete type, or null for a different or absent type.
 */
template <typename T>
T* tryGetType(const TypePtr& type) {
  return type && type->getKind() == T::StaticKind ? static_cast<T*>(type.get())
                                                  : nullptr;
}

}  // namespace sun::types
