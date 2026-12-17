// SzLoggingNativeTest.cpp -- SzLogging tests against the REAL native
// libSzLogging (no mocks). Port of the Rust SDK's tests/sz_logging_test.rs
// (sz-rust-sdk v4.5.0); C# has no SzLogging yet.
//
// Written for the Senzing 4.5.0 API and its usage rule: registrations and
// default-output changes happen only while nothing else logs (no engine is
// initialized, or before init / after Destroy()). Logging is process-global
// native state, so every fixture silences the default output on SetUp and
// resets output, format and level on TearDown (CTest also runs each test in its
// own process).
//
// Deterministic native message without an engine: native
// SzLogging_setDefaultOutput with a file path that cannot be opened logs
// `Failed to create file log sink for '<path>': ...` at ERROR, on the calling
// thread, and keeps the previous output. The SDK's SetDefaultOutput rejects
// such a path before the native call, so EmitError() calls the native function
// directly. The path embeds a marker so each test can tell its messages apart.
//
// DISABLED_ tests need Senzing >= 4.5.1 / 4.6.0 (GDEV-4960); enable them once
// that native ships and the SZ-FUTURE stubs are wired up.
#include <gtest/gtest.h>
#include <unistd.h>

#ifdef __APPLE__
#include <sys/stat.h>  // chflags, UF_APPEND
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "libSzLogging.h"  // native ABI: only for EmitError() (see header)
#include "senzing/sdk/SzEngine.hpp"
#include "senzing/sdk/SzException.hpp"
#include "senzing/sdk/SzLogging.hpp"
#include "senzing/sdk/core/SzCoreEnvironment.hpp"
#include "sz_logging_detail.hpp"  // internal: drives the trampoline directly
#include "sz_test_repo.hpp"

namespace {

namespace fs = std::filesystem;

using senzing::sdk::SzBadInputException;
using senzing::sdk::SzConfigurationException;
using senzing::sdk::SzEngine;
using senzing::sdk::SzException;
using senzing::sdk::SzLogCallbackOptions;
using senzing::sdk::SzLogEntry;
using senzing::sdk::SzLogFormat;
using senzing::sdk::SzLogFormats;
using senzing::sdk::SzLogging;
using senzing::sdk::SzLogLevel;
using senzing::sdk::SzLogOutput;
using senzing::sdk::SzLogRecord;
using senzing::sdk::SzLogRegistration;
using senzing::sdk::core::SzCoreEnvironment;

constexpr const char* kNewer = "requires Senzing >= 4.5.1/4.6.0";
constexpr const char* kSinkFailure = "Failed to create file log sink";

/// Asserts that `action` throws the "requires a newer Senzing" stub error
/// (SzConfigurationException) naming `function`.
void ExpectRequiresNewer(const std::function<void()>& action,
                         const std::string& function) {
    try {
        action();
        ADD_FAILURE() << "expected SzConfigurationException for " << function;
    } catch (const SzConfigurationException& e) {
        const std::string text = e.what();
        EXPECT_NE(text.find(kNewer), std::string::npos) << text;
        EXPECT_NE(text.find(function), std::string::npos) << text;
    }
}

/// A scratch directory unique to this process.
fs::path ScratchDir() {
    const fs::path dir = fs::temp_directory_path() /
                         ("sz-cpp-logging-test-" + std::to_string(::getpid()));
    fs::create_directories(dir);
    return dir;
}

/// A file path native cannot open: its parent is a regular file (spdlog creates
/// missing parent directories, so a missing directory would be created).
fs::path UnopenablePath(const std::string& marker) {
    const fs::path blocker = ScratchDir() / "not-a-directory";
    std::ofstream{blocker}.flush();
    return blocker / (marker + ".log");
}

/// Makes native log one ERROR containing `marker`, on the calling thread; the
/// previous default output is kept. Calls native directly: the SDK rejects an
/// unopenable path before native sees it.
void EmitError(const std::string& marker) {
    const std::string path = UnopenablePath(marker).string();
    SzLogging_setDefaultOutput(SZ_LOG_OUTPUT_FILE, path.c_str());
}

/// Thread-safe sink of copied records shared with a callback.
struct Collector {
    std::mutex mutex;
    std::vector<SzLogEntry> entries;

    void Add(const SzLogRecord& record) {
        std::lock_guard<std::mutex> guard(mutex);
        entries.push_back(record.ToEntry());
    }

    std::vector<SzLogEntry> Take() {
        std::lock_guard<std::mutex> guard(mutex);
        return std::exchange(entries, {});
    }

