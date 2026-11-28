/** Reports unrecoverable failures without requiring a functioning allocator. */
#include "runtime/panic.h"

#include <unistd.h>

#include <cstdlib>
#include <tuple>

void sun_panic(const char* message, std::size_t length) noexcept {
  constexpr char prefix[] = "panic: ";
  std::ignore = ::write(STDERR_FILENO, prefix, sizeof(prefix) - 1);
  std::ignore = ::write(STDERR_FILENO, message, length);
  std::ignore = ::write(STDERR_FILENO, "\n", 1);
  std::abort();
}
