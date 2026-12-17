// sz_logging_detail.hpp -- internal (non-installed) pieces of SzLogging:
// the per-registration slot native holds as `user_data`, the native entry
// point (an SzLogCallbackEx) and the native release hook (an SzLogRelease).
//
// Not part of the public API (src/core is a PRIVATE include directory). Exposed
// only so the test suite can drive the entry point and the release hook the way
// native does, covering the defensive paths native never takes (null
// arguments, out-of-range or OFF levels, a deactivated slot, a record shorter
// than the session field), and the native status mapping with the returns a
// test cannot provoke -- mirroring the Rust SDK's in-module unit tests.
#ifndef SENZING_SDK_CORE_SZ_LOGGING_DETAIL_HPP
#define SENZING_SDK_CORE_SZ_LOGGING_DETAIL_HPP

#include <atomic>
#include <string>
#include <utility>

#include "native_ffi.hpp"
#include "senzing/sdk/SzLogging.hpp"

namespace senzing::sdk::core::detail {

/// What native holds as one registration's `user_data`: the callback and
/// whether it may still be called. `active` is cleared when the registration is
/// destroyed, so the callback is not called again even by an invocation native
/// had already started on another thread. Native frees the slot through
/// ReleaseLogSlot, exactly once.
struct LogCallbackSlot {
    explicit LogCallbackSlot(SzLogCallback cb) : callback(std::move(cb)) {}
    std::atomic<bool> active{true};
    SzLogCallback callback;
};

/// Native entry point for every SDK registration and default callback
/// (matches ::SzLogCallbackEx). `userData` is that registration's own
/// LogCallbackSlot. Drops a null record or argument, an out-of-range or OFF
/// level, and records for an inactive slot. Reads the session only when the
/// record's size covers it. noexcept: exceptions thrown by the callback are
/// caught and discarded.
void OnLogRecord(const ::SzLogRecord* record, void* userData) noexcept;

/// Native release hook for every SDK registration and default callback
/// (matches ::SzLogRelease): deletes the LogCallbackSlot, and with it the
/// callback. Native calls it exactly once, when nothing can invoke the slot any
/// more. Null is ignored. noexcept: anything a captured object's destructor
/// throws is caught.
void ReleaseLogSlot(void* userData) noexcept;

/// Throws the error for a non-zero libSzLogging status or negative getter
/// return (`operation` names the native function). Port of the Rust SDK's
/// status_error:
///   -1    invalid argument                        -> SzBadInputException
///   -2    output could not be opened (kept)       -> SzBadInputException
///   -3    refused: process exit in progress       -> SzUnrecoverableException
///   other not documented                          -> SzException
[[noreturn]] void ThrowLogStatusError(int status, const std::string& operation);

/// Returns for 0 (ok); any other status throws via ThrowLogStatusError. Port of
/// the Rust SDK's check_status.
void CheckLogStatus(int status, const std::string& operation);

/// A native level getter's return as SzLogLevel: a negative value throws via
/// ThrowLogStatusError, a non-negative value outside SzLogLevel throws
/// SzException. Port of the Rust SDK's level_from_native.
SzLogLevel LogLevelFromNative(int value, const std::string& operation);

}  // namespace senzing::sdk::core::detail

#endif  // SENZING_SDK_CORE_SZ_LOGGING_DETAIL_HPP