    /// The messages that contain `marker`.
    std::vector<std::string> Messages(const std::string& marker) {
        std::vector<std::string> out;
        for (const auto& entry : Take()) {
            if (entry.Message.find(marker) != std::string::npos) {
                out.push_back(entry.Message);
            }
        }
        return out;
    }
};

/// A callback that records into `collector`.
std::function<void(const SzLogRecord&)> Into(
    const std::shared_ptr<Collector>& collector) {
    return [collector](const SzLogRecord& record) { collector->Add(record); };
}

/// Sets a flag when destroyed: observes when a callback is freed. Capture it
/// through a shared_ptr so std::function copies share one instance.
struct DropFlag {
    explicit DropFlag(std::shared_ptr<std::atomic<bool>> flag)
        : flag_(std::move(flag)) {}
    ~DropFlag() { flag_->store(true); }
    DropFlag(const DropFlag&) = delete;
    DropFlag& operator=(const DropFlag&) = delete;

private:
    std::shared_ptr<std::atomic<bool>> flag_;
};

/// Silences the default output and resets output, format and level afterwards.
/// SetDefaultOutput does not count as user configuration (VerboseLogging still
/// applies); SetDefaultFormat / SetDefaultLogLevel do, for the rest of the
/// process.
void QuietLogging() { SzLogging::SetDefaultOutput(SzLogOutput::Null()); }

/// Set once ResetLogging() ran: native logging is user-configured for the rest
/// of this process. CTest runs each test in its own process, so it is false at
/// the start of every test there; it is true when the binary runs several
/// logging tests in one process.
bool g_userConfigured = false;

void ResetLogging() {
    g_userConfigured = true;
    try {
        SzLogging::SetDefaultOutput(SzLogOutput::Stderr());
        SzLogging::SetDefaultFormat(SzLogFormat::Legacy);
        SzLogging::SetDefaultLogLevel(SzLogLevel::Error);
    } catch (const std::exception& e) {
        ADD_FAILURE() << "logging reset failed: " << e.what();
    }
}

class SzLoggingNativeTest : public ::testing::Test {
protected:
    void SetUp() override { QuietLogging(); }
    void TearDown() override { ResetLogging(); }
};

// ---- registration ----

TEST_F(SzLoggingNativeTest, TestRegisterDeliversAndDestroyFreesCallback) {
    auto collector = std::make_shared<Collector>();
    auto registration =
        SzLogging::RegisterCallback(SzLogLevel::Error, Into(collector));
    ASSERT_NE(registration, nullptr);
    EXPECT_EQ(collector.use_count(), 2) << "the callback holds a copy";

    EmitError("register-drop-1");
    const auto entries = collector->Take();
    ASSERT_EQ(entries.size(), 1U);
    EXPECT_EQ(entries[0].Level, SzLogLevel::Error);
    EXPECT_NE(entries[0].Message.find(kSinkFailure), std::string::npos)
        << entries[0].Message;
    EXPECT_NE(entries[0].Message.find("register-drop-1"), std::string::npos);
    EXPECT_FALSE(entries[0].Module.empty());
    EXPECT_TRUE(entries[0].ThreadHash.has_value()) << entries[0].Module;

    // Outside a callback, destruction unregisters and then frees the callback.
    registration.reset();
    EXPECT_EQ(collector.use_count(), 1) << "callback destroyed";
    EmitError("register-drop-2");
    EXPECT_TRUE(collector->Take().empty());
}

TEST_F(SzLoggingNativeTest, TestFormatsForRegisteredCallbacks) {
    std::vector<std::pair<SzLogFormat, std::shared_ptr<Collector>>> sinks;
    std::vector<std::unique_ptr<SzLogRegistration>> registrations;
    for (const SzLogFormat format : SzLogFormats) {
        auto collector = std::make_shared<Collector>();
        registrations.push_back(SzLogging::RegisterCallback(
            SzLogCallbackOptions(SzLogLevel::Error).WithFormat(format),
            Into(collector)));
        sinks.emplace_back(format, collector);
    }
    auto defaults = std::make_shared<Collector>();
    registrations.push_back(
        SzLogging::RegisterCallback(SzLogLevel::Error, Into(defaults)));
    EmitError("formats");
    registrations.clear();

    const auto defaultMessages = defaults->Messages("formats");
    ASSERT_EQ(defaultMessages.size(), 1U);
    EXPECT_EQ(defaultMessages[0].rfind(kSinkFailure, 0), 0U)
        << "default options are BARE: " << defaultMessages[0];

    for (const auto& [format, collector] : sinks) {
        const auto messages = collector->Messages("formats");
        ASSERT_EQ(messages.size(), 1U) << ToString(format);
        const std::string& message = messages[0];
        switch (format) {
            case SzLogFormat::Legacy:
                EXPECT_NE(message.find("] ERR: Failed to create file log sink"),
                          std::string::npos)
                    << "LEGACY is `<time> [module:hash] SEV: msg`: " << message;
                break;
            case SzLogFormat::Jsonl: {
                const auto json = nlohmann::json::parse(message);
                EXPECT_TRUE(json.at("timestamp").is_string()) << message;
                EXPECT_NE(json.at("message").get<std::string>().find("formats"),
                          std::string::npos)
                    << message;
                break;
            }
            case SzLogFormat::Bare:
            case SzLogFormat::Default:
                // DEFAULT delivers the message only to a registered callback.
                EXPECT_EQ(message.rfind(kSinkFailure, 0), 0U) << message;
                break;
        }
    }
}

TEST_F(SzLoggingNativeTest, TestLevelFilteringAndEffectiveLevel) {
    SzLogging::SetDefaultLogLevel(SzLogLevel::Error);
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Error);

    auto calls = std::make_shared<std::atomic<int>>(0);
    auto critical = SzLogging::RegisterCallback(
        SzLogLevel::Critical, [calls](const SzLogRecord&) { ++*calls; });
    EmitError("filtered");
    EXPECT_EQ(calls->load(), 0) << "ERROR is below CRITICAL";

    auto debug = SzLogging::RegisterCallback(SzLogLevel::Debug,
                                             [](const SzLogRecord&) {});
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Debug)
        << "min over sinks";
    debug.reset();
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Error);
    critical.reset();
}

TEST_F(SzLoggingNativeTest, TestRegistrationSetLevelAndLevelAreStubbed) {
    auto registration = SzLogging::RegisterCallback(SzLogLevel::Error,
                                                    [](const SzLogRecord&) {});
    ExpectRequiresNewer([&] { registration->SetLevel(SzLogLevel::Trace); },
                        "SzLogging_setCallbackLevel");
    ExpectRequiresNewer([&] { (void)registration->Level(); },
                        "SzLogging_getCallbackLevel");
}

TEST_F(SzLoggingNativeTest, TestUnregisterIsIdempotent) {
    auto collector = std::make_shared<Collector>();
    auto registration =
        SzLogging::RegisterCallback(SzLogLevel::Error, Into(collector));
    registration->Unregister();
    EXPECT_EQ(collector.use_count(), 1) << "freed by Unregister()";
    registration->Unregister();  // no-op
    EmitError("unregistered");
    EXPECT_TRUE(collector->Take().empty());
    registration.reset();  // destructor after Unregister(): no-op
}

TEST_F(SzLoggingNativeTest, TestLeakKeepsCallbackRegistered) {
    // The leaked callback stays registered for the rest of this process; it
    // only appends to a collector it co-owns, so it is harmless to later tests
    // run in the same process (level ERROR never lowers their effective level
    // below the ERROR default they assert).
    auto collector = std::make_shared<Collector>();
    auto registration =
        SzLogging::RegisterCallback(SzLogLevel::Error, Into(collector));
    registration->Leak();
    registration.reset();  // does NOT unregister
    EXPECT_EQ(collector.use_count(), 2) << "never freed";
    EmitError("leaked");
    EXPECT_EQ(collector->Messages("leaked").size(), 1U);
}

TEST_F(SzLoggingNativeTest, TestInvalidArgumentsAreBadInput) {
    EXPECT_THROW((void)SzLogging::RegisterCallback(SzLogLevel::Error, nullptr),
                 SzBadInputException);
    EXPECT_THROW(SzLogging::SetDefaultCallback(SzLogLevel::Error, nullptr),
                 SzBadInputException);
    const auto badLevel = static_cast<SzLogLevel>(7);
    const auto badFormat = static_cast<SzLogFormat>(-1);
    const auto noop = [](const SzLogRecord&) {};
    EXPECT_THROW((void)SzLogging::RegisterCallback(badLevel, noop),
                 SzBadInputException);
    EXPECT_THROW((void)SzLogging::RegisterCallback(
                     SzLogCallbackOptions(SzLogLevel::Error, badFormat), noop),
                 SzBadInputException);
    EXPECT_THROW(SzLogging::SetDefaultCallback(badLevel, noop),
                 SzBadInputException);
    EXPECT_THROW(SzLogging::SetDefaultFormat(badFormat), SzBadInputException);
    EXPECT_THROW(SzLogging::SetDefaultLogLevel(badLevel), SzBadInputException);
    EXPECT_THROW(SzLogging::SetDefaultLogLevel(static_cast<SzLogLevel>(-1)),
                 SzBadInputException);
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Error)
        << "nothing reached native";
}

// ---- stubs (Senzing >= 4.5.1 / 4.6.0) ----

