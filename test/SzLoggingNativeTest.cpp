// SzLoggingNativeTest.cpp -- SzLogging tests against the REAL native
// libSzLogging (no mocks). Port of the Rust SDK's tests/sz_logging_test.rs
// (sz-rust-sdk v5-multi-repo); C# has no SzLogging yet.
//
// Written for the v5 native contract (libSzLogging.h): every function may be
// called at any time from any thread, also while an environment is running and
// logging. Logging is process-global
// native state, so every fixture silences the default output on SetUp and
// resets output, format and level on TearDown (CTest also runs each test in its
// own process).
//
// Deterministic native message without an engine: native
// SzLogging_setDefaultOutput with a file path that cannot be opened logs
// `Failed to create file log sink for '<path>': ...` at ERROR, on the calling
// thread, and keeps the previous output (returning -2, which the SDK's
// SetDefaultOutput turns into SzBadInputException), so EmitError() calls the
// native function directly. The path embeds a marker so each test can tell its
// messages apart.
#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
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

constexpr const char* kSinkFailure = "Failed to create file log sink";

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
/// previous default output is kept. Calls native directly: the SDK would throw
/// for the -2 return.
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
/// SetDefaultOutput does not count as user configuration (init still applies
/// ERROR); SetDefaultFormat / SetDefaultLogLevel do, for the rest of the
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
    EXPECT_TRUE(entries[0].Timestamp.has_value());
    EXPECT_TRUE(entries[0].ThreadID.has_value());
    EXPECT_FALSE(entries[0].Session.has_value()) << "a process-level line";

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

TEST_F(SzLoggingNativeTest, TestRegistrationSetLevelAndLevel) {
    SzLogging::SetDefaultLogLevel(SzLogLevel::Error);
    auto collector = std::make_shared<Collector>();
    auto registration =
        SzLogging::RegisterCallback(SzLogLevel::Critical, Into(collector));
    EXPECT_EQ(registration->Level(), SzLogLevel::Critical);
    EmitError("set-level-1");
    EXPECT_TRUE(collector->Take().empty()) << "ERROR is below CRITICAL";

    registration->SetLevel(SzLogLevel::Debug);
    EXPECT_EQ(registration->Level(), SzLogLevel::Debug);
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Debug)
        << "native recalculates the effective level";
    EmitError("set-level-2");
    EXPECT_EQ(collector->Messages("set-level-2").size(), 1U);

    EXPECT_THROW(registration->SetLevel(static_cast<SzLogLevel>(7)),
                 SzBadInputException);
    EXPECT_EQ(registration->Level(), SzLogLevel::Debug) << "unchanged";

    registration->Unregister();
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Error);
    EXPECT_THROW(registration->SetLevel(SzLogLevel::Info),
                 SzBadInputException)
        << "unregistered";
    EXPECT_THROW((void)registration->Level(), SzBadInputException);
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

TEST_F(SzLoggingNativeTest, TestUnregisterWhenTheCallbackOwnsItsRegistration) {
    // The callback holds the only owner of its own registration, so the
    // release hook (run inside Unregister) destroys the registration while
    // Unregister is still running. ASan checks that Unregister touches no
    // member after the native call.
    auto freed = std::make_shared<std::atomic<bool>>(false);
    auto owner = std::make_shared<std::unique_ptr<SzLogRegistration>>();
    {
        auto flag = std::make_shared<DropFlag>(freed);
        *owner = SzLogging::RegisterCallback(
            SzLogLevel::Error,
            [keep = std::move(flag), owner](const SzLogRecord&) {});
    }
    SzLogRegistration* registration = owner->get();
    owner.reset();  // the callback's capture is now the only owner
    registration->Unregister();
    EXPECT_TRUE(freed->load()) << "the callback and its registration are gone";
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
}

// ---- default getters, record fields, thread-local delivery ----

