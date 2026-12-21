// sz_helpers.hpp -- internal helpers for the native call pattern.
//
// Centralizes: (1) the per-module last-exception read + throw on failure, and
// (2) the "copy heap char* response into std::string then SzHelper_free" idiom.
//
// EMPIRICAL FINDING (verified via scratchpad probe against libSz 4.4.0):
//   <Prefix>_getLastException(buf, size) returns the number of bytes copied
//   INCLUDING the trailing NUL (returnedLen == strlen + 1; buf[returnedLen-1]
//   == '\0'). We still bound the read with strnlen over the buffer size so a
//   missing terminator can never run past the buffer.
#ifndef SENZING_SDK_CORE_SZ_HELPERS_HPP
#define SENZING_SDK_CORE_SZ_HELPERS_HPP

#include <cstdint>
#include <memory>
#include <string>

#include "native_ffi.hpp"
#include "senzing/sdk/SzException.hpp"

namespace senzing::sdk::core {

/// Identifies which native module's last-exception accessors to consult when a
/// call fails. Last-exception state is per-module and thread-local in libSz.
enum class SzModule { Engine, Config, ConfigMgr, Diagnostic, Product };

/// Reads the last error code for `module` (via <Prefix>_getLastExceptionCode).
int64_t GetLastExceptionCode(SzModule module);

/// Reads the last error message for `module` (NUL-terminated, UTF-8).
std::string GetLastException(SzModule module);

/// Clears the last error state for `module`.
void ClearLastException(SzModule module);

/// If `returnCode` is non-zero, reads the module's last exception (code +
/// message), clears it, maps the code to the appropriate SzException subclass,
/// and throws. No-op on success.
void CheckReturnCode(int64_t returnCode, SzModule module);

/// Owns a library-allocated heap response; frees it with SzHelper_free.
using SzResponsePtr = std::unique_ptr<char, decltype(&SzHelper_free)>;

/// Takes ownership of a library-owned heap `response` string FIRST (so it is
/// freed via SzHelper_free on every path, including the error path), then
/// applies CheckReturnCode(returnCode, module), then copies the response into a
/// std::string. `response` may be null (treated as empty). Use ONLY for
/// SzPointerResult string responses -- never for config/export handles.
std::string TakeResponse(int64_t returnCode, char* response, SzModule module);

}  // namespace senzing::sdk::core

#endif  // SENZING_SDK_CORE_SZ_HELPERS_HPP