TEST_F(SzLoggingNativeTest, TestDefaultGettersAreStubbed) {
    ExpectRequiresNewer([] { (void)SzLogging::GetDefaultOutput(); },
                        "SzLogging_getDefaultOutput");
    ExpectRequiresNewer([] { (void)SzLogging::GetDefaultFormat(); },
                        "SzLogging_getDefaultFormatter");
    ExpectRequiresNewer([] { (void)SzLogging::GetDefaultLogLevel(); },
                        "SzLogging_getDefaultLogLevel");
}

TEST_F(SzLoggingNativeTest, TestRecordTimestampAndThreadIDAreNull) {
    struct Fields {
        bool timestamp = true;
        bool timestampNs = true;
        bool threadID = true;
        int calls = 0;
    };
    auto fields = std::make_shared<Fields>();
    auto registration = SzLogging::RegisterCallback(
        SzLogLevel::Error, [fields](const SzLogRecord& r) {
            fields->timestamp = r.Timestamp().has_value();
            fields->timestampNs = r.TimestampNs().has_value();
            fields->threadID = r.ThreadID().has_value();
            ++fields->calls;
        });
    EmitError("record-fields");
    registration.reset();
    EXPECT_EQ(fields->calls, 1);
    EXPECT_FALSE(fields->timestamp);
    EXPECT_FALSE(fields->timestampNs);
    EXPECT_FALSE(fields->threadID);
}

TEST_F(SzLoggingNativeTest, TestThreadLocalRequiresNewerSenzing) {
    SzLogging::SetDefaultLogLevel(SzLogLevel::Error);
    const std::string tl = "SzLogging_registerThreadLocalCallback, GDEV-4960";
    auto freed = std::make_shared<std::atomic<bool>>(false);
    {
        auto flag = std::make_shared<DropFlag>(freed);
        ExpectRequiresNewer(
            [&] {
                (void)SzLogging::RegisterThreadLocalCallback(
                    SzLogLevel::Trace,
                    [keep = std::move(flag)](const SzLogRecord&) {});
            },
            tl);
    }
    EXPECT_TRUE(freed->load()) << "the refused callback is destroyed";
    ExpectRequiresNewer(
        [] {
            (void)SzLogging::RegisterThreadLocalCallback(
                SzLogCallbackOptions(SzLogLevel::Info, SzLogFormat::Legacy),
                [](const SzLogRecord&) {});
        },
        tl);
    ExpectRequiresNewer(
        [] { (void)SzLogging::CaptureThreadLogs(SzLogLevel::Error); }, tl);
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Error)
        << "nothing was registered natively (TRACE would lower it)";
}

// ---- default output ----

TEST_F(SzLoggingNativeTest, TestDefaultOutputArgumentErrors) {
    EXPECT_THROW(SzLogging::SetDefaultOutput(SzLogOutput::Callback()),
                 SzBadInputException)
        << "Callback is get-only";
    EXPECT_THROW(SzLogging::SetDefaultOutput(SzLogOutput::File("")),
                 SzBadInputException)
        << "empty path";
    EXPECT_THROW(SzLogging::SetDefaultOutput(
                     SzLogOutput::File(std::string{"a\0b.log", 7})),
                 SzBadInputException)
        << "NUL byte";
    const fs::path path = ScratchDir() / "append.log";
    fs::remove(path);
    ExpectRequiresNewer(
        [&] { SzLogging::SetDefaultOutput(SzLogOutput::AppendFile(path)); },
        "SZ_LOG_OUTPUT_FILE_APPEND");
    EXPECT_FALSE(fs::exists(path)) << "the stub does not touch the file";
}

TEST_F(SzLoggingNativeTest, TestDefaultOutputUnopenableFileIsBadInput) {
    auto collector = std::make_shared<Collector>();
    auto registration =
        SzLogging::RegisterCallback(SzLogLevel::Error, Into(collector));
    const fs::path path = UnopenablePath("rejected");
    try {
        SzLogging::SetDefaultOutput(SzLogOutput::File(path));
        ADD_FAILURE() << "expected SzBadInputException";
    } catch (const SzBadInputException& e) {
        EXPECT_NE(std::string{e.what()}.find("rejected.log"), std::string::npos)
            << "names the path: " << e.what();
    }
    registration.reset();
    EXPECT_TRUE(collector->Take().empty())
        << "rejected before native: no ERROR is logged";
}

TEST_F(SzLoggingNativeTest, TestDefaultOutputDirectoryPathIsBadInput) {
    // The parent exists, but the path itself is a directory: the open fails.
    const fs::path dir = ScratchDir() / "a-directory";
    fs::create_directories(dir);
    try {
        SzLogging::SetDefaultOutput(SzLogOutput::File(dir));
        ADD_FAILURE() << "expected SzBadInputException";
    } catch (const SzBadInputException& e) {
        EXPECT_NE(std::string{e.what()}.find("cannot open log file"),
                  std::string::npos)
            << e.what();
        EXPECT_NE(std::string{e.what()}.find("a-directory"), std::string::npos)
            << e.what();
    }
}

/// An append-only file passes an append-mode check, but native opens with
/// truncate and fails, keeping the previous output. The SDK's check uses
/// native's mode, so it throws BEFORE the default callback is released, and
/// the default callback keeps receiving records. macOS only (UF_APPEND is
/// settable by the file's owner; Linux chattr +a needs CAP_LINUX_IMMUTABLE).
TEST_F(SzLoggingNativeTest, TestDefaultOutputAppendOnlyFileKeepsDefault) {
#ifdef __APPLE__
    /// Sets UF_APPEND on `path`; clears it on every path out of the test.
    class AppendOnlyGuard {
    public:
        explicit AppendOnlyGuard(fs::path file) : path_(std::move(file)) {
            std::ofstream{path_}.flush();
            set_ = ::chflags(path_.c_str(), UF_APPEND) == 0;
        }
        ~AppendOnlyGuard() {
            ::chflags(path_.c_str(), 0);
            std::error_code ec;
            fs::remove(path_, ec);
        }
        AppendOnlyGuard(const AppendOnlyGuard&) = delete;
        AppendOnlyGuard& operator=(const AppendOnlyGuard&) = delete;
        [[nodiscard]] bool IsSet() const { return set_; }

    private:
        fs::path path_;
        bool set_{false};
    };
    auto collector = std::make_shared<Collector>();
    SzLogging::SetDefaultCallback(SzLogLevel::Error, Into(collector));
    const fs::path path = ScratchDir() / "append-only.log";
    const AppendOnlyGuard guard(path);
    ASSERT_TRUE(guard.IsSet()) << "chflags(UF_APPEND) failed: " << errno;
    try {
        SzLogging::SetDefaultOutput(SzLogOutput::File(path));
        ADD_FAILURE() << "expected SzBadInputException";
    } catch (const SzBadInputException& e) {
        EXPECT_NE(std::string{e.what()}.find("append-only.log"),
                  std::string::npos)
            << "names the path: " << e.what();
    }
    EmitError("append-only-kept");
    EXPECT_EQ(collector->Messages("append-only-kept").size(), 1U)
        << "the default callback is still the default and still called";
#else
    GTEST_SKIP() << "needs macOS chflags(UF_APPEND)";
#endif
}

