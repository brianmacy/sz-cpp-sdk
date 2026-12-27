// SzLogging.cpp -- the static SzLogging interface, implemented over the v5
// libSzLogging C API (libSzLogging.h, exported by libSz).
//
// Port of the Rust SDK's src/core/logging.rs (sz-rust-sdk v5-multi-repo).
// Logging is process-global native state with exactly one implementation,
// independent of every SzEnvironment, so SzLogging is a static interface:
// there is no instance, singleton or environment hook. Every function is at
// most one native call per native concept. There is no SDK registry, dispatch,
// cache or formatting: each registration passes its own LogCallbackSlot to
// native as `user_data`, with detail::OnLogRecord as the entry point and
// detail::ReleaseLogSlot as the release hook.
//
// v5 native owns the end of every slot's life (the Ex registrations' release
// hook): it calls ReleaseLogSlot exactly once, after the registration is
// removed and no invocation of it is in flight (on the thread that finishes
// the last one, when the removal happened inside a callback). So every call
// is allowed at any time, from any thread, including from inside a callback,
// and the SDK keeps no per-thread or leaked-slot state.
//
// FFI ownership: the LogCallbackSlot is the SDK's until native accepts the
// registration (a refused registration never calls release), then native's.
// The record and its strings passed to OnLogRecord are native-owned, UTF-8,
// NUL-terminated and valid only for the call. File paths are passed as
// NUL-terminated UTF-8 (std::filesystem::path::u8string(), on every platform,
// as the Rust SDK does); native copies them.
#include "senzing/sdk/SzLogging.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "native_ffi.hpp"
#include "senzing/sdk/SzException.hpp"
#include "sz_helpers.hpp"
#include "sz_logging_detail.hpp"

namespace senzing::sdk::core {

namespace {

namespace fs = std::filesystem;

using CallbackSlot = detail::LogCallbackSlot;
using detail::CheckLogStatus;
using detail::OnLogRecord;
using detail::ReleaseLogSlot;

/// The SDK's registration handle: one native handle plus the slot passed to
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

    void SetLevel(SzLogLevel minLevel) override {
        RequireRegistered("SetLevel");
        CheckLogStatus(
            SzLogging_setCallbackLevel(handle_, static_cast<int>(minLevel)),
            "SzLogging_setCallbackLevel");
    }

    [[nodiscard]] SzLogLevel Level() override {
        RequireRegistered("Level");
        return detail::LogLevelFromNative(SzLogging_getCallbackLevel(handle_),
                                          "SzLogging_getCallbackLevel");
    }

    void Unregister() override { Release(); }

    /// Takes ownership of an accepted native registration and its slot. Called
    /// once, on an empty registration; cannot fail.
    void Adopt(void* nativeHandle, CallbackSlot* callbackSlot) noexcept {
        handle_ = nativeHandle;
        slot_ = callbackSlot;
    }

    void Leak() override {
        // Native keeps the registration, and with it the slot, for the rest of
        // the process; nothing is left for the SDK to do.
        slot_ = nullptr;
        handle_ = nullptr;
    }

private:
    void RequireRegistered(const char* operation) const {
        if (handle_ == nullptr) {
            throw SzBadInputException(
                std::string{"SzLogRegistration::"} + operation +
                ": the registration was unregistered or leaked");
        }
    }

    /// Deactivates the slot and unregisters; native then releases the slot
    /// (before this returns, outside any callback; when the last in-flight
    /// invocation returns, inside one). Neither member is touched after the
    /// unregister call: the release hook can destroy this registration itself
    /// (a callback that captured its own registration's only owner).
    void Release() noexcept {
        CallbackSlot* slot = std::exchange(slot_, nullptr);
        void* handle = std::exchange(handle_, nullptr);
        if (slot == nullptr) {
            return;
        }
        slot->active.store(false, std::memory_order_release);
        // An accepted handle, unregistered exactly once: -1 cannot happen; on
        // -3 (process exit) native keeps the registration and leaks the slot,
        // which is all that is left to do then.
        static_cast<void>(SzLogging_unregisterCallback(handle));
    }

