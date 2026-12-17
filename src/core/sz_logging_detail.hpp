// sz_logging_detail.hpp -- internal (non-installed) pieces of SzLogging:
// the per-registration shell native holds as `user_data`, the native-callback
// trampoline, the per-thread "inside a callback" depth and the SDK mutex that
// serializes native sink calls.
//
// Not part of the public API (src/core is a PRIVATE include directory). Exposed
// only so the test suite can drive the trampoline the way native does, covering
// the defensive paths native never takes (null arguments, out-of-range or OFF
// levels, a released shell), the shell's state machine under concurrency, and
// the native status mapping with the returns
// 4.5.0 never produces -- mirroring the Rust SDK's in-module unit tests.
#ifndef SENZING_SDK_CORE_SZ_LOGGING_DETAIL_HPP
#define SENZING_SDK_CORE_SZ_LOGGING_DETAIL_HPP

#include <atomic>
#include <cstddef>
#include <mutex>
#include <optional>
#include <utility>

#include "senzing/sdk/SzLogging.hpp"

namespace senzing::sdk::core::detail {

/// What native holds as one registration's `user_data`: a PERMANENT shell
/// around the callback. Native may call a shell after the SDK unregistered it
/// (Senzing 4.5.0 ignores SzLogging_unregisterCallback once static destruction
/// has started, and never waits for callbacks running on other threads), so a
/// shell handed to native is never freed: it is leaked on purpose (a few dozen
/// bytes per registration) and parked so LeakSanitizer does not report it. The
/// callback it owns IS destroyed, exactly once, as soon as the shell is
/// released and no invocation is running it.
///
/// State machine. `state_` is ONE atomic word: bit 0 is RELEASED, the rest
/// counts the invocations in flight (kOneCall per invocation). Every operation
/// is a seq_cst RMW or load of that word, so all of them sit in one
/// modification order and each RMW sees the value right before it.
///   Invoke:  prev = fetch_add(kOneCall); run the callback only if prev had
///            RELEASED clear; last = fetch_sub(kOneCall); if last ==
///            (kOneCall | RELEASED) -- this was the only invocation in flight
///            and the shell is released -- TakeCallback().
///   Release: fetch_or(RELEASED) (Deactivate), then, if a load shows no
///            invocation in flight, TakeCallback() (DestroyCallbackIfIdle).
///   TakeCallback: if taken_.exchange(true) returned false, reset callback_
///   (destroying the std::function and its captures).
///
/// Why the callback is destroyed exactly once and never touched afterwards:
///   1. Only TakeCallback destroys it, and only the caller whose exchange of
///      taken_ returned false resets it; every later exchange returns true. So
///      it is destroyed at most once.
///   2. Never while running: an invocation runs it only between its fetch_add
///      (which saw RELEASED clear, so it precedes the fetch_or in the
///      modification order) and its fetch_sub. While it runs, the count is >= 1
///      in every value after its fetch_add, so the releaser's load sees a count
///      > 0 and another invocation's fetch_sub cannot see exactly kOneCall (its
///      own). Hence no TakeCallback can happen while any invocation runs it.
///   3. Never invoked after it is destroyed: a TakeCallback that succeeded
///      happened after RELEASED was set (both takers check it), and every
///      fetch_add after the fetch_or sees RELEASED and skips the callback.
///   4. Destroyed at least once (no leak of the callback): after the fetch_or,
///      either the releaser's load sees count 0 and takes, or some invocations
///      are in flight; the last of them to finish moves the count from 1 to 0
///      with RELEASED set, sees exactly (kOneCall | RELEASED) and takes.
/// A late invocation (native still calling the released shell) only touches
/// `state_` (the shell is permanent) and may attempt a take that finds it
/// already taken.
///
/// Two separate atomics (an `active` flag plus an in-flight counter) are NOT
/// enough: an invocation whose decrement reaches zero before the flag is
/// cleared can then read the flag as cleared and destroy the callback while a
/// newer invocation, which read the flag before it was cleared, still runs it.
/// One word makes "count reached zero" and "released" a single observation.
class LogCallbackShell {
public:
    /// The destructor runs only for a shell native never held (tests); a shell
    /// given to native is parked and never destroyed.
    explicit LogCallbackShell(SzLogCallback cb) : callback_(std::move(cb)) {}
    ~LogCallbackShell() = default;

    LogCallbackShell(const LogCallbackShell&) = delete;
    LogCallbackShell& operator=(const LogCallbackShell&) = delete;
    LogCallbackShell(LogCallbackShell&&) = delete;
    LogCallbackShell& operator=(LogCallbackShell&&) = delete;