TEST_F(SzLoggingNativeTest, TestDefaultGettersRoundTrip) {
    EXPECT_EQ(SzLogging::GetDefaultOutput(), SzLogOutput::Null())
        << "set by the fixture";
    SzLogging::SetDefaultOutput(SzLogOutput::Stdout());
    EXPECT_EQ(SzLogging::GetDefaultOutput(), SzLogOutput::Stdout());
    SzLogging::SetDefaultOutput(SzLogOutput::Stderr());
    EXPECT_EQ(SzLogging::GetDefaultOutput(), SzLogOutput::Stderr());

    const fs::path path =
        ScratchDir() / fs::path(u8"getter-caf\u00e9-\u65e5\u672c.log");
    SzLogging::SetDefaultOutput(SzLogOutput::File(path));
    EXPECT_EQ(SzLogging::GetDefaultOutput(), SzLogOutput::File(path))
        << "the path round-trips as UTF-8";
    SzLogging::SetDefaultOutput(SzLogOutput::AppendFile(path));
    EXPECT_EQ(SzLogging::GetDefaultOutput(), SzLogOutput::AppendFile(path));
    SzLogging::SetDefaultCallback(SzLogLevel::Error, [](const SzLogRecord&) {});
    EXPECT_EQ(SzLogging::GetDefaultOutput(), SzLogOutput::Callback());
    SzLogging::SetDefaultOutput(SzLogOutput::Null());
    fs::remove(path);

    for (const SzLogFormat format : SzLogFormats) {
        SzLogging::SetDefaultFormat(format);
        EXPECT_EQ(SzLogging::GetDefaultFormat(), format) << ToString(format);
    }
    SzLogging::SetDefaultLogLevel(SzLogLevel::Warn);
    auto debug = SzLogging::RegisterCallback(SzLogLevel::Debug,
                                             [](const SzLogRecord&) {});
    EXPECT_EQ(SzLogging::GetDefaultLogLevel(), SzLogLevel::Warn)
        << "exactly what SetDefaultLogLevel set";
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Debug)
        << "the minimum over every sink";
}

TEST_F(SzLoggingNativeTest, TestRecordTimestampIsUtcNowAndMatchesJsonl) {
    struct Seen {
        std::optional<std::chrono::system_clock::time_point> timestamp;
        std::optional<uint64_t> threadID;
        bool session = true;
        std::string message;
    };
    auto seen = std::make_shared<Seen>();
    auto registration = SzLogging::RegisterCallback(
        SzLogCallbackOptions(SzLogLevel::Error).WithFormat(SzLogFormat::Jsonl),
        [seen](const SzLogRecord& r) {
            seen->timestamp = r.Timestamp();
            seen->threadID = r.ThreadID();
            seen->session = r.Session().has_value();
            seen->message = std::string{r.Message()};
        });
    const auto before = std::chrono::system_clock::now();
    EmitError("record-time");
    registration.reset();
    ASSERT_TRUE(seen->timestamp.has_value());
    EXPECT_TRUE(seen->threadID.has_value());
    EXPECT_FALSE(seen->session) << "a process-level line has no session";
    const auto delta = *seen->timestamp > before ? *seen->timestamp - before
                                                 : before - *seen->timestamp;
    EXPECT_LT(delta, std::chrono::seconds(5)) << "record time is now (UTC)";
    const auto json = nlohmann::json::parse(seen->message);
    const auto stamp = json.at("timestamp").get<std::string>();
    EXPECT_EQ(stamp.back(), 'Z') << "JSONL is UTC ISO-8601 with Z: " << stamp;
    EXPECT_FALSE(json.contains("session")) << "absent on a process-level line";
}

TEST_F(SzLoggingNativeTest, TestThreadLocalScope) {
    auto collector = std::make_shared<Collector>();
    auto registration = SzLogging::RegisterThreadLocalCallback(
        SzLogCallbackOptions(SzLogLevel::Error, SzLogFormat::Legacy),
        Into(collector));
    EmitError("tl-mine");
    std::thread([] { EmitError("tl-other"); }).join();
    registration.reset();
    const auto mine = collector->Messages("tl-mine");
    ASSERT_EQ(mine.size(), 1U);
    EXPECT_NE(mine[0].find("] ERR: Failed to create file log sink"),
              std::string::npos)
        << "registered in the requested format: " << mine[0];
    EXPECT_TRUE(collector->Messages("tl-other").empty());
}

