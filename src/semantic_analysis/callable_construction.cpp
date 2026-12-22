/** @file Reads completed callable signatures and retains only unfinished inputs.
 */
#include "semantic_analysis/callable_construction.h"

#include "semantic_analysis/declarations/records/callable_declaration_record.h"
#include "semantic_analysis/semantic_analysis_state.h"

/** Resolves callable construction without retaining completed signature copies.
 */
namespace sun::semantic_analysis {
/** Implementation details for canonical callable reads. */
namespace {
/** Read a registered callable, or report a mismatched declaration kind. */
const CallableDeclarationRecord& callableRecord(
    const SemanticAnalysisState& state, const ast::PrototypeAST& prototype) {
  const auto id = state.declarationRegistry.getDeclarationId(prototype);
  const auto* record = dynamic_cast<const CallableDeclarationRecord*>(
      &state.declarationRegistry.getDeclarationRecord(id));
  if (!record) {
    logAndThrowError("Declaration is not callable");
  }
  return *record;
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
    if (!expected[i] || !actual[i] || !expected[i]->equals(*actual[i])) {
      logAndThrowError("Cannot change a prepared callable signature");
    }
  }
}

/** Count the implicit receiver preceding a method's explicit parameters. */
size_t receiverCount(const SemanticAnalysisState& state,
                     const CallableDeclarationRecord& record) {
  return !record.parameters.empty() &&
         state.declarationRegistry
                 .getDeclarationRecord(record.parameters.front())
                 .name == "this";
}
}  // namespace

bool CallableConstructionAccess::isPrepared() const {
  const auto id = state_.declarationRegistry.getDeclarationId(prototype_);
  if (!id) {
    return false;
  }
  const auto prepared = bool(callableRecord(state_, prototype_).type);
  if (state_.declarationRegistry.getDeclarationState(id) ==
      DeclarationState::Failed) {
    logAndThrowError("Callable declaration previously failed");
  }
  if (prepared && !state_.declarationRegistry.isDeclarationDeclared(id)) {
    logAndThrowError("Callable declaration is not ready");
  }
  return prepared;
}

const CallableConstructionData& CallableConstructionAccess::pending() const {
  static const CallableConstructionData empty;
  const auto id = state_.declarationRegistry.getDeclarationId(prototype_);
  const auto found = state_.pendingCallables.find(id);
  return found == state_.pendingCallables.end() ? empty : found->second;
}

CallableConstructionData& CallableConstructionAccess::pending() {
  const auto id = state_.declarationRegistry.getDeclarationId(prototype_);
  if (!id) {
    logAndThrowError("Callable inputs require a reserved declaration");
  }
  if (!mutableState_) {
    logAndThrowError("Cannot change read-only callable inputs");
  }
  return mutableState_->pendingCallables[id];
}

std::vector<sun::types::TypePtr>
CallableConstructionAccess::getResolvedParamTypes() const {
  if (!isPrepared()) {
    return pending().parameters.value_or(std::vector<sun::types::TypePtr>{});
  }
  const auto& record = callableRecord(state_, prototype_);
  const auto& signature = state_.types->getCanonicalType(record.type);
  const auto receiver = receiverCount(state_, record);
  std::vector<sun::types::TypePtr> result;
  for (size_t i = receiver; i < signature.parameters.size() &&
                            i < receiver + prototype_.getArgs().size();
       ++i) {
    result.push_back(state_.types->getFrontendType(
        signature.parameters[i], i < record.lifetimes.parameters.size()
                                     ? record.lifetimes.parameters[i]
                                     : LifetimeContract{}));
  }
  return result;
}

bool CallableConstructionAccess::hasResolvedParamTypes() const {
  return isPrepared() || pending().parameters.has_value();
}

void CallableConstructionAccess::setResolvedParamTypes(
    std::vector<sun::types::TypePtr> types) {
  if (isPrepared()) {
    requireSameTypes(getResolvedParamTypes(), types);
  } else {
    pending().parameters = std::move(types);
  }
}

