# Embeds a binary archive for linking, preserving the output timestamp when unchanged.
file(READ "${INPUT_FILE}" bytes HEX)
string(REGEX REPLACE "(..)" "0x\\1," bytes "${bytes}")
file(READ "${RUNTIME_SOURCE}" runtime_source)
file(STRINGS "${ARCHIVE_INDEX}" linux_archives)
# Index Linux archives by target so the driver can fall back when one is absent.
set(linux_data "")
set(linux_lookup "")
foreach(path IN LISTS linux_archives)
    get_filename_component(target "${path}" NAME_WE)
    string(MAKE_C_IDENTIFIER "${target}" symbol)
    file(READ "${path}" contents HEX)
    string(REGEX REPLACE "(..)" "0x\\1," contents "${contents}")
    string(APPEND linux_data "const unsigned char ${symbol}[] = {${contents}};\n")
    string(APPEND linux_lookup "  if (target == \"${target}\") return {reinterpret_cast<const char*>(${symbol}), sizeof(${symbol})};\n")
endforeach()
set(source "// Generated archive contents; do not edit.
#include <llvm/ADT/StringRef.h>
namespace sun::driver {
namespace {
const unsigned char archive[] = {${bytes}};
${linux_data}
}
llvm::StringRef embeddedExceptionRuntime() {
  return {reinterpret_cast<const char*>(archive), sizeof(archive)};
}
llvm::StringRef embeddedLinuxExceptionRuntime([[maybe_unused]] llvm::StringRef target) {
${linux_lookup}  return {};
}
llvm::StringRef embeddedExceptionRuntimeSource() {
  return R\"SUN_RUNTIME(${runtime_source})SUN_RUNTIME\";
}
}
")
file(CONFIGURE OUTPUT "${OUTPUT_FILE}" CONTENT "@source@" @ONLY)