TEST_F(SzLoggingNativeTest, TestDefaultOutputFileNonAsciiPath) {
    // The path reaches native as UTF-8 (path::u8string()) on every platform.
    const fs::path path =
        ScratchDir() / fs::path(u8"caf\u00e9-\u65e5\u672c-\U0001F600.log");
    fs::remove(path);
    SzLogging::SetDefaultOutput(SzLogOutput::File(path));
    SzLogging::SetDefaultOutput(SzLogOutput::Null());
    EXPECT_TRUE(fs::is_regular_file(path)) << "native opened the same file";
    fs::remove(path);
}

// ---- native status mapping (Senzing >= 4.5.1 / 4.6.0 returns) ----

/// Asserts that `action` throws exactly SzException (no subclass).
void ExpectPlainSzException(const std::function<void()>& action,
                            const std::string& expectedText) {
    try {
        action();
        ADD_FAILURE() << "expected SzException";
    } catch (const senzing::sdk::SzBadInputException& e) {
        ADD_FAILURE() << "SzBadInputException: " << e.what();
    } catch (const senzing::sdk::SzConfigurationException& e) {
        ADD_FAILURE() << "SzConfigurationException: " << e.what();
    } catch (const senzing::sdk::SzReplaceConflictException& e) {
        ADD_FAILURE() << "SzReplaceConflictException: " << e.what();
    } catch (const senzing::sdk::SzRetryableException& e) {
        ADD_FAILURE() << "SzRetryableException: " << e.what();
    } catch (const senzing::sdk::SzUnrecoverableException& e) {
        ADD_FAILURE() << "SzUnrecoverableException: " << e.what();
    } catch (const SzException& e) {
        EXPECT_NE(std::string{e.what()}.find(expectedText), std::string::npos)
            << e.what();
    }
}

TEST(SzLoggingStatusTest, TestStatusMapping) {
    using senzing::sdk::SzUnrecoverableException;
    using senzing::sdk::core::detail::CheckLogStatus;
    using senzing::sdk::core::detail::LogLevelFromNative;
    EXPECT_NO_THROW(CheckLogStatus(0, "op"));
    EXPECT_THROW(CheckLogStatus(-1, "op"), SzBadInputException);
    try {
        CheckLogStatus(-2, "SzLogging_setDefaultOutput");
        ADD_FAILURE() << "expected SzBadInputException";
    } catch (const SzBadInputException& e) {
        const std::string text = e.what();
        EXPECT_NE(text.find("could not be opened"), std::string::npos) << text;
        EXPECT_NE(text.find("SzLogging_setDefaultOutput"), std::string::npos)
            << text;
    }
    EXPECT_THROW(CheckLogStatus(-3, "op"), SzUnrecoverableException);
    ExpectPlainSzException([] { CheckLogStatus(-9, "op"); },
                           "op: unexpected return -9");
    ExpectPlainSzException([] { CheckLogStatus(1, "op"); },
                           "op: unexpected return 1");

    EXPECT_EQ(LogLevelFromNative(3, "op"), SzLogLevel::Warn);
    EXPECT_EQ(LogLevelFromNative(0, "op"), SzLogLevel::Trace);
    EXPECT_EQ(LogLevelFromNative(6, "op"), SzLogLevel::Off);
    EXPECT_THROW((void)LogLevelFromNative(-1, "op"), SzBadInputException);
    EXPECT_THROW((void)LogLevelFromNative(-3, "op"), SzUnrecoverableException);
    ExpectPlainSzException([] { (void)LogLevelFromNative(7, "op"); },
                           "op: unexpected level 7");
    ExpectPlainSzException([] { (void)LogLevelFromNative(-9, "op"); },
                           "op: unexpected return -9");
}

// ---- the trampoline, driven the way native calls it ----

TEST_F(SzLoggingNativeTest, TestTrampolineDeliversAndFilters) {
    using senzing::sdk::core::detail::InsideLogCallback;
    using senzing::sdk::core::detail::LogCallbackShell;
    using senzing::sdk::core::detail::OnLogCallback;
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto insideDuringCall = std::make_shared<std::atomic<bool>>(false);
    LogCallbackShell slot{[calls, insideDuringCall](const SzLogRecord& r) {
        EXPECT_EQ(r.Level(), SzLogLevel::Info);
        EXPECT_EQ(r.Module(), "m");
        EXPECT_EQ(r.Message(), "x");
        insideDuringCall->store(InsideLogCallback());
        ++*calls;
    }};
    OnLogCallback(2, "m:h", "x", &slot);
    EXPECT_EQ(calls->load(), 1);
    EXPECT_TRUE(insideDuringCall->load()) << "depth raised during the call";
    EXPECT_FALSE(InsideLogCallback()) << "depth restored";

    OnLogCallback(99, "m:h", "x", &slot);  // out of range: dropped
    OnLogCallback(-1, "m:h", "x", &slot);  // out of range: dropped
    OnLogCallback(6, "m:h", "x", &slot);   // OFF is never a record level
    OnLogCallback(2, nullptr, "x", &slot);
    OnLogCallback(2, "m:h", nullptr, &slot);
    OnLogCallback(2, "m:h", "x", nullptr);
    EXPECT_EQ(calls->load(), 1) << "invalid deliveries are dropped";

    slot.Release();
    EXPECT_FALSE(slot.IsActive());
    EXPECT_FALSE(slot.HasCallback()) << "idle: destroyed by Release()";
    EXPECT_EQ(calls.use_count(), 1) << "captures destroyed";
    OnLogCallback(2, "m:h", "x", &slot);
    EXPECT_EQ(calls->load(), 1) << "a released shell is not called";
}

// ---- the shell state machine (no native: the 4.5.0 rule is never broken) ----

/// A released shell whose callback is running is destroyed by that invocation
/// when it returns, not by Release().
TEST_F(SzLoggingNativeTest, TestShellReleaseWhileRunningDefersDestroy) {
    using senzing::sdk::core::detail::LogCallbackShell;
    using senzing::sdk::core::detail::OnLogCallback;
    auto freed = std::make_shared<std::atomic<bool>>(false);
    std::atomic<bool> entered{false};
    std::atomic<bool> proceed{false};
    std::atomic<bool> freedWhileRunning{false};
    LogCallbackShell shell{[flag = std::make_shared<DropFlag>(freed), freed,
                            &entered, &proceed,
                            &freedWhileRunning](const SzLogRecord&) {
        entered.store(true);
        while (!proceed.load()) {
            std::this_thread::yield();
        }
        freedWhileRunning.store(freed->load());
    }};
    std::thread invoker([&shell] { OnLogCallback(3, "m:h", "x", &shell); });
    while (!entered.load()) {
        std::this_thread::yield();
    }
    shell.Release();
    EXPECT_FALSE(shell.IsActive());
    EXPECT_TRUE(shell.HasCallback()) << "running: Release() must not destroy";
    EXPECT_FALSE(freed->load());
    proceed.store(true);
    invoker.join();
    EXPECT_FALSE(freedWhileRunning.load());
    EXPECT_FALSE(shell.HasCallback()) << "the last invocation destroyed it";
    EXPECT_TRUE(freed->load()) << "captures destroyed";
    OnLogCallback(3, "m:h", "x", &shell);  // native may still call: no-op
}