TEST_F(SzLoggingNativeTest, TestCaptureThreadLogs) {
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
    EXPECT_TRUE(capture.Finish().empty()) << "a second Finish() is empty";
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
    EXPECT_EQ(SzLogging::GetDefaultOutput(), SzLogOutput::Null())
        << "nothing reached native";
}

TEST_F(SzLoggingNativeTest, TestDefaultOutputAppendKeepsContent) {
    SzLogging::SetDefaultLogLevel(SzLogLevel::Error);
    const fs::path path = ScratchDir() / "append.log";
    std::ofstream{path} << "PREEXISTING\n";
    SzLogging::SetDefaultOutput(SzLogOutput::AppendFile(path));
    EmitError("append-run");
    SzLogging::SetDefaultOutput(SzLogOutput::Null());  // flush + close
    std::stringstream text;
    text << std::ifstream{path}.rdbuf();
    EXPECT_EQ(text.str().rfind("PREEXISTING\n", 0), 0U)
        << "FILE_APPEND keeps content: " << text.str();
    EXPECT_NE(text.str().find("append-run"), std::string::npos) << text.str();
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
        const std::string text = e.what();
        EXPECT_NE(text.find("rejected.log"), std::string::npos)
            << "names the path: " << text;
        EXPECT_NE(text.find("could not be opened"), std::string::npos) << text;
    }
    registration.reset();
    EXPECT_EQ(collector->Messages("rejected").size(), 1U)
        << "native logs the failure (-2)";
    EXPECT_EQ(SzLogging::GetDefaultOutput(), SzLogOutput::Null())
        << "the previous output is kept";
}