    void* handle_{nullptr};
    CallbackSlot* slot_{nullptr};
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

/// One SzLogging_registerCallbackEx registration in `scope`.
std::unique_ptr<SzLogRegistration> RegisterScoped(
    const SzLogCallbackOptions& options, SzLogCallback callback,
    SzLogScope scope) {
    ValidateRegistration(options, callback);
    // Allocate everything BEFORE the native call: once native accepts the
    // registration, nothing may throw until a handle owns it.
    auto slot = std::make_unique<CallbackSlot>(std::move(callback));
    auto registration = std::make_unique<SzCoreLogRegistration>();
    void* handle = SzLogging_registerCallbackEx(
        &OnLogRecord, slot.get(), &ReleaseLogSlot,
        static_cast<int>(options.MinLevel()),
        static_cast<int>(options.Format()), static_cast<int>(scope));
    if (handle == nullptr) {
        // Native refused, so it never calls release: the unique_ptr frees the
        // slot. Level/format are validated and the callback is non-null, so
        // native refuses only once process exit has started.
        throw SzUnrecoverableException(
            "SzLogging_registerCallbackEx: registration refused (process exit "
            "in progress)");
    }
    registration->Adopt(handle, slot.release());  // noexcept
    return registration;
}

/// `path` as UTF-8: the native bytes on POSIX, converted from UTF-16 on
/// Windows (path::string() would use the ANSI code page there).
std::string Utf8Path(const fs::path& path) {
    const std::u8string text = path.u8string();
    // char8_t and char share size and representation; char may alias anything.
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

/// The native path for a file output, validated: non-empty and no NUL (which
/// would silently truncate it).
std::string NativeFilePath(const SzLogOutput& output) {
    const fs::path& path = output.Path();
    if (path.empty()) {
        throw SzBadInputException("log file path is empty");
    }
    std::string text = Utf8Path(path);
    if (text.find('\0') != std::string::npos) {
        throw SzBadInputException("log file path contains a NUL byte");
    }
    return text;
}

/// A path native returned (UTF-8) as a filesystem path.
fs::path PathFromUtf8(const std::string& text) {
    // char and char8_t share size and representation.
    return fs::path(std::u8string(text.begin(), text.end()));
}

}  // namespace

// ---- detail (declared in sz_logging_detail.hpp) ----

void detail::ThrowLogStatusError(int status, const std::string& operation) {
    switch (status) {
        case -1:
            throw SzBadInputException(operation + ": invalid argument");
        case -2:
            throw SzBadInputException(
                operation +
                ": the output could not be opened; the previous output is "
                "kept");
        case -3:
            throw SzUnrecoverableException(
                operation + ": refused, process exit in progress");
        default:
            throw SzException(operation + ": unexpected return " +
                              std::to_string(status));
    }
}

void detail::CheckLogStatus(int status, const std::string& operation) {
    if (status != 0) {
        ThrowLogStatusError(status, operation);
    }
}

SzLogLevel detail::LogLevelFromNative(int value, const std::string& operation) {
    if (value < 0) {
        ThrowLogStatusError(value, operation);
    }
    const auto level = static_cast<SzLogLevel>(value);
    if (!IsValidLevel(level)) {
        throw SzException(operation + ": unexpected level " +
                          std::to_string(value));
    }
    return level;
}

/// Native entry point for every SDK registration. `userData` is that
/// registration's own slot; nothing here is shared between registrations.
// The signature is fixed by ::SzLogCallbackEx (cppcheck constParameterCallback).
void detail::OnLogRecord(
    const ::SzLogRecord* record,
    // cppcheck-suppress [constParameterCallback,constParameterPointer]
    void* userData) noexcept {
    if (record == nullptr || userData == nullptr ||
        record->module == nullptr || record->message == nullptr) {
        return;
    }
    // Out of range, or OFF (a filter value, never a message level): drop.
    const int level = record->level;
    if (level < static_cast<int>(SzLogLevel::Trace) ||
        level >= static_cast<int>(SzLogLevel::Off)) {
        return;
    }
    // Native frees the slot only through ReleaseLogSlot, after this
    // invocation has returned.
    const auto* slot = static_cast<const CallbackSlot*>(userData);
    if (!slot->active.load(std::memory_order_acquire)) {
        return;
    }
    // The session is appended: an older libSz's record is shorter. This is
    // SZ_LOG_RECORD_HAS_SESSION, spelled with ::SzLogRecord (the macro's
    // unqualified name would find senzing::sdk::SzLogRecord here).
    std::optional<std::string_view> session;
    if (record->size >=
            offsetof(::SzLogRecord, session) + sizeof(const char*) &&
        record->session != nullptr) {
        session = record->session;
    }
    const SzLogRecord entry{static_cast<SzLogLevel>(level),
                            record->module,
                            record->message,
                            record->timestamp_ns,
                            record->thread_id,
                            session};
    try {
        slot->callback(entry);
    } catch (...) {  // NOLINT(bugprone-empty-catch): never propagate to native
    }
}

void detail::ReleaseLogSlot(void* userData) noexcept {
    // A captured object's throwing destructor terminates the process (C++
    // destructors are noexcept); there is nothing else to catch here.
    delete static_cast<CallbackSlot*>(userData);
}

}  // namespace senzing::sdk::core

// ---- SzLogging (static interface, declared in senzing/sdk/SzLogging.hpp) ----

namespace senzing::sdk {

namespace fs = std::filesystem;

using core::CallbackSlot;
using core::NativeFilePath;
using core::PathFromUtf8;
using core::RegisterScoped;
using core::ValidateFormat;
using core::ValidateLevel;
using core::ValidateRegistration;
using core::detail::CheckLogStatus;
using core::detail::OnLogRecord;
using core::detail::ReleaseLogSlot;
using core::detail::ThrowLogStatusError;

std::unique_ptr<SzLogRegistration> SzLogging::RegisterCallback(
    const SzLogCallbackOptions& options, SzLogCallback callback) {
    return RegisterScoped(options, std::move(callback), SZ_LOG_SCOPE_PROCESS);
}

std::unique_ptr<SzLogRegistration> SzLogging::RegisterThreadLocalCallback(
    const SzLogCallbackOptions& options, SzLogCallback callback) {
    return RegisterScoped(options, std::move(callback), SZ_LOG_SCOPE_THREAD);
}

void SzLogging::SetDefaultCallback(const SzLogCallbackOptions& options,
                                   SzLogCallback callback) {
    ValidateRegistration(options, callback);
    auto slot = std::make_unique<CallbackSlot>(std::move(callback));
    const int status = SzLogging_setDefaultCallbackEx(
        &OnLogRecord, slot.get(), &ReleaseLogSlot,
        static_cast<int>(options.MinLevel()),
        static_cast<int>(options.Format()));
    if (status == 0) {
        // Native owns the slot: it releases it when the default is replaced.
        static_cast<void>(slot.release());
        return;
    }
    // Refused (-1 / -3): native never calls release; the unique_ptr frees it.
    ThrowLogStatusError(status, "SzLogging_setDefaultCallbackEx");
}

void SzLogging::SetDefaultOutput(const SzLogOutput& output) {
    switch (output.OutputType()) {
        case SzLogOutputType::Stderr:
            CheckLogStatus(
                SzLogging_setDefaultOutput(SZ_LOG_OUTPUT_STDERR, nullptr),
                "SzLogging_setDefaultOutput");
            return;
        case SzLogOutputType::Stdout:
            CheckLogStatus(
                SzLogging_setDefaultOutput(SZ_LOG_OUTPUT_STDOUT, nullptr),
                "SzLogging_setDefaultOutput");
            return;
        case SzLogOutputType::Null:
            CheckLogStatus(
                SzLogging_setDefaultOutput(SZ_LOG_OUTPUT_NULL, nullptr),
                "SzLogging_setDefaultOutput");
            return;
        case SzLogOutputType::File: {
            const std::string path = NativeFilePath(output);
            const int type = output.IsAppend() ? SZ_LOG_OUTPUT_FILE_APPEND
                                               : SZ_LOG_OUTPUT_FILE;
            // -2: native could not open it (and logged an ERROR to the
            // previous output, which it keeps). The message names the path.
            CheckLogStatus(SzLogging_setDefaultOutput(type, core::CString(path)),
                           "SzLogging_setDefaultOutput(" + path + ")");
            return;
        }
        case SzLogOutputType::Callback:
            break;
    }
    throw SzBadInputException(
        "SzLogOutput::Callback() is reported by GetDefaultOutput only; use "
        "SetDefaultCallback to install a callback");
}

SzLogOutput SzLogging::GetDefaultOutput() {
    const std::string operation = "SzLogging_getDefaultOutput";
    std::size_t required = 0;
    int output = SzLogging_getDefaultOutput(nullptr, 0, &required);
    std::string buffer;
    // The output can change between calls: retry until the buffer covers the
    // current path.
    while (required > buffer.size()) {
        buffer.assign(required, '\0');
        output =
            SzLogging_getDefaultOutput(buffer.data(), buffer.size(), &required);
    }
    const auto file = [&buffer, &operation](bool append) {
        const auto nul = buffer.find('\0');
        if (nul == std::string::npos) {
            throw SzException(operation + ": path is not NUL-terminated");
        }
        const fs::path path = PathFromUtf8(buffer.substr(0, nul));
        return append ? SzLogOutput::AppendFile(path) : SzLogOutput::File(path);
    };
    switch (output) {
        case SZ_LOG_OUTPUT_STDERR:
            return SzLogOutput::Stderr();
        case SZ_LOG_OUTPUT_STDOUT:
            return SzLogOutput::Stdout();
        case SZ_LOG_OUTPUT_NULL:
            return SzLogOutput::Null();
        case SZ_LOG_OUTPUT_CALLBACK:
            return SzLogOutput::Callback();
        case SZ_LOG_OUTPUT_FILE:
            return file(false);
        case SZ_LOG_OUTPUT_FILE_APPEND:
            return file(true);
        default:
            ThrowLogStatusError(output, operation);
    }
}

void SzLogging::SetDefaultFormat(SzLogFormat format) {
    ValidateFormat(format);
    CheckLogStatus(SzLogging_setDefaultFormatter(static_cast<int>(format)),
                   "SzLogging_setDefaultFormatter");
}

SzLogFormat SzLogging::GetDefaultFormat() {
    const std::string operation = "SzLogging_getDefaultFormatter";
    const int value = SzLogging_getDefaultFormatter();
    if (value < 0) {
        ThrowLogStatusError(value, operation);
    }
    const auto format = static_cast<SzLogFormat>(value);
    if (!core::IsValidFormat(format)) {
        throw SzException(operation + ": unexpected format " +
                          std::to_string(value));
    }
    return format;
}

void SzLogging::SetDefaultLogLevel(SzLogLevel level) {
    ValidateLevel(level);
    CheckLogStatus(SzLogging_setLogLevel(static_cast<int>(level)),
                   "SzLogging_setLogLevel");
}

SzLogLevel SzLogging::GetDefaultLogLevel() {
    return core::detail::LogLevelFromNative(SzLogging_getDefaultLogLevel(),
                                            "SzLogging_getDefaultLogLevel");
}

SzLogLevel SzLogging::GetEffectiveLogLevel() {
    return core::detail::LogLevelFromNative(SzLogging_getLogLevel(),
                                            "SzLogging_getLogLevel");
}

}  // namespace senzing::sdk
