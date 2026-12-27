// sz_helpers.hpp -- internal helpers for the native call pattern.
//
// Centralizes: (1) the last-exception read + throw on failure, and (2) the
// "copy heap char* response into std::string then SzHelper_free" idiom.
//
// The v5 C API reports every failure, of any module, through ONE thread-local
// last exception (SzEnvironment_getLastException*), read on the failing thread
// right after the failing call.
#ifndef SENZING_SDK_CORE_SZ_HELPERS_HPP
#define SENZING_SDK_CORE_SZ_HELPERS_HPP

#include <cstdint>
#include <string>

#include "native_ffi.hpp"
#include "senzing/sdk/SzException.hpp"

namespace senzing::sdk::core {

/// If `returnCode` is non-zero, reads this thread's last exception (code +
/// message), clears it, maps the code to the appropriate SzException subclass,
/// and throws. No-op on success.
void CheckReturnCode(int64_t returnCode);

/// `text` as the NUL-terminated string the C API takes; valid as long as `text`.
/// Every string argument (except the log file path, checked in SzLogging.cpp) goes through here. Throws SzBadInputException if
/// `text` contains a NUL: the engine would see only the part before it, e.g.
/// another record's ID.
const char* CString(const std::string& text);

/// Checks `result.returnCode` (freeing the response on failure) and returns
/// the response as a std::string, freed via SzHelper_free.
std::string TakeResult(SzStringResult result);

/// Copies a library-owned heap `response` string into a std::string and frees
/// it via SzHelper_free. `response` may be null (treated as empty).
std::string TakeResponse(char* response);

}  // namespace senzing::sdk::core

#endif  // SENZING_SDK_CORE_SZ_HELPERS_HPP
