// SzLogging.cpp -- the static SzLogging interface, implemented over the
// Senzing 4.5.0 libSzLogging C API (libSzLogging.h, exported by libSz).
//
// Port of the Rust SDK's src/core/logging.rs (sz-rust-sdk v4.5.0). Logging is
// process-global native state with exactly one implementation, independent of
// every SzEnvironment, so SzLogging is a static interface: there is no
// instance, singleton or environment hook. Every function is at most one
// native call per native concept. There is no SDK registry,
// dispatch, cache or formatting: each registration passes its own permanent
// LogCallbackShell to native as `user_data`, with detail::OnLogCallback as the
// entry point.
//
// The only SDK-side state is the minimum needed for soundness on 4.5.0:
// (1) a per-thread callback depth (InsideLogCallback): native neither drains
// nor tolerates sink changes made from inside a callback, so the SDK must know
// when a destruction or a sink change happens there; (2) one process-wide
// mutex (detail::NativeSinkMutex) serializing the SDK's sink-touching native
// calls, because 4.5.0 locks only register/unregister while setDefaultCallback
// and SzLogging_setDefaultOutput replace sinks[0] and setDefaultFormatter its
// formatter unlocked (setLogLevel only reads the list); (3) the shell of the
// current default callback, so a replaced one can be released; and (4) a
// never-read list of the permanent shells (ParkLeakedShell) that keeps them
// reachable so LeakSanitizer does not report them.
//
// FFI ownership: native copies nothing it is given except the callback pointer
// and `user_data`. A shell given to native is NEVER freed: 4.5.0 ignores
// SzLogging_unregisterCallback once static destruction has started and never
// waits for callbacks running on other threads, so native may call it at any
// later time. The std::function inside it is destroyed exactly once, when the
// shell is released and idle (see LogCallbackShell in sz_logging_detail.hpp).
// `module`/`message` strings passed to OnLogCallback are native-owned,
// UTF-8, NUL-terminated and valid only for the call. File paths are passed as
// NUL-terminated UTF-8 (std::filesystem::path::u8string(), on every platform,
// as the Rust SDK does); native copies them.
//
// Functionality that needs Senzing >= 4.5.1 / 4.6.0 is stubbed; every stub is
// marked SZ-FUTURE(<C function>).
#include "senzing/sdk/SzLogging.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "native_ffi.hpp"
#include "senzing/sdk/SzException.hpp"
#include "sz_logging_detail.hpp"