TEST_F(SzLoggingNativeTest, TestDefaultOutputDirectoryPathIsBadInput) {
    // The parent exists, but the path itself is a directory: the open fails.
    const fs::path dir = ScratchDir() / "a-directory";
    fs::create_directories(dir);
    try {
        SzLogging::SetDefaultOutput(SzLogOutput::File(dir));
        ADD_FAILURE() << "expected SzBadInputException";
    } catch (const SzBadInputException& e) {
        EXPECT_NE(std::string{e.what()}.find("could not be opened"),
                  std::string::npos)
            << e.what();
        EXPECT_NE(std::string{e.what()}.find("a-directory"), std::string::npos)
            << e.what();
    }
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

// ---- native status mapping ----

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

/// A native record as libSz builds it: the full struct, session included.
::SzLogRecord NativeRecord(int level, const char* moduleName,
                           const char* message,
                           const char* session = nullptr) {
    ::SzLogRecord record{};
    record.size = sizeof(::SzLogRecord);
    record.level = level;
    record.module = moduleName;
    record.message = message;
    record.timestamp_ns = 1'700'000'000'123'456'789;
    record.thread_id = 42;
    record.session = session;
    return record;
}

TEST_F(SzLoggingNativeTest, TestTrampolineDeliversAndFilters) {
    using senzing::sdk::core::detail::LogCallbackSlot;
    using senzing::sdk::core::detail::OnLogRecord;
    auto calls = std::make_shared<std::atomic<int>>(0);
    LogCallbackSlot slot{[calls](const SzLogRecord& r) {
        EXPECT_EQ(r.Level(), SzLogLevel::Info);
        EXPECT_EQ(r.Module(), "m");
        EXPECT_EQ(r.Message(), "x");
        EXPECT_EQ(r.TimestampNs(),
                  std::optional<int64_t>{1'700'000'000'123'456'789});
        EXPECT_EQ(r.ThreadID(), std::optional<uint64_t>{42});
        ++*calls;
    }};
    auto record = NativeRecord(2, "m:h", "x");
    OnLogRecord(&record, &slot);
    EXPECT_EQ(calls->load(), 1);

    for (const int level : {99, -1, 6}) {  // out of range, or OFF: dropped
        record = NativeRecord(level, "m:h", "x");
        OnLogRecord(&record, &slot);
    }
    record = NativeRecord(2, nullptr, "x");
    OnLogRecord(&record, &slot);
    record = NativeRecord(2, "m:h", nullptr);
    OnLogRecord(&record, &slot);
    record = NativeRecord(2, "m:h", "x");
    OnLogRecord(&record, nullptr);
    OnLogRecord(nullptr, &slot);
    EXPECT_EQ(calls->load(), 1) << "invalid deliveries are dropped";

    slot.active.store(false);
    OnLogRecord(&record, &slot);
    EXPECT_EQ(calls->load(), 1) << "an inactive slot is not called";
}

TEST_F(SzLoggingNativeTest, TestTrampolineReadsSessionOnlyWhenSizeCoversIt) {
    using senzing::sdk::core::detail::LogCallbackSlot;
    using senzing::sdk::core::detail::OnLogRecord;
    auto sessions = std::make_shared<std::vector<std::optional<std::string>>>();
    LogCallbackSlot slot{[sessions](const SzLogRecord& r) {
        sessions->push_back(r.ToEntry().Session);
    }};
    auto record = NativeRecord(2, "m:h", "x", "my-session");
    OnLogRecord(&record, &slot);
    record.size = offsetof(::SzLogRecord, session);  // an older, shorter record
    OnLogRecord(&record, &slot);
    record = NativeRecord(2, "m:h", "x", nullptr);  // a process-level line
    OnLogRecord(&record, &slot);
    ASSERT_EQ(sessions->size(), 3U);
    EXPECT_EQ((*sessions)[0], std::optional<std::string>{"my-session"});
    EXPECT_FALSE((*sessions)[1].has_value()) << "not read past the record";
    EXPECT_FALSE((*sessions)[2].has_value());
}

TEST_F(SzLoggingNativeTest, TestReleaseHookFreesTheSlot) {
    using senzing::sdk::core::detail::LogCallbackSlot;
    using senzing::sdk::core::detail::ReleaseLogSlot;
    auto freed = std::make_shared<std::atomic<bool>>(false);
    auto flag = std::make_shared<DropFlag>(freed);
    auto* slot =
        new LogCallbackSlot([keep = std::move(flag)](const SzLogRecord&) {});
    ReleaseLogSlot(slot);
    EXPECT_TRUE(freed->load()) << "the release hook destroys the callback";
    ReleaseLogSlot(nullptr);  // ignored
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
    // Format first: SetDefaultOutput keeps the default format.
    SzLogging::SetDefaultFormat(SzLogFormat::Jsonl);
    SzLogging::SetDefaultOutput(SzLogOutput::File(path));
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
    EXPECT_TRUE(freed->load()) << "native released the replaced callback";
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
    EXPECT_TRUE(firstFreed->load()) << "native released the replaced one";
    EXPECT_FALSE(secondFreed->load()) << "the current default is kept";
}

// ---- inside-callback rules ----

TEST_F(SzLoggingNativeTest, TestDestroyInsideOwnCallbackFreesAfterItReturns) {
    auto freed = std::make_shared<std::atomic<bool>>(false);
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto self = std::make_shared<std::unique_ptr<SzLogRegistration>>();
    {
        auto flag = std::make_shared<DropFlag>(freed);
        *self = SzLogging::RegisterCallback(
            SzLogLevel::Error,
            [keep = std::move(flag), calls, own = self,
             freed](const SzLogRecord&) {
                own->reset();  // destroys its own registration
                // Still running: native defers the release until it returns,
                // so the captures are alive (ASan checks this access).
                EXPECT_FALSE(freed->load()) << "released while running";
                ++*calls;
            });
    }
    EmitError("self-drop-1");
    EmitError("self-drop-2");
    EXPECT_EQ(calls->load(), 1) << "not called after its destruction";
    EXPECT_TRUE(freed->load())
        << "native released it when its last invocation returned";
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
    EXPECT_EQ(bSlot.use_count(), 2) << "A's callback still holds bSlot";
    a.reset();
    EXPECT_EQ(bSlot.use_count(), 1) << "A released";
}

TEST_F(SzLoggingNativeTest, TestEveryCallWorksInsideCallback) {
    auto outcomes = std::make_shared<std::vector<std::string>>();
    auto innerFreed = std::make_shared<std::atomic<bool>>(false);
    auto registration = SzLogging::RegisterCallback(
        SzLogLevel::Error, [outcomes, innerFreed](const SzLogRecord&) {
            const auto attempt = [&outcomes](const std::string& name,
                                             const std::function<void()>& f) {
                try {
                    f();
                } catch (const std::exception& e) {
                    outcomes->push_back(name + ": " + e.what());
                }
            };
            attempt("RegisterCallback", [&innerFreed] {
                auto flag = std::make_shared<DropFlag>(innerFreed);
                auto inner = SzLogging::RegisterCallback(
                    SzLogLevel::Info,
                    [keep = std::move(flag)](const SzLogRecord&) {});
                inner->SetLevel(SzLogLevel::Warn);
                (void)inner->Level();
            });  // destroyed here, inside the callback
            attempt("SetDefaultOutput",
                    [] { SzLogging::SetDefaultOutput(SzLogOutput::Null()); });
            attempt("SetDefaultFormat",
                    [] { SzLogging::SetDefaultFormat(SzLogFormat::Bare); });
            attempt("SetDefaultCallback", [] {
                SzLogging::SetDefaultCallback(SzLogLevel::Info,
                                              [](const SzLogRecord&) {});
            });
            attempt("SetDefaultLogLevel",
                    [] { SzLogging::SetDefaultLogLevel(SzLogLevel::Error); });
            attempt("Getters", [] {
                (void)SzLogging::GetEffectiveLogLevel();
                (void)SzLogging::GetDefaultOutput();
                (void)SzLogging::GetDefaultFormat();
                (void)SzLogging::GetDefaultLogLevel();
            });
            outcomes->push_back("done");
        });
    EmitError("inside");
    registration.reset();

    ASSERT_EQ(*outcomes, std::vector<std::string>{"done"})
        << "every call succeeded, delivered once";
    EXPECT_TRUE(innerFreed->load())
        << "a registration destroyed inside a callback is released";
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

// ---- engine lifecycle: logging alongside a running environment ----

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
/// all, before Build() (which runs the native init on v5), while the
/// environment runs, after Destroy() and after the environment object is gone.
/// Registrations outlive Destroy() and the environment object.
TEST_F(SzLoggingEngineTest, TestLoggingIndependentOfEnvironment) {
    SzLogging::SetDefaultLogLevel(SzLogLevel::Warn);  // no environment exists
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Warn);
    auto collector = std::make_shared<Collector>();
    auto registration =
        SzLogging::RegisterCallback(SzLogLevel::Error, Into(collector));

    senzing::sdk::test::BootstrapDefaultConfig(settings_, {"TEST"});
    auto env = NewEnvironment("sz-cpp-logging-env");
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Warn)
        << "the environment uses the logging configured outside it";
    (void)env->GetEngine();
    EmitError("env-live");  // a default-output change while the env runs
    EXPECT_EQ(collector->Messages("env-live").size(), 1U)
        << "delivered while the environment runs";
    env->Destroy();

    // After Destroy: logging still works.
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
    registration.reset();

    const auto entries = collector->Take();
    std::cerr << "captured " << entries.size() << " engine records at TRACE\n";
    EXPECT_FALSE(entries.empty()) << "init/AddRecord/destroy logged at TRACE";
    EXPECT_TRUE(
        std::all_of(entries.begin(), entries.end(),
                    [](const SzLogEntry& e) { return !e.Module.empty(); }));
    EXPECT_TRUE(std::any_of(entries.begin(), entries.end(),
                            [](const SzLogEntry& e) {
                                return e.Session ==
                                       std::optional<std::string>{
                                           "sz-cpp-logging-engine"};
                            }))
        << "lines logged in a call on the session carry its name";
}