    /// Runs the callback for `record` unless the shell is released, then
    /// destroys the callback if this was the last invocation of a released
    /// shell. Exceptions from the callback are caught and discarded. The
    /// caller (OnLogCallback) has raised the per-thread callback depth, so a
    /// registration destroyed by the callback or its captures follows the
    /// inside-a-callback rules.
    void Invoke(const SzLogRecord& record) noexcept {
        const std::size_t before = state_.fetch_add(kOneCall);
        if ((before & kReleased) == 0) {
            // Engaged: no take can happen while this invocation is counted
            // and saw RELEASED clear (see the proof above).
            try {
                (*callback_)(record);
            } catch (...) {  // NOLINT(bugprone-empty-catch): never to native
            }
        }
        if (state_.fetch_sub(kOneCall) == (kOneCall | kReleased)) {
            TakeCallback();
        }
    }

    /// Stops all future invocations (idempotent). Does not destroy anything.
    void Deactivate() noexcept { state_.fetch_or(kReleased); }

    /// Destroys the callback now if the shell is released and nothing is
    /// running it; otherwise the last running invocation destroys it.
    void DestroyCallbackIfIdle() noexcept {
        const std::size_t now = state_.load();
        if ((now & kReleased) != 0 && now / kOneCall == 0) {
            TakeCallback();
        }
    }

    /// Deactivate() then DestroyCallbackIfIdle().
    void Release() noexcept {
        Deactivate();
        DestroyCallbackIfIdle();
    }

    /// False once Deactivate() ran.
    [[nodiscard]] bool IsActive() const noexcept {
        return (state_.load() & kReleased) == 0;
    }

    /// False once the callback was taken for destruction.
    [[nodiscard]] bool HasCallback() const noexcept { return !taken_.load(); }

private:
    static constexpr std::size_t kReleased = 1;
    static constexpr std::size_t kOneCall = 2;

    void TakeCallback() noexcept {
        if (!taken_.exchange(true)) {
            callback_.reset();
        }
    }

    std::atomic<std::size_t> state_{0};
    std::atomic<bool> taken_{false};
    std::optional<SzLogCallback> callback_;
};

/// Native entry point for every SDK registration (matches ::SzLogCallback).
/// `userData` is that registration's own LogCallbackShell. Drops records with a
/// null argument, an out-of-range level or OFF; otherwise raises the per-thread
/// callback depth and calls LogCallbackShell::Invoke (which drops records for a
/// released shell). noexcept: callback exceptions are caught and discarded.
void OnLogCallback(int level, const char* moduleName, const char* message,
                   void* userData) noexcept;

/// True while this thread runs a callback registered through this SDK.
bool InsideLogCallback() noexcept;

/// The process-wide SDK mutex that serializes every SDK call into native that
/// reads or rebuilds native's sink list (register, unregister,
/// SetDefaultCallback/Output/Format/LogLevel, GetEffectiveLogLevel): Senzing
/// 4.5.0 locks its registry only in add/remove, while setDefaultCallback and
/// SzLogging_setDefaultOutput replace sinks[0] and setDefaultFormatter its
/// formatter with no lock (setLogLevel and getLogLevel only read the list and
/// atomic levels, serialized so they never interleave with those writers).
/// Recursive on purpose: native may log synchronously into a callback on the
/// thread that holds it, and that callback may call SetDefaultLogLevel or
/// GetEffectiveLogLevel (allowed inside callbacks); those re-enter it on the
/// same thread instead of deadlocking. Every other sink call is refused inside
/// a callback before it locks. Never destroyed (usable during static
/// destruction). The SDK never runs user code under it except what native
/// itself calls synchronously.
std::recursive_mutex& NativeSinkMutex() noexcept;

/// Throws the error for a non-zero libSzLogging status or negative getter
/// return (`operation` names the native function). Port of the Rust SDK's
/// status_error:
///   -1    invalid argument                        -> SzBadInputException
///   -2    output could not be opened (kept)       -> SzBadInputException
///   -3    refused: process exit in progress       -> SzUnrecoverableException
///   other not documented                          -> SzException
[[noreturn]] void ThrowLogStatusError(int status, const char* operation);

/// Returns for 0 (ok); any other status throws via ThrowLogStatusError. For the
/// `int` setter returns of Senzing >= 4.5.1 / 4.6.0 (the 4.5.0 setters return
/// `void`, so nothing calls it yet). Port of the Rust SDK's check_status.
void CheckLogStatus(int status, const char* operation);

/// A native level getter's return as SzLogLevel: a negative value throws via
/// ThrowLogStatusError, a non-negative value outside SzLogLevel throws
/// SzException. Port of the Rust SDK's level_from_native.
SzLogLevel LogLevelFromNative(int value, const char* operation);

}  // namespace senzing::sdk::core::detail

#endif  // SENZING_SDK_CORE_SZ_LOGGING_DETAIL_HPP