/// N threads drive the trampoline with a fake record while another thread
/// releases the shell: the callback is destroyed exactly once, never while an
/// invocation runs it, and never run by an invocation that started after
/// Release() returned. Run under ASan, which also catches any use after free.
TEST_F(SzLoggingNativeTest, TestShellConcurrentInvokeAndRelease) {
    using senzing::sdk::core::detail::LogCallbackShell;
    using senzing::sdk::core::detail::OnLogCallback;
    struct Tracker {
        std::atomic<int> running{0};
        std::atomic<int> destroyed{0};
        std::atomic<int> destroyedWhileRunning{0};
        std::atomic<int> ranAfterRelease{0};
        std::atomic<int> calls{0};
    };
    /// Destroyed with the callback: counts and checks nothing runs it.
    struct Sentinel {
        explicit Sentinel(std::shared_ptr<Tracker> t) : tracker(std::move(t)) {}
        ~Sentinel() {
            if (tracker->running.load() != 0) {
                ++tracker->destroyedWhileRunning;
            }
            ++tracker->destroyed;
        }
        Sentinel(const Sentinel&) = delete;
        Sentinel& operator=(const Sentinel&) = delete;
        std::shared_ptr<Tracker> tracker;
    };
    // Set on an invoking thread right before a call it starts after Release()
    // returned: such a call must not run the callback.
    static thread_local bool t_startedAfterRelease = false;
    constexpr int kThreads = 8;
    constexpr int kRounds = 200;
    for (int round = 0; round < kRounds; ++round) {
        auto tracker = std::make_shared<Tracker>();
        auto shell = std::make_unique<LogCallbackShell>(
            [sentinel = std::make_shared<Sentinel>(tracker),
             tracker](const SzLogRecord& record) {
                ++tracker->running;
                if (t_startedAfterRelease) {
                    ++tracker->ranAfterRelease;
                }
                EXPECT_EQ(record.Message(), "fake");
                ++tracker->calls;
                std::this_thread::yield();
                --tracker->running;
            });
        std::atomic<bool> released{false};
        std::atomic<int> ready{0};
        std::vector<std::thread> invokers;
        invokers.reserve(kThreads);
        for (int i = 0; i < kThreads; ++i) {
            invokers.emplace_back([&shell, &released, &ready] {
                ++ready;
                for (int n = 0; n < 200; ++n) {
                    t_startedAfterRelease = released.load();
                    OnLogCallback(4, "mod:thread", "fake", shell.get());
                }
                t_startedAfterRelease = false;
            });
        }
        while (ready.load() < kThreads) {
            std::this_thread::yield();
        }
        std::thread releaser([&shell, &released, round] {
            for (int spin = 0; spin < round % 50; ++spin) {
                std::this_thread::yield();
            }
            shell->Release();
            released.store(true);
        });
        releaser.join();
        for (auto& invoker : invokers) {
            invoker.join();
        }
        EXPECT_EQ(tracker->destroyed.load(), 1) << "round " << round;
        EXPECT_EQ(tracker->destroyedWhileRunning.load(), 0)
            << "round " << round;
        EXPECT_EQ(tracker->ranAfterRelease.load(), 0) << "round " << round;
        EXPECT_FALSE(shell->HasCallback());
        EXPECT_EQ(tracker.use_count(), 1) << "captures destroyed";
        if (HasFailure()) {
            break;
        }
    }
}

/// Native logs synchronously into a callback on the thread that holds the SDK
/// mutex; SetDefaultLogLevel / GetEffectiveLogLevel from that callback re-enter
/// the mutex instead of deadlocking.
TEST_F(SzLoggingNativeTest, TestLevelCallsInsideCallbackUnderSdkLock) {
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto registration = SzLogging::RegisterCallback(
        SzLogLevel::Error, [calls](const SzLogRecord&) {
            SzLogging::SetDefaultLogLevel(SzLogLevel::Error);
            (void)SzLogging::GetEffectiveLogLevel();
            ++*calls;
        });
    {
        const std::lock_guard<std::recursive_mutex> lock(
            senzing::sdk::core::detail::NativeSinkMutex());
        EmitError("under-sdk-lock");  // native logs on this thread
    }
    EXPECT_EQ(calls->load(), 1);
    registration.reset();
}