/// Concurrent delivery to a registration that stays in place: register before
/// init, log from several engine threads, destroy, then unregister.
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
    std::set<uint64_t> threads;
    for (const auto& entry : entries) {
        if (entry.ThreadID) {
            threads.insert(*entry.ThreadID);
        }
    }
    std::cerr << "captured " << entries.size() << " records from "
              << threads.size() << " threads\n";
    EXPECT_GT(threads.size(), 1U) << "delivered from several threads";
}

/// Records, when the callback (the std::function) is freed, whether its
/// blocked invocation had already exited: 1 = freed before, 2 = freed after.
struct FreeProbe {
    FreeProbe(std::shared_ptr<std::atomic<bool>> exitedFlag,
              std::shared_ptr<std::atomic<int>> freedState)
        : exited(std::move(exitedFlag)), freed(std::move(freedState)) {}
    ~FreeProbe() { freed->store(exited->load() ? 2 : 1); }
    FreeProbe(const FreeProbe&) = delete;
    FreeProbe& operator=(const FreeProbe&) = delete;

    std::shared_ptr<std::atomic<bool>> exited;
    std::shared_ptr<std::atomic<int>> freed;
};

/// What the blocking callback shares with the test.
struct BlockState {
    std::atomic<int> calls{0};
    std::atomic<bool> armed{false};    // block the next invocation
    std::atomic<bool> entered{false};  // a blocked invocation is running
    std::mutex mutex;
    std::condition_variable released;
    bool open = false;  // the latch (guarded by mutex)
    std::thread::id mainThread;
};