namespace senzing::sdk::core {

namespace {

namespace fs = std::filesystem;

/// The error for functionality this SDK does not bind yet (it binds the
/// Senzing 4.5.0 logging API, whatever libSzLogging.h it is compiled against):
/// SzConfigurationException, because the fix is deploying a newer Senzing and
/// SDK (an installation/configuration matter), not bad input or a transient
/// failure.
SzConfigurationException RequiresNewerSenzing(const std::string& what) {
    return SzConfigurationException(what +
                                    " requires Senzing >= 4.5.1/4.6.0 support "
                                    "in this SDK (not implemented in this SDK "
                                    "version)");
}

using detail::InsideLogCallback;
using detail::LogCallbackShell;
using detail::NativeSinkMutex;
using detail::OnLogCallback;

/// Holds the SDK mutex around one native sink call (see NativeSinkMutex).
using SinkLock = std::lock_guard<std::recursive_mutex>;

/// How many OnLogCallback invocations are running on this thread. A trivially
/// destructible thread_local, so it is usable during thread teardown.
thread_local int t_callbackDepth = 0;

/// RAII increment of the per-thread callback depth.
class DepthGuard {
public:
    DepthGuard() noexcept { ++t_callbackDepth; }
    ~DepthGuard() { --t_callbackDepth; }
    DepthGuard(const DepthGuard&) = delete;
    DepthGuard& operator=(const DepthGuard&) = delete;
};

/// Refuses a sink-changing call made from inside a callback (4.5.0 would
/// rebuild the sink list native is iterating on this thread).
void RefuseInsideCallback(const std::string& operation) {
    if (InsideLogCallback()) {
        // SZ-FUTURE(GDEV-4960 sink changes from inside a callback)
        throw RequiresNewerSenzing(operation + " from inside a log callback");
    }
}

/// Keeps a permanent shell reachable for the rest of the process. Never read
/// and never freed: the list itself is a heap object held by a static pointer
/// so it outlives static destruction. Best effort: if the append cannot
/// allocate, the shell is simply leaked unreachable.
void ParkLeakedShell(LogCallbackShell* shell) noexcept {
    static std::mutex* const s_mutex = new std::mutex();
    static std::vector<LogCallbackShell*>* const s_leaked =
        new std::vector<LogCallbackShell*>();
    try {
        std::lock_guard<std::mutex> guard(*s_mutex);
        s_leaked->push_back(shell);
    } catch (...) {  // NOLINT(bugprone-empty-catch): best effort, see above
    }
}

/// A new permanent shell owning `callback`, parked BEFORE native sees it.
LogCallbackShell* NewParkedShell(SzLogCallback callback) {
    auto* shell = new LogCallbackShell(std::move(callback));
    ParkLeakedShell(shell);
    return shell;
}

/// The shell of the current default callback (null when the default output is
/// not an SDK callback). Guarded by NativeSinkMutex.
LogCallbackShell* g_defaultShell = nullptr;

/// Releases the shell of a replaced default callback, if any: deactivated at
/// once, its callback destroyed when idle. Called WITHOUT the SDK mutex, so the
/// callback's captures are not destroyed under it.
void ReleaseReplacedDefault(LogCallbackShell* replaced) noexcept {
    if (replaced != nullptr) {
        replaced->Release();
    }
}

/// Releases one accepted registration. Called exactly once per registration.
/// 1. Deactivate: native may keep calling the shell, but the callback is not
///    run again.
/// 2. Outside any callback, unregister under the SDK mutex. Inside a callback
///    leave the native registration in place: 4.5.0 would rebuild the sink
///    list native is iterating on this thread. Native also ignores the call
///    once static destruction has started.
///    SZ-FUTURE(SzLogging_registerCallbackEx release): unregister here too.
/// 3. Destroy the callback if nothing runs it; otherwise the last running
///    invocation destroys it. The shell itself stays (parked) for good.
void ReleaseShell(void* handle, LogCallbackShell* shell) noexcept {
    shell->Deactivate();
    if (!InsideLogCallback()) {
        const SinkLock lock(NativeSinkMutex());
        SzLogging_unregisterCallback(handle);
    }
    shell->DestroyCallbackIfIdle();
}

/// The SDK's registration handle: one native handle plus the shell passed to
/// native as `user_data`. Created EMPTY before the native registration (so the
/// only allocation that can fail happens while nothing is registered), then
/// handed the accepted registration with the noexcept Adopt().
class SzCoreLogRegistration final : public SzLogRegistration {
public:
    SzCoreLogRegistration() noexcept = default;

    ~SzCoreLogRegistration() override { Release(); }

    SzCoreLogRegistration(const SzCoreLogRegistration&) = delete;
    SzCoreLogRegistration& operator=(const SzCoreLogRegistration&) = delete;
    SzCoreLogRegistration(SzCoreLogRegistration&&) = delete;
    SzCoreLogRegistration& operator=(SzCoreLogRegistration&&) = delete;

    void SetLevel(SzLogLevel /*minLevel*/) override {
        // SZ-FUTURE(SzLogging_setCallbackLevel)
        throw RequiresNewerSenzing("SzLogging_setCallbackLevel");
    }

    [[nodiscard]] SzLogLevel Level() override {
        // SZ-FUTURE(SzLogging_getCallbackLevel)
        throw RequiresNewerSenzing("SzLogging_getCallbackLevel");
    }

