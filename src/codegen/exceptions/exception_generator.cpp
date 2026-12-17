/** Connects exception generation to the shared expression visitor and scope
 * manager. */
#include "codegen/exceptions/exception_generator.h"

#include "codegen/codegen_visitor.h"

/** Generates unsafe scopes and call cleanup. */
namespace sun::codegen::exceptions {

sun::codegen::scopes::ScopeManager& ExceptionGenerator::scopes() {
  return gen_.scopeManager();
}

}  // namespace sun::codegen::exceptions
