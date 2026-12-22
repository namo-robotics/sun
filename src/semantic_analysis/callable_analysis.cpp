/** @file Reads completed callable signatures and retains only unfinished
 * inputs.
 */

#include "semantic_analysis/declarations/records/callable_declaration_record.h"
#include "semantic_analysis/semantic_analysis_state.h"

/** Resolves callable construction without retaining completed signature copies.
 */
namespace sun::semantic_analysis {
/** Implementation details for canonical callable reads. */
namespace {
/** Read a registered callable, or report a mismatched declaration kind. */
const CallableDeclarationRecord& getCallableRecord(
    const SemanticAnalysisState& state, DeclarationId id) {
  const auto* record = dynamic_cast<const CallableDeclarationRecord*>(
      &state.declarationRegistry.getDeclarationRecord(id));
  if (!record) {
    logAndThrowError("Declaration is not callable");
  }
  return *record;
}

/** Reject a changed or missing type when checking a prepared signature. */
void requireSameType(const sun::types::TypePtr& expected,
                     const sun::types::TypePtr& actual) {
  if (!expected || !actual || !expected->equals(*actual)) {
    logAndThrowError("Cannot change a prepared callable signature");
  }
}

/** Require repeated preparation to preserve an already published type list.
 * For example, checking a function body cannot change its parameter types.
 * @param expected Previously prepared types.
 * @param actual Types recomputed by a later checker.
 */
void requireSameTypes(const std::vector<sun::types::TypePtr>& expected,
                      const std::vector<sun::types::TypePtr>& actual) {
  if (expected.size() != actual.size()) {
    logAndThrowError("Cannot change a prepared callable signature");
  }
  for (size_t i = 0; i < expected.size(); ++i) {
    requireSameType(expected[i], actual[i]);
  }
}

/** Count the implicit receiver preceding a method's explicit parameters. */
size_t getReceiverCount(const SemanticAnalysisState& state,
                        const CallableDeclarationRecord& record) {
  return !record.parameters.empty() &&
         state.declarationRegistry
                 .getDeclarationRecord(record.parameters.front())
                 .name == "this";
}
}  // namespace

bool SemanticAnalysisState::isCallablePrepared(DeclarationId id) const {
  if (!id) {
    return false;
  }
  const auto prepared = bool(getCallableRecord(*this, id).type);
  if (declarationRegistry.getDeclarationState(id) == DeclarationState::Failed) {
    logAndThrowError("Callable declaration previously failed");
  }
  if (prepared && !declarationRegistry.isDeclarationDeclared(id)) {
    logAndThrowError("Callable declaration is not ready");
  }
  return prepared;
}

const CallableAnalysisState& SemanticAnalysisState::getPendingCallableInputs(
    DeclarationId id) const {
  static const CallableAnalysisState empty;
  const auto found = pendingCallables.find(id);
  return found == pendingCallables.end() ? empty : found->second;
}

CallableAnalysisState& SemanticAnalysisState::getPendingCallableInputs(
    DeclarationId id) {
  if (!id) {
    logAndThrowError("Callable inputs require a reserved declaration");
  }
  return pendingCallables[id];
}

std::vector<sun::types::TypePtr> SemanticAnalysisState::getCallableParamTypes(
    DeclarationId id) const {
  if (!isCallablePrepared(id)) {
    return getPendingCallableInputs(id).parameters.value_or(
        std::vector<sun::types::TypePtr>{});
  }
  const auto& record = getCallableRecord(*this, id);
  const auto& signature = types->getCanonicalType(record.type);
  const auto receiver = getReceiverCount(*this, record);
  std::vector<sun::types::TypePtr> result;
  for (size_t i = receiver;
       i < signature.parameters.size() &&
       i < receiver + getDeclarationPrototype(id).getArgs().size();
       ++i) {
    result.push_back(types->getFrontendType(
        signature.parameters[i], i < record.lifetimes.parameters.size()
                                     ? record.lifetimes.parameters[i]
                                     : LifetimeContract{}));
  }
  return result;
}

bool SemanticAnalysisState::hasCallableParamTypes(DeclarationId id) const {
  return isCallablePrepared(id) ||
         getPendingCallableInputs(id).parameters.has_value();
}

void SemanticAnalysisState::setCallableParamTypes(
    DeclarationId id, std::vector<sun::types::TypePtr> types) {
  if (isCallablePrepared(id)) {
    requireSameTypes(getCallableParamTypes(id), types);
  } else {
    getPendingCallableInputs(id).parameters = std::move(types);
  }
}

sun::types::TypePtr SemanticAnalysisState::getCallableReturnType(
    DeclarationId id) const {
  if (!isCallablePrepared(id)) {
    return getPendingCallableInputs(id).result;
  }
  const auto& record = getCallableRecord(*this, id);
  return types->getFrontendType(types->getCanonicalType(record.type).result,
                                record.lifetimes.results.empty()
                                    ? LifetimeContract{}
                                    : record.lifetimes.results.front());
}

bool SemanticAnalysisState::hasCallableReturnType(DeclarationId id) const {
  return isCallablePrepared(id) || bool(getPendingCallableInputs(id).result);
}

void SemanticAnalysisState::setCallableReturnType(DeclarationId id,
                                                  sun::types::TypePtr type) {
  if (isCallablePrepared(id)) {
    requireSameType(getCallableReturnType(id), type);
  } else {
    getPendingCallableInputs(id).result = std::move(type);
  }
}

std::vector<sun::types::TypePtr>
SemanticAnalysisState::getCallableVariadicTypes(DeclarationId id) const {
  if (!isCallablePrepared(id)) {
    return getPendingCallableInputs(id).pack.value_or(
        std::vector<sun::types::TypePtr>{});
  }
  if (!getDeclarationPrototype(id).hasVariadicParam()) {
    return {};
  }
  const auto& record = getCallableRecord(*this, id);
  const auto& signature = types->getCanonicalType(record.type);
  std::vector<sun::types::TypePtr> result;
  for (size_t i = getReceiverCount(*this, record) +
                  getDeclarationPrototype(id).getArgs().size();
       i < signature.parameters.size(); ++i) {
    result.push_back(types->getFrontendType(
        signature.parameters[i], i < record.lifetimes.parameters.size()
                                     ? record.lifetimes.parameters[i]
                                     : LifetimeContract{}));
  }
  return result;
}

bool SemanticAnalysisState::hasCallableVariadicTypes(DeclarationId id) const {
  return (isCallablePrepared(id) &&
          getDeclarationPrototype(id).hasVariadicParam()) ||
         getPendingCallableInputs(id).pack.has_value();
}

void SemanticAnalysisState::setCallableVariadicTypes(
    DeclarationId id, std::vector<sun::types::TypePtr> types) {
  if (isCallablePrepared(id)) {
    requireSameTypes(getCallableVariadicTypes(id), types);
  } else {
    getPendingCallableInputs(id).pack = std::move(types);
  }
}

std::vector<Capture> SemanticAnalysisState::getCallableCaptures(
    DeclarationId id) const {
  if (!isCallablePrepared(id)) {
    return getPendingCallableInputs(id).captures;
  }
  std::vector<Capture> result;
  for (const auto& capture : getCallableRecord(*this, id).captures) {
    using program::CaptureMode;
    const bool borrowed = capture.mode == CaptureMode::Borrow ||
                          capture.mode == CaptureMode::BorrowMutable;
    const auto type =
        borrowed ? types->getCanonicalType(capture.type).element : capture.type;
    result.push_back(
        {declarationRegistry.getDeclarationRecord(capture.declaration).name,
         types->getFrontendType(type),
         borrowed                            ? CaptureKind::Borrow
         : capture.mode == CaptureMode::Move ? CaptureKind::Owned
                                             : CaptureKind::ByValue,
         capture.isConst, capture.declaration});
  }
  return result;
}

void SemanticAnalysisState::setCallableCaptures(
    DeclarationId id, const std::vector<Capture>& captures) {
  if (!isCallablePrepared(id)) {
    getPendingCallableInputs(id).captures = captures;
    return;
  }
  const auto prepared = getCallableCaptures(id);
  if (prepared.size() != captures.size()) {
    logAndThrowError("Cannot change a prepared callable environment");
  }
  for (size_t i = 0; i < prepared.size(); ++i) {
    if (prepared[i].declarationId != captures[i].declarationId ||
        prepared[i].kind != captures[i].kind ||
        prepared[i].isConst != captures[i].isConst) {
      logAndThrowError("Cannot change a prepared callable environment");
    }
    requireSameType(prepared[i].type, captures[i].type);
  }
}

bool SemanticAnalysisState::hasCallableClosure(DeclarationId id) const {
  return !getCallableCaptures(id).empty();
}

bool SemanticAnalysisState::hasCallableRefCaptures(DeclarationId id) const {
  for (const auto& capture : getCallableCaptures(id)) {
    if (capture.kind != CaptureKind::ByValue) {
      return true;
    }
  }
  return false;
}
}  // namespace sun::semantic_analysis