    void Unregister() override { Release(); }

    /// Takes over an accepted native registration and its (parked) shell.
    /// Called once, on an empty registration; cannot fail.
    void Adopt(void* nativeHandle, LogCallbackShell* callbackShell) noexcept {
        handle_ = nativeHandle;
        shell_ = callbackShell;
    }

    void Leak() override {
        // The shell is already parked; it simply stays active for good.
        shell_ = nullptr;
        handle_ = nullptr;
    }

private:
    void Release() noexcept {
        if (shell_ != nullptr) {
            LogCallbackShell* const shell = std::exchange(shell_, nullptr);
            ReleaseShell(std::exchange(handle_, nullptr), shell);
        }
    }

    void* handle_{nullptr};
    LogCallbackShell* shell_{nullptr};
};

bool IsValidLevel(SzLogLevel level) noexcept {
    const auto value = static_cast<int32_t>(level);
    return value >= static_cast<int32_t>(SzLogLevel::Trace) &&
           value <= static_cast<int32_t>(SzLogLevel::Off);
}

bool IsValidFormat(SzLogFormat format) noexcept {
    const auto value = static_cast<int32_t>(format);
    return value >= static_cast<int32_t>(SzLogFormat::Legacy) &&
           value <= static_cast<int32_t>(SzLogFormat::Default);
}

void ValidateLevel(SzLogLevel level) {
    if (!IsValidLevel(level)) {
        throw SzBadInputException("invalid log level value " +
                                  std::to_string(static_cast<int32_t>(level)));
    }
}

void ValidateFormat(SzLogFormat format) {
    if (!IsValidFormat(format)) {
        throw SzBadInputException("invalid log format value " +
                                  std::to_string(static_cast<int32_t>(format)));
    }
}

void ValidateRegistration(const SzLogCallbackOptions& options,
                          const SzLogCallback& callback) {
    if (!callback) {
        throw SzBadInputException("log callback is empty");
    }
    ValidateLevel(options.MinLevel());
    ValidateFormat(options.Format());
}

/// `path` as UTF-8: the native bytes on POSIX, converted from UTF-16 on
/// Windows (path::string() would use the ANSI code page there).
std::string Utf8Path(const fs::path& path) {
    const std::u8string text = path.u8string();
    // char8_t and char share size and representation; char may alias anything.
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

/// Argument validation for a file output on Senzing 4.5.0, whose
/// SzLogging_setDefaultOutput returns no status: opens `path` in native's own
/// mode -- write, create, truncate ("wb", as 4.5.0's
/// basic_file_sink_mt(path, true) does first) -- so a file native cannot open
/// is reported as SzBadInputException BEFORE the default output (and a default
/// callback) is touched, instead of an ERROR on the previous output. An
/// append-only file (macOS UF_APPEND, Linux chattr +a) therefore fails here as
/// it fails in native. Truncating is harmless: native truncates anyway.
/// Missing parent directories are created first, as native (spdlog) does.
// SZ-FUTURE(int SzLogging_setDefaultOutput): remove once the status return
// lands (-2: the output could not be opened).
void CheckLogFileWritable(const fs::path& path) {
    const auto cannotOpen = [&path](const std::error_code& ec) {
        return SzBadInputException("cannot open log file " + Utf8Path(path) +
                                   ": " + ec.message());
    };
    if (path.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        if (ec) {
            throw cannotOpen(ec);
        }
    }
    // Opens the file `path` names, in the platform's native path encoding (as
    // the Rust SDK's OpenOptions does); native gets the same path as UTF-8.
#ifdef _WIN32
    std::FILE* file = ::_wfopen(path.c_str(), L"wb");
#else
    std::FILE* file = std::fopen(path.c_str(), "wb");
#endif
    if (file == nullptr) {
        throw cannotOpen(std::error_code(errno, std::generic_category()));
    }
    std::fclose(file);
}

/// The native SZ_LOG_OUTPUT_FILE path for `output`, validated: non-empty, no
/// NUL, not append mode, and openable.
std::string NativeFilePath(const SzLogOutput& output) {
    if (output.IsAppend()) {
        // SZ-FUTURE(SZ_LOG_OUTPUT_FILE_APPEND)
        throw RequiresNewerSenzing(
            "SzLogging_setDefaultOutput append mode "
            "(SZ_LOG_OUTPUT_FILE_APPEND)");
    }
    const fs::path& path = output.Path();
    if (path.empty()) {
        throw SzBadInputException("log file path is empty");
    }
    std::string text = Utf8Path(path);
    if (text.find('\0') != std::string::npos) {
        throw SzBadInputException("log file path contains a NUL byte");
    }
    CheckLogFileWritable(path);
    return text;
}

/// The native SZ_LOG_OUTPUT_* type for `output`; for a file, also its
/// validated native path (validated, and opened once, outside the SDK mutex).
int NativeOutputType(const SzLogOutput& output, std::string& path) {
    switch (output.OutputType()) {
        case SzLogOutputType::Stderr:
            return SZ_LOG_OUTPUT_STDERR;
        case SzLogOutputType::Stdout:
            return SZ_LOG_OUTPUT_STDOUT;
        case SzLogOutputType::Null:
            return SZ_LOG_OUTPUT_NULL;
        case SzLogOutputType::File:
            path = NativeFilePath(output);
            return SZ_LOG_OUTPUT_FILE;
        case SzLogOutputType::Callback:
            break;
    }
    throw SzBadInputException(
        "SzLogOutput::Callback() is reported by GetDefaultOutput only; use "
        "SetDefaultCallback to install a callback");
}

}  // namespace

// ---- detail (declared in sz_logging_detail.hpp) ----

bool detail::InsideLogCallback() noexcept { return t_callbackDepth > 0; }

std::recursive_mutex& detail::NativeSinkMutex() noexcept {
    // Never destroyed: a registration may be released in a static destructor.
    static std::recursive_mutex* const s_mutex = new std::recursive_mutex();
    return *s_mutex;
}

void detail::ThrowLogStatusError(int status, const char* operation) {
    const std::string op{operation};
    switch (status) {
        case -1:
            throw SzBadInputException(op + ": invalid argument");
        case -2:
            throw SzBadInputException(
                op +
                ": the output could not be opened; the previous output is "
                "kept");
        case -3:
            throw SzUnrecoverableException(
                op + ": refused, process exit in progress");
        default:
            throw SzException(op + ": unexpected return " +
                              std::to_string(status));
    }
}

void detail::CheckLogStatus(int status, const char* operation) {
    if (status != 0) {
        ThrowLogStatusError(status, operation);
    }
}

SzLogLevel detail::LogLevelFromNative(int value, const char* operation) {
    if (value < 0) {
        ThrowLogStatusError(value, operation);
    }
    const auto level = static_cast<SzLogLevel>(value);
    if (!IsValidLevel(level)) {
        throw SzException(std::string{operation} + ": unexpected level " +
                          std::to_string(value));
    }
    return level;
}

/// Native entry point for every SDK registration. `userData` is that
/// registration's own permanent shell; nothing here is shared between
/// registrations.
// The signature is fixed by ::SzLogCallback (cppcheck constParameterCallback).
void detail::OnLogCallback(
    int level, const char* moduleName, const char* message,
    // cppcheck-suppress [constParameterCallback,constParameterPointer]
    void* userData) noexcept {
    if (moduleName == nullptr || message == nullptr || userData == nullptr) {
        return;
    }
    // Out of range, or OFF (a filter value, never a message level): drop.
    if (level < static_cast<int>(SzLogLevel::Trace) ||
        level >= static_cast<int>(SzLogLevel::Off)) {
        return;
    }
    // A shell given to native is never freed, so it is live whenever native
    // calls it; Invoke skips a released shell.
    auto* shell = static_cast<LogCallbackShell*>(userData);
    // SZ-FUTURE(SzLogging_registerCallbackEx record timestamp / thread id)
    const SzLogRecord record{static_cast<SzLogLevel>(level), moduleName,
                             message};
    // The depth covers the callback AND its destruction by Invoke, so a
    // registration destroyed by its captures follows the inside-callback rules.
    const DepthGuard depth;
    shell->Invoke(record);
}

}  // namespace senzing::sdk::core

// ---- SzLogging (static interface, declared in senzing/sdk/SzLogging.hpp) ----

namespace senzing::sdk {

using core::LogCallbackShell;
using core::NativeFilePath;
using core::NewParkedShell;
using core::RefuseInsideCallback;
using core::ReleaseReplacedDefault;
using core::RequiresNewerSenzing;
using core::SinkLock;
using core::SzCoreLogRegistration;
using core::ValidateFormat;
using core::ValidateLevel;
using core::ValidateRegistration;
using core::detail::NativeSinkMutex;
using core::detail::OnLogCallback;

std::unique_ptr<SzLogRegistration> SzLogging::RegisterCallback(
    const SzLogCallbackOptions& options, SzLogCallback callback) {
    RefuseInsideCallback("registering a log callback");
    ValidateRegistration(options, callback);
    // Allocate everything BEFORE the native call: once native accepts the
    // registration, nothing may throw until a handle owns it (a bad_alloc there
    // would leave native calling a callback no handle can release).
    auto registration = std::make_unique<SzCoreLogRegistration>();
    LogCallbackShell* const shell = NewParkedShell(std::move(callback));
    void* handle = nullptr;
    {
        const SinkLock lock(NativeSinkMutex());
        handle = SzLogging_registerCallbackWithFormat(
            &OnLogCallback, shell, static_cast<int>(options.MinLevel()),
            static_cast<int>(options.Format()));
    }
    if (handle == nullptr) {
        // Native refused, so it never calls the shell: destroy the callback
        // now (the parked shell stays). Level/format are validated and the
        // callback is non-null, so native refuses only when it is shutting
        // down (process exit) or out of memory.
        shell->Release();
        throw SzUnrecoverableException(
            "SzLogging_registerCallbackWithFormat: registration refused "
            "(process exit in progress)");
    }
    registration->Adopt(handle, shell);  // noexcept
    return registration;
}

std::unique_ptr<SzLogRegistration> SzLogging::RegisterThreadLocalCallback(
    const SzLogCallbackOptions& /*options*/, SzLogCallback /*callback*/) {
    // SZ-FUTURE(GDEV-4960 thread-local delivery): 4.5.0's
    // SzLogging_registerThreadLocalCallback accepts the registration but never
    // delivers to it (it compares mismatched thread ids), so refuse instead of
    // registering a sink that never fires. Once fixed, register through
    // SzLogging_registerCallbackEx with SZ_LOG_SCOPE_THREAD (any format).
    throw RequiresNewerSenzing(
        "thread-local log delivery (SzLogging_registerThreadLocalCallback, "
        "GDEV-4960 fix)");
}

void SzLogging::SetDefaultCallback(const SzLogCallbackOptions& options,
                                   SzLogCallback callback) {
    RefuseInsideCallback("SetDefaultCallback");
    ValidateRegistration(options, callback);
    // The shell is permanent like every shell given to native; the callback
    // it replaces is deactivated and destroyed once idle.
    // SZ-FUTURE(SzLogging_setDefaultCallbackEx release)
    LogCallbackShell* const shell = NewParkedShell(std::move(callback));
    LogCallbackShell* replaced = nullptr;
    {
        const SinkLock lock(NativeSinkMutex());
        // The return value is always null (no handle: this IS the default).
        SzLogging_setDefaultCallback(&OnLogCallback, shell,
                                     static_cast<int>(options.MinLevel()));
        if (options.Format() != SzLogFormat::Legacy) {
            // setDefaultCallback installs LEGACY; apply the requested format.
            // SZ-FUTURE(SzLogging_setDefaultCallbackEx): one call sets both.
            SzLogging_setDefaultFormatter(static_cast<int>(options.Format()));
        }
        replaced = std::exchange(core::g_defaultShell, shell);
    }
    ReleaseReplacedDefault(replaced);
}

void SzLogging::SetDefaultOutput(const SzLogOutput& output) {
    RefuseInsideCallback("SetDefaultOutput");
    std::string path;  // empty: no path argument
    const int nativeType = core::NativeOutputType(output, path);
    LogCallbackShell* replaced = nullptr;
    {
        const SinkLock lock(NativeSinkMutex());
        // SZ-FUTURE(int SzLogging_setDefaultOutput): check the result with
        // core::detail::CheckLogStatus (int from 4.5.1 / 4.6.0 headers). 4.5.0
        // returns void; a file that cannot be opened is caught by
        // NativeFilePath.
        SzLogging_setDefaultOutput(nativeType,
                                   path.empty() ? nullptr : path.c_str());
        // The output replaced the default sink, so a default callback is no
        // longer the default: release it.
        replaced = std::exchange(core::g_defaultShell, nullptr);
    }
    ReleaseReplacedDefault(replaced);
}

SzLogOutput SzLogging::GetDefaultOutput() {
    // SZ-FUTURE(SzLogging_getDefaultOutput)
    throw RequiresNewerSenzing("SzLogging_getDefaultOutput");
}

void SzLogging::SetDefaultFormat(SzLogFormat format) {
    RefuseInsideCallback("SetDefaultFormat");
    ValidateFormat(format);
    // SZ-FUTURE(int SzLogging_setDefaultFormatter): check the result with
    // core::detail::CheckLogStatus. The 4.5.1 / 4.6.0 headers return int;
    // 4.5.0 returns void, so it is ignored.
    const SinkLock lock(NativeSinkMutex());
    SzLogging_setDefaultFormatter(static_cast<int>(format));
}

SzLogFormat SzLogging::GetDefaultFormat() {
    // SZ-FUTURE(SzLogging_getDefaultFormatter)
    throw RequiresNewerSenzing("SzLogging_getDefaultFormatter");
}

void SzLogging::SetDefaultLogLevel(SzLogLevel level) {
    ValidateLevel(level);
    // Safe at any time, also inside a callback: 4.5.0 only reads the sink list
    // here and sets atomic levels; the SDK mutex keeps that read from
    // interleaving with the SDK's own sink writers (re-entered, not
    // deadlocked, when native logs into a callback on the thread that holds
    // it).
    // SZ-FUTURE(int SzLogging_setLogLevel): core::detail::CheckLogStatus on the
    // result. The 4.5.1 / 4.6.0 headers return int; 4.5.0 returns void, so it
    // is ignored.
    const SinkLock lock(NativeSinkMutex());
    SzLogging_setLogLevel(static_cast<int>(level));
}

SzLogLevel SzLogging::GetDefaultLogLevel() {
    // SZ-FUTURE(SzLogging_getDefaultLogLevel)
    throw RequiresNewerSenzing("SzLogging_getDefaultLogLevel");
}

SzLogLevel SzLogging::GetEffectiveLogLevel() {
    // 4.5.0 returns a level; from 4.5.1 / 4.6.0 also -3 during process exit.
    // Serialized like SetDefaultLogLevel, so it never observes a level another
    // SDK call is recomputing.
    int value = 0;
    {
        const SinkLock lock(NativeSinkMutex());
        value = SzLogging_getLogLevel();
    }
    return core::detail::LogLevelFromNative(value, "SzLogging_getLogLevel");
}

}  // namespace senzing::sdk