TEST_F(SzLoggingNativeTest,
       TestDefaultOutputFileCreatesMissingParentDirectories) {
    const auto stamp =
        std::chrono::system_clock::now().time_since_epoch().count();
    const fs::path dir = ScratchDir() / ("missing-" + std::to_string(stamp));
    const fs::path path = dir / "nested" / "sz.log";
    SzLogging::SetDefaultOutput(SzLogOutput::File(path));
    SzLogging::SetDefaultOutput(SzLogOutput::Null());
    EXPECT_TRUE(fs::is_regular_file(path)) << "created like native does";
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_F(SzLoggingNativeTest, TestDefaultOutputFileTruncatesAndKeepsPrevious) {
    SzLogging::SetDefaultLogLevel(SzLogLevel::Error);
    const fs::path path = ScratchDir() / "truncate.log";
    std::ofstream{path} << "PREEXISTING\n";

    SzLogging::SetDefaultOutput(SzLogOutput::File(path));
    // The failed open is logged to the previous output: still this file.
    EmitError("truncate-run");
    SzLogging::SetDefaultOutput(SzLogOutput::Null());  // flush + close
    std::stringstream text;
    text << std::ifstream{path}.rdbuf();
    EXPECT_EQ(text.str().find("PREEXISTING"), std::string::npos)
        << "FILE truncates: " << text.str();
    EXPECT_NE(text.str().find("truncate-run"), std::string::npos) << text.str();
}

TEST_F(SzLoggingNativeTest, TestDefaultOutputJsonlFile) {
    const fs::path path = ScratchDir() / "default.jsonl";
    SzLogging::SetDefaultLogLevel(SzLogLevel::Error);
    // 4.5.0: setting the output resets the format to LEGACY; format after.
    SzLogging::SetDefaultOutput(SzLogOutput::File(path));
    SzLogging::SetDefaultFormat(SzLogFormat::Jsonl);
    EmitError("jsonl-file");
    SzLogging::SetDefaultOutput(SzLogOutput::Null());

    std::ifstream in{path};
    std::string line;
    std::string found;
    while (std::getline(in, line)) {
        if (line.find("jsonl-file") != std::string::npos) {
            found = line;
        }
    }
    ASSERT_FALSE(found.empty()) << "line written";
    const auto json = nlohmann::json::parse(found);
    EXPECT_TRUE(json.at("timestamp").is_string()) << found;
    EXPECT_EQ(json.at("severity"), "error")
        << "JSONL spells levels in lower case: " << found;
}

TEST_F(SzLoggingNativeTest, TestDefaultOutputStreams) {
    SzLogging::SetDefaultLogLevel(SzLogLevel::Error);
    SzLogging::SetDefaultOutput(SzLogOutput::Stdout());
    SzLogging::SetDefaultFormat(SzLogFormat::Bare);
    ::testing::internal::CaptureStdout();
    EmitError("to-stdout");
    const std::string out = ::testing::internal::GetCapturedStdout();
    EXPECT_NE(out.find("to-stdout"), std::string::npos) << out;

    SzLogging::SetDefaultOutput(SzLogOutput::Stderr());
    SzLogging::SetDefaultFormat(SzLogFormat::Bare);
    ::testing::internal::CaptureStderr();
    EmitError("to-stderr");
    const std::string err = ::testing::internal::GetCapturedStderr();
    EXPECT_NE(err.find("to-stderr"), std::string::npos) << err;

    SzLogging::SetDefaultOutput(SzLogOutput::Null());
    ::testing::internal::CaptureStderr();
    EmitError("to-null");
    EXPECT_EQ(::testing::internal::GetCapturedStderr().find("to-null"),
              std::string::npos);
}

// ---- default callback ----

TEST_F(SzLoggingNativeTest, TestDefaultCallbackWithFormat) {
    auto freed = std::make_shared<std::atomic<bool>>(false);
    auto collector = std::make_shared<Collector>();
    {
        auto flag = std::make_shared<DropFlag>(freed);
        SzLogging::SetDefaultCallback(
            SzLogCallbackOptions(SzLogLevel::Error)
                .WithFormat(SzLogFormat::Bare),
            [collector, keep = std::move(flag)](const SzLogRecord& r) {
                collector->Add(r);
            });
    }
    EmitError("default-callback");
    const auto messages = collector->Messages("default-callback");
    ASSERT_EQ(messages.size(), 1U);
    EXPECT_EQ(messages[0].rfind(kSinkFailure, 0), 0U)
        << "BARE: " << messages[0];

    SzLogging::SetDefaultOutput(SzLogOutput::Null());
    EmitError("default-callback-replaced");
    EXPECT_TRUE(collector->Take().empty()) << "replaced: not called";
    EXPECT_TRUE(freed->load()) << "replaced and idle: destroyed";
}

TEST_F(SzLoggingNativeTest, TestDefaultCallbackLegacyFormat) {
    auto collector = std::make_shared<Collector>();
    SzLogging::SetDefaultCallback(
        SzLogCallbackOptions(SzLogLevel::Error, SzLogFormat::Legacy),
        Into(collector));
    EmitError("default-legacy");
    const auto messages = collector->Messages("default-legacy");
    ASSERT_EQ(messages.size(), 1U);
    EXPECT_NE(messages[0].find("] ERR: Failed to create file log sink"),
              std::string::npos)
        << messages[0];
}

TEST_F(SzLoggingNativeTest, TestDefaultCallbackReplacedByDefaultCallback) {
    auto firstFreed = std::make_shared<std::atomic<bool>>(false);
    auto secondFreed = std::make_shared<std::atomic<bool>>(false);
    auto first = std::make_shared<Collector>();
    auto second = std::make_shared<Collector>();
    {
        auto flag1 = std::make_shared<DropFlag>(firstFreed);
        auto flag2 = std::make_shared<DropFlag>(secondFreed);
        SzLogging::SetDefaultCallback(
            SzLogLevel::Error,
            [first, flag1](const SzLogRecord& r) { first->Add(r); });
        SzLogging::SetDefaultCallback(
            SzLogLevel::Error,
            [second, flag2](const SzLogRecord& r) { second->Add(r); });
    }
    EmitError("default-callback-twice");
    EXPECT_EQ(second->Messages("default-callback-twice").size(), 1U)
        << "the new default callback is called";
    EXPECT_TRUE(first->Take().empty()) << "the replaced one is not";
    EXPECT_TRUE(firstFreed->load()) << "replaced and idle: destroyed";
    EXPECT_FALSE(secondFreed->load());
    SzLogging::SetDefaultOutput(SzLogOutput::Null());
    EXPECT_TRUE(secondFreed->load()) << "replaced by an output: destroyed";
    EmitError("default-callback-gone");
    EXPECT_TRUE(second->Take().empty());
}

// ---- inside-callback rules ----

TEST_F(SzLoggingNativeTest, TestDestroyInsideOwnCallbackDeactivatesAndFrees) {
    auto freed = std::make_shared<std::atomic<bool>>(false);
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto self = std::make_shared<std::unique_ptr<SzLogRegistration>>();
    {
        auto flag = std::make_shared<DropFlag>(freed);
        *self = SzLogging::RegisterCallback(
            SzLogLevel::Error,
            [keep = std::move(flag), calls, own = self](const SzLogRecord&) {
                ++*calls;
                own->reset();  // destroys its own registration
            });
    }
    EmitError("self-drop-1");
    EmitError("self-drop-2");
    EXPECT_EQ(calls->load(), 1) << "not called after its destruction";
    EXPECT_TRUE(freed->load()) << "destroyed once its invocation returned";
}

TEST_F(SzLoggingNativeTest, TestDestroyOtherRegistrationInsideCallback) {
    auto bCalls = std::make_shared<std::atomic<int>>(0);
    auto bSlot = std::make_shared<std::unique_ptr<SzLogRegistration>>();
    *bSlot = SzLogging::RegisterCallback(
        SzLogLevel::Error, [bCalls](const SzLogRecord&) { ++*bCalls; });
    auto a = SzLogging::RegisterCallback(
        SzLogLevel::Error, [bSlot](const SzLogRecord&) { bSlot->reset(); });

    EmitError("cross-drop-1");  // B may run before A in this delivery
    const int afterFirst = bCalls->load();
    EXPECT_LE(afterFirst, 1);
    EmitError("cross-drop-2");
    EXPECT_EQ(bCalls->load(), afterFirst) << "B deactivated by A";
    a.reset();
}

TEST_F(SzLoggingNativeTest, TestSinkChangesInsideCallbackAreRefused) {
    struct Outcome {
        std::string name;
        std::string error;  // empty: succeeded
    };
    auto outcomes = std::make_shared<std::vector<Outcome>>();
    const auto attempt = [outcomes](const std::string& name,
                                    const std::function<void()>& action) {
        try {
            action();
            outcomes->push_back({name, ""});
        } catch (const SzConfigurationException& e) {
            outcomes->push_back({name, e.what()});
        }
    };
    auto registration = SzLogging::RegisterCallback(
        SzLogLevel::Error, [attempt](const SzLogRecord&) {
            const auto noop = [](const SzLogRecord&) {};
            attempt("RegisterCallback", [&] {
                (void)SzLogging::RegisterCallback(SzLogLevel::Info, noop);
            });
            attempt("SetDefaultOutput",
                    [] { SzLogging::SetDefaultOutput(SzLogOutput::Null()); });
            attempt("SetDefaultFormat",
                    [] { SzLogging::SetDefaultFormat(SzLogFormat::Bare); });
            attempt("SetDefaultCallback", [&] {
                SzLogging::SetDefaultCallback(SzLogLevel::Info, noop);
            });
            attempt("SetDefaultLogLevel",
                    [] { SzLogging::SetDefaultLogLevel(SzLogLevel::Error); });
            attempt("GetEffectiveLogLevel",
                    [] { (void)SzLogging::GetEffectiveLogLevel(); });
        });
    EmitError("inside");
    registration.reset();

    ASSERT_EQ(outcomes->size(), 6U) << "delivered once";
    for (const auto& [name, error] : *outcomes) {
        if (name == "SetDefaultLogLevel" || name == "GetEffectiveLogLevel") {
            EXPECT_TRUE(error.empty()) << name << ": " << error;
        } else {
            EXPECT_NE(error.find("from inside a log callback"),
                      std::string::npos)
                << name << ": " << error;
            EXPECT_NE(error.find(kNewer), std::string::npos) << error;
        }
    }
}

TEST_F(SzLoggingNativeTest, TestExceptionsInCallbackDoNotCrossFfi) {
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto registration = SzLogging::RegisterCallback(
        SzLogLevel::Error, [calls](const SzLogRecord&) {
            if (++*calls == 1) {
                throw std::runtime_error("callback exception (expected)");
            }
            throw 42;  // NOLINT: a non-std exception must be caught too
        });
    EmitError("throw-1");
    EmitError("throw-2");
    EXPECT_EQ(calls->load(), 2) << "delivery continues after an exception";
    registration.reset();
    EmitError("throw-3");
    EXPECT_EQ(calls->load(), 2);
}

// ---- engine lifecycle (the 4.5.0 usage rule) ----

class SzLoggingEngineTest : public senzing::sdk::test::SzTestRepo {
protected:
    void SetUp() override {
        SzTestRepo::SetUp();
        QuietLogging();
    }
    void TearDown() override {
        ResetLogging();
        SzTestRepo::TearDown();
    }
};

/// Logging is independent of the environment: it works with no environment at
/// all, before Build(), after Destroy() and after the environment object is
/// gone. The environment's engine initialization uses the logging configured
/// outside it. Registrations outlive Destroy() and the environment object.
/// Registering before the first engine initialization and unregistering after
/// Destroy() follows the Senzing 4.5.0 usage rule.
TEST_F(SzLoggingEngineTest, TestLoggingIndependentOfEnvironment) {
    SzLogging::SetDefaultLogLevel(SzLogLevel::Warn);  // no environment exists
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Warn);
    auto collector = std::make_shared<Collector>();
    auto registration =
        SzLogging::RegisterCallback(SzLogLevel::Error, Into(collector));
    EmitError("before-build");
    EXPECT_EQ(collector->Messages("before-build").size(), 1U)
        << "delivered with no environment";

    senzing::sdk::test::BootstrapDefaultConfig(settings_, {"TEST"});
    auto env = NewEnvironment("sz-cpp-logging-env");
    (void)env->GetEngine();  // Sz_init
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Warn)
        << "the environment uses the logging configured outside it";
    env->Destroy();

    // After Destroy: logging still works, and changing registrations is what
    // the 4.5.0 usage rule allows.
    EmitError("after-destroy");
    EXPECT_EQ(collector->Messages("after-destroy").size(), 1U)
        << "registrations outlive Destroy()";

    // After the environment object is gone: still the same native logger.
    env.reset();
    EmitError("after-env-gone");
    EXPECT_EQ(collector->Messages("after-env-gone").size(), 1U)
        << "registrations outlive the environment object";
    registration.reset();
    SzLogging::SetDefaultLogLevel(SzLogLevel::Error);
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Error);
}