sun::types::TypePtr CallableConstructionAccess::getResolvedReturnType() const {
  if (!isPrepared()) {
    return pending().result;
  }
  const auto& record = callableRecord(state_, prototype_);
  return state_.types->getFrontendType(
      state_.types->getCanonicalType(record.type).result,
      record.lifetimes.results.empty() ? LifetimeContract{}
                                       : record.lifetimes.results.front());
}

bool CallableConstructionAccess::hasResolvedReturnType() const {
  return isPrepared() || bool(pending().result);
}

void CallableConstructionAccess::setResolvedReturnType(
    sun::types::TypePtr type) {
  if (isPrepared()) {
    requireSameTypes({getResolvedReturnType()}, {type});
  } else {
    pending().result = std::move(type);
  }
}

std::vector<sun::types::TypePtr>
CallableConstructionAccess::getResolvedVariadicTypes() const {
  if (!isPrepared()) {
    return pending().pack.value_or(std::vector<sun::types::TypePtr>{});
  }
  if (!prototype_.hasVariadicParam()) {
    return {};
  }
  const auto& record = callableRecord(state_, prototype_);
  const auto& signature = state_.types->getCanonicalType(record.type);
  std::vector<sun::types::TypePtr> result;
  for (size_t i = receiverCount(state_, record) + prototype_.getArgs().size();
       i < signature.parameters.size(); ++i) {
    result.push_back(state_.types->getFrontendType(
        signature.parameters[i], i < record.lifetimes.parameters.size()
                                     ? record.lifetimes.parameters[i]
                                     : LifetimeContract{}));
  }
  return result;
}

bool CallableConstructionAccess::hasResolvedVariadicTypes() const {
  return (isPrepared() && prototype_.hasVariadicParam()) ||
         pending().pack.has_value();
}

void CallableConstructionAccess::setResolvedVariadicTypes(
    std::vector<sun::types::TypePtr> types) {
  if (isPrepared()) {
    requireSameTypes(getResolvedVariadicTypes(), types);
  } else {
    pending().pack = std::move(types);
  }
}

std::vector<Capture> CallableConstructionAccess::getCaptures() const {
  if (!isPrepared()) {
    return pending().captures;
  }
  std::vector<Capture> result;
  for (const auto& capture : callableRecord(state_, prototype_).captures) {
    using program::CaptureMode;
    const bool borrowed = capture.mode == CaptureMode::Borrow ||
                          capture.mode == CaptureMode::BorrowMutable;
    const auto type = borrowed
                          ? state_.types->getCanonicalType(capture.type).element
                          : capture.type;
    result.push_back(
        {state_.declarationRegistry.getDeclarationRecord(capture.declaration)
             .name,
         state_.types->getFrontendType(type),
         borrowed                            ? CaptureKind::Borrow
         : capture.mode == CaptureMode::Move ? CaptureKind::Owned
                                             : CaptureKind::ByValue,
         capture.isConst, capture.declaration});
  }
  return result;
}

void CallableConstructionAccess::setCaptures(
    const std::vector<Capture>& captures) {
  if (!isPrepared()) {
    pending().captures = captures;
    return;
  }
  const auto prepared = getCaptures();
  if (prepared.size() != captures.size()) {
    logAndThrowError("Cannot change a prepared callable environment");
  }
  for (size_t i = 0; i < prepared.size(); ++i) {
    if (prepared[i].declarationId != captures[i].declarationId ||
        prepared[i].kind != captures[i].kind ||
        prepared[i].isConst != captures[i].isConst) {
      logAndThrowError("Cannot change a prepared callable environment");
    }
    requireSameTypes({prepared[i].type}, {captures[i].type});
  }
}

bool CallableConstructionAccess::hasClosure() const {
  return !getCaptures().empty();
}

bool CallableConstructionAccess::hasRefCaptures() const {
  for (const auto& capture : getCaptures()) {
    if (capture.kind != CaptureKind::ByValue) {
      return true;
    }
  }
  return false;
}
}  // namespace sun::semantic_analysis