/// Destroying a registration outside any callback is safe while an environment
/// runs and its threads are logging (no ordering requirement with the
/// environment), and the destructor WAITS for an invocation in flight: one
/// invocation is blocked on a latch inside the callback on an engine thread
/// while the main thread destroys the registration; a helper thread releases
/// the latch after a delay. The destructor must return only after that
/// invocation exited, and the std::function must be freed after it exited.
/// The callback is never invoked afterwards. ASan checks for a use-after-free.
TEST_F(SzLoggingEngineTest, TestDestroyRegistrationWhileEngineLogs) {
    constexpr int kThreads = 4;
    constexpr int kRecordsAfterDestroy = 20;
    constexpr auto kReleaseDelay = std::chrono::milliseconds(200);
    auto state = std::make_shared<BlockState>();
    state->mainThread = std::this_thread::get_id();
    auto exited = std::make_shared<std::atomic<bool>>(false);
    auto freed = std::make_shared<std::atomic<int>>(0);
    auto probe = std::make_shared<FreeProbe>(exited, freed);
    auto registration = SzLogging::RegisterCallback(
        SzLogLevel::Trace, [state, exited, probe](const SzLogRecord&) {
            state->calls.fetch_add(1);
            if (std::this_thread::get_id() == state->mainThread ||
                !state->armed.exchange(false)) {
                return;
            }
            state->entered.store(true);
            std::unique_lock<std::mutex> lock(state->mutex);
            state->released.wait(lock, [&state] { return state->open; });
            exited->store(true);
        });
    probe.reset();  // the callback now holds the only reference
    senzing::sdk::test::BootstrapDefaultConfig(settings_, {"TEST"});
    auto env = NewEnvironment("sz-cpp-logging-destroy-live");
    SzEngine& engine = env->GetEngine();

    // Workers add records until told to stop, so the registration is
    // destroyed while they are logging.
    std::atomic<bool> stop{false};
    std::atomic<int> added{0};
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&engine, &stop, &added, &failures, t] {
            for (int i = 0; !stop.load(); ++i) {
                const std::string id =
                    "LIVE_" + std::to_string(t) + "_" + std::to_string(i);
                const std::string json = R"({"NAME_FULL": "Robert Smith )" +
                                         std::to_string(t) + " " +
                                         std::to_string(i) + R"("})";
                try {
                    engine.AddRecord("TEST", id, json);
                    ++added;
                } catch (const SzException&) {
                    ++failures;
                    return;
                }
            }
        });
    }
    // Block one invocation from the workers' own logging.
    while (added.load() < kThreads && failures.load() == 0) {
        std::this_thread::yield();
    }
    state->armed.store(true);
    while (!state->entered.load() && failures.load() == 0) {
        std::this_thread::yield();
    }
    ASSERT_TRUE(state->entered.load()) << "no invocation was blocked";

    std::thread releaser([&state, kReleaseDelay] {
        std::this_thread::sleep_for(kReleaseDelay);
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->open = true;
        }
        state->released.notify_all();
    });
    const auto before = std::chrono::steady_clock::now();
    registration.reset();  // outside any callback, one invocation in flight
    const auto waited = std::chrono::steady_clock::now() - before;
    EXPECT_TRUE(exited->load())
        << "the destructor returned while the invocation was still running";
    EXPECT_EQ(freed->load(), 2)
        << "the std::function must be freed after the invocation exited "
           "(0 = not freed, 1 = freed before it exited)";
    EXPECT_GE(waited, kReleaseDelay / 2) << "the destructor did not wait";
    releaser.join();
    const int atDestroy = state->calls.load();

    const int addedAtDestroy = added.load();
    while (added.load() < addedAtDestroy + kRecordsAfterDestroy &&
           failures.load() == 0) {
        std::this_thread::yield();
    }
    stop.store(true);
    for (auto& worker : workers) {
        worker.join();
    }
    env->Destroy();

    EXPECT_EQ(failures.load(), 0);
    EXPECT_EQ(state->calls.load(), atDestroy)
        << "never invoked after destruction";
    std::cerr
        << "destructor waited "
        << std::chrono::duration_cast<std::chrono::milliseconds>(waited).count()
        << " ms; " << added.load() - addedAtDestroy
        << " records added after destruction\n";
}