/// Register before init, run the engine, destroy, then unregister.
TEST_F(SzLoggingEngineTest, TestEngineMessagesAcrossInitAndDestroy) {
    auto collector = std::make_shared<Collector>();
    auto registration =
        SzLogging::RegisterCallback(SzLogLevel::Trace, Into(collector));
    senzing::sdk::test::BootstrapDefaultConfig(settings_, {"TEST"});
    auto env = NewEnvironment("sz-cpp-logging-engine");
    SzEngine& engine = env->GetEngine();
    engine.AddRecord(
        "TEST", "LOGGING_1",
        R"({"NAME_FULL": "Robert Smith", "EMAIL_ADDRESS": "bsmith@example.com"})");
    env->Destroy();
    registration.reset();  // after Destroy: nothing else logs

    const auto entries = collector->Take();
    std::cerr << "captured " << entries.size() << " engine records at TRACE\n";
    EXPECT_FALSE(entries.empty()) << "init/AddRecord/destroy logged at TRACE";
    EXPECT_TRUE(
        std::all_of(entries.begin(), entries.end(),
                    [](const SzLogEntry& e) { return !e.Module.empty(); }));
}

/// Concurrent delivery to a registration that stays in place (valid on
/// 4.5.0): register before init, log from several engine threads, destroy,
/// then unregister.
TEST_F(SzLoggingEngineTest, TestConcurrentDeliveryToStableRegistration) {
    constexpr int kThreads = 4;
    constexpr int kRecords = 25;
    auto collector = std::make_shared<Collector>();
    auto registration =
        SzLogging::RegisterCallback(SzLogLevel::Trace, Into(collector));
    senzing::sdk::test::BootstrapDefaultConfig(settings_, {"TEST"});
    auto env = NewEnvironment("sz-cpp-logging-concurrent");
    SzEngine& engine = env->GetEngine();
    std::vector<std::thread> workers;
    std::atomic<int> failures{0};
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&engine, &failures, t] {
            for (int i = 0; i < kRecords; ++i) {
                const std::string id =
                    "LOG_" + std::to_string(t) + "_" + std::to_string(i);
                const std::string json = R"({"NAME_FULL": "Robert Smith )" +
                                         std::to_string(t) + " " +
                                         std::to_string(i) + R"("})";
                try {
                    engine.AddRecord("TEST", id, json);
                } catch (const SzException&) {
                    ++failures;
                }
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    env->Destroy();
    registration.reset();

    EXPECT_EQ(failures.load(), 0);
    const auto entries = collector->Take();
    std::set<std::string> threads;
    for (const auto& entry : entries) {
        if (entry.ThreadHash) {
            threads.insert(*entry.ThreadHash);
        }
    }
    std::cerr << "captured " << entries.size() << " records from "
              << threads.size() << " threads\n";
    EXPECT_GT(threads.size(), 1U) << "delivered from several threads";
}

/// SetDefaultLogLevel before the first initialization is user configuration:
/// every later component initialization keeps it, even with
/// VerboseLogging(true) (which would otherwise apply TRACE).
TEST_F(SzLoggingEngineTest, TestDefaultLevelSetBeforeInitSurvivesInit) {
    SzLogging::SetDefaultLogLevel(SzLogLevel::Warn);
    senzing::sdk::test::BootstrapDefaultConfig(settings_, {"TEST"});
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Warn)
        << "kept through the config manager's init (VerboseLogging(false))";
    auto env = SzCoreEnvironment::NewBuilder()
                   .InstanceName("sz-cpp-logging-user-level")
                   .Settings(settings_)
                   .VerboseLogging(true)
                   .Build();
    (void)env->GetEngine();
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Warn)
        << "kept through Sz_init with VerboseLogging(true)";
    env->Destroy();
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Warn);
}

/// Without user configuration, each component initialization applies the
/// environment's VerboseLogging to the default output: ERROR for false, TRACE
/// for true. Needs a process in which nothing configured logging yet.
TEST_F(SzLoggingEngineTest, TestVerboseLoggingAppliesWithoutUserConfig) {
    if (g_userConfigured) {
        GTEST_SKIP() << "needs a fresh process (CTest runs each test in its "
                        "own); an earlier test configured logging";
    }
    senzing::sdk::test::BootstrapDefaultConfig(settings_, {"TEST"});
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Error)
        << "VerboseLogging(false) init";
    auto env = SzCoreEnvironment::NewBuilder()
                   .InstanceName("sz-cpp-logging-verbose")
                   .Settings(settings_)
                   .VerboseLogging(true)
                   .Build();
    (void)env->GetEngine();
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Trace)
        << "VerboseLogging(true) init with no user configuration";
    env->Destroy();
}

/// Registrations survive Reinitialize().
TEST_F(SzLoggingEngineTest, TestRegistrationSurvivesReinitialize) {
    auto collector = std::make_shared<Collector>();
    auto registration =
        SzLogging::RegisterCallback(SzLogLevel::Trace, Into(collector));
    const int64_t first =
        senzing::sdk::test::BootstrapDefaultConfig(settings_, {"TEST"});
    const int64_t second = senzing::sdk::test::BootstrapDefaultConfig(
        settings_, {"TEST", "OTHER"}, "Second Config");
    auto env = NewEnvironment("sz-cpp-logging-reinit");
    SzEngine& engine = env->GetEngine();
    EXPECT_EQ(env->GetActiveConfigID(), second);
    (void)collector->Take();

    env->Reinitialize(first);
    EXPECT_EQ(env->GetActiveConfigID(), first);
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Trace)
        << "the TRACE registration is still in native's sink list";
    engine.AddRecord("TEST", "REINIT_1",
                     R"({"NAME_FULL": "Robert Smith", "PHONE_NUMBER": "555"})");
    const auto afterReinit = collector->Take();
    env->Destroy();
    registration.reset();  // after Destroy: nothing else logs

    std::cerr << "captured " << afterReinit.size()
              << " records after Reinitialize()\n";
    EXPECT_FALSE(afterReinit.empty()) << "still delivered after Reinitialize()";
}

// ---- need Senzing >= 4.5.1 / 4.6.0 (GDEV-4960): final-shape tests ----

TEST_F(SzLoggingNativeTest, DISABLED_TestThreadLocalScope) {
    auto collector = std::make_shared<Collector>();
    auto registration = SzLogging::RegisterThreadLocalCallback(
        SzLogLevel::Error, Into(collector));
    EmitError("tl-mine");
    std::thread([] { EmitError("tl-other"); }).join();
    registration.reset();
    EXPECT_EQ(collector->Messages("tl-mine").size(), 1U);
    EXPECT_TRUE(collector->Messages("tl-other").empty());
}

TEST_F(SzLoggingNativeTest, DISABLED_TestCaptureThreadLogs) {
    auto capture = SzLogging::CaptureThreadLogs(SzLogLevel::Error);
    EmitError("capture-mine");
    std::thread([] { EmitError("capture-other"); }).join();
    const auto entries = capture.Finish();
    const auto has = [&entries](const std::string& marker) {
        return std::any_of(
            entries.begin(), entries.end(), [&marker](const SzLogEntry& e) {
                return e.Message.find(marker) != std::string::npos;
            });
    };
    EXPECT_TRUE(has("capture-mine"));
    EXPECT_FALSE(has("capture-other"));
}

TEST_F(SzLoggingNativeTest,
       DISABLED_TestDestroyFromAnotherThreadWhileDelivering) {
    auto freed = std::make_shared<std::atomic<bool>>(false);
    auto calls = std::make_shared<std::atomic<int>>(0);
    std::unique_ptr<SzLogRegistration> registration;
    {
        auto flag = std::make_shared<DropFlag>(freed);
        registration = SzLogging::RegisterCallback(
            SzLogLevel::Error,
            [keep = std::move(flag), calls](const SzLogRecord&) {
                ++*calls;
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            });
    }
    std::atomic<bool> stop{false};
    std::vector<std::thread> emitters;
    for (int i = 0; i < 8; ++i) {
        emitters.emplace_back([&stop, i] {
            while (!stop.load()) {
                EmitError("emitter-" + std::to_string(i));
            }
        });
    }
    const auto start = std::chrono::steady_clock::now();
    while (calls->load() < 50 &&
           std::chrono::steady_clock::now() - start < std::chrono::seconds(5)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::thread([&registration] { registration.reset(); }).join();
    EXPECT_TRUE(freed->load()) << "freed when destruction returned";
    const int after = calls->load();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(calls->load(), after) << "no delivery after destruction";
    stop.store(true);
    for (auto& emitter : emitters) {
        emitter.join();
    }
}

TEST_F(SzLoggingNativeTest,
       DISABLED_TestRecordTimestampIsUtcNowAndMatchesJsonl) {
    struct Seen {
        std::optional<std::chrono::system_clock::time_point> timestamp;
        std::optional<uint64_t> threadID;
        std::string message;
    };
    auto seen = std::make_shared<Seen>();
    auto registration = SzLogging::RegisterCallback(
        SzLogCallbackOptions(SzLogLevel::Error).WithFormat(SzLogFormat::Jsonl),
        [seen](const SzLogRecord& r) {
            seen->timestamp = r.Timestamp();
            seen->threadID = r.ThreadID();
            seen->message = std::string{r.Message()};
        });
    const auto before = std::chrono::system_clock::now();
    EmitError("record-time");
    registration.reset();
    ASSERT_TRUE(seen->timestamp.has_value());
    EXPECT_TRUE(seen->threadID.has_value());
    const auto delta = *seen->timestamp > before ? *seen->timestamp - before
                                                 : before - *seen->timestamp;
    EXPECT_LT(delta, std::chrono::seconds(5)) << "record time is now (UTC)";
    const auto stamp =
        nlohmann::json::parse(seen->message).at("timestamp").get<std::string>();
    EXPECT_EQ(stamp.back(), 'Z') << "JSONL is UTC ISO-8601 with Z: " << stamp;
}

}  // namespace