/// SetDefaultLogLevel before the first initialization is user configuration:
/// every later component initialization keeps it (init would otherwise apply
/// ERROR).
TEST_F(SzLoggingEngineTest, TestDefaultLevelSetBeforeInitSurvivesInit) {
    SzLogging::SetDefaultLogLevel(SzLogLevel::Warn);
    senzing::sdk::test::BootstrapDefaultConfig(settings_, {"TEST"});
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Warn)
        << "kept through the config manager's init";
    auto env = SzCoreEnvironment::NewBuilder()
                   .InstanceName("sz-cpp-logging-user-level")
                   .Settings(settings_)
                   .Build();
    (void)env->GetEngine();
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Warn)
        << "kept through the environment's init";
    env->Destroy();
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Warn);
}

/// Without user configuration, initialization applies ERROR to the default
/// output (v5 SzEnvironment_init has no verbose flag, GDEV-5157). Needs a
/// process in which nothing configured logging yet.
TEST_F(SzLoggingEngineTest, TestInitAppliesErrorWithoutUserConfig) {
    if (g_userConfigured) {
        GTEST_SKIP() << "needs a fresh process (CTest runs each test in its "
                        "own); an earlier test configured logging";
    }
    senzing::sdk::test::BootstrapDefaultConfig(settings_, {"TEST"});
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Error)
        << "config manager init with no user configuration";
    auto env = NewEnvironment("sz-cpp-logging-init-default");
    (void)env->GetEngine();
    EXPECT_EQ(SzLogging::GetEffectiveLogLevel(), SzLogLevel::Error)
        << "environment init with no user configuration";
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
    registration.reset();

    std::cerr << "captured " << afterReinit.size()
              << " records after Reinitialize()\n";
    EXPECT_FALSE(afterReinit.empty()) << "still delivered after Reinitialize()";
}

TEST_F(SzLoggingNativeTest,
       TestDestroyFromAnotherThreadWhileDelivering) {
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
    ASSERT_GE(calls->load(), 50) << "delivery while emitters log";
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

}  // namespace
