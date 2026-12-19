// redo_continuous.cpp -- a long-running redo processor that polls for redo
// records and processes them as they appear.
//
// Shows: the redo service loop: CountRedoRecords, GetRedoRecord (an empty
// string means none is waiting), ProcessRedoRecord, a short sleep when idle,
// and a graceful stop on Ctrl+C (SIGINT). In production this runs alongside
// your loaders; for the demo it stops after kMaxRuntime. With an empty
// repository there is nothing to process, so the snippet first loads a few
// overlapping records.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk (and Threads).
// Run:   ./code-snippets/redo/redo_continuous
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <thread>
#include <utility>

#include "senzing/sdk/SzConfigManager.hpp"
#include "senzing/sdk/SzEngine.hpp"
#include "senzing/sdk/SzException.hpp"
#include "senzing/sdk/core/SzCoreEnvironment.hpp"

namespace {

// ---- Setup (the same in every snippet, so each file stands alone) ---------

/// The repository settings: SENZING_ENGINE_CONFIGURATION_JSON when it is set,
/// otherwise an in-memory repository (CONNECTION "internal://", Senzing 4.3+)
/// over the detected install paths: the Homebrew cask, then /opt/senzing.
std::string GetSettings() {
    const char* settings = std::getenv("SENZING_ENGINE_CONFIGURATION_JSON");
    if (settings != nullptr && *settings != '\0') {
        return settings;
    }
    std::string configPath = "/etc/opt/senzing";
    std::string resourcePath = "/opt/senzing/er/resources";
    std::string supportPath = "/opt/senzing/data";
    for (const char* brew :
         {"/opt/homebrew/opt/senzing", "/usr/local/opt/senzing"}) {
        const std::filesystem::path base{brew};
        if (std::filesystem::exists(base / "er/resources")) {
            configPath = (base / "er/etc").string();
            resourcePath = (base / "er/resources").string();
            supportPath = (base / "data").string();
            break;
        }
    }
    return R"({"PIPELINE":{"CONFIGPATH":")" + configPath +
           R"(","RESOURCEPATH":")" + resourcePath + R"(","SUPPORTPATH":")" +
           supportPath + R"("},"SQL":{"CONNECTION":"internal://na:na@"}})";
}

/// Builds the environment (one per process) and registers a default
/// configuration if the repository has none yet (a new repository is empty).
/// The returned environment calls Destroy() when it goes out of scope.
std::unique_ptr<senzing::sdk::core::SzCoreEnvironment> CreateEnvironment(
    const std::string& instanceName) {
    auto env = senzing::sdk::core::SzCoreEnvironment::NewBuilder()
                   .InstanceName(instanceName)
                   .Settings(GetSettings())
                   .VerboseLogging(false)
                   .Build();
    senzing::sdk::SzConfigManager& configManager = env->GetConfigManager();
    if (configManager.GetDefaultConfigID() == 0) {
        const auto config = configManager.CreateConfig();
        configManager.SetDefaultConfigID(configManager.RegisterConfig(
            config->Export(), "Default configuration"));
    }
    return env;
}

/// Prints a Senzing exception with its error code.
void PrintSzException(const senzing::sdk::SzException& e) {
    std::cerr << "Senzing error";
    if (e.ErrorCode()) {
        std::cerr << " " << *e.ErrorCode();
    }
    std::cerr << ": " << e.what() << "\n";
}

constexpr std::chrono::seconds kMaxRuntime{5};           // demo cap
constexpr std::chrono::milliseconds kPollInterval{100};  // idle wait
constexpr int kStatsInterval = 5;

volatile std::sig_atomic_t gStopRequested = 0;

extern "C" void OnSigint(int /*signal*/) { gStopRequested = 1; }

constexpr int kMaxRetries = 3;
constexpr const char* kFailedRedoFile = "failed_redo.jsonl";

/// Processes one redo record. GetRedoRecord has already removed it from the
/// queue, so it must never be silently dropped: a retryable error is retried
/// with bounded backoff (200 ms, 400 ms, 800 ms), and a record that still
/// fails, or is rejected as bad input, is appended to `failed` (one JSON per
/// line) so it can be replayed. Unrecoverable errors propagate and stop the
/// service. Returns the response, or std::nullopt when the record was set
/// aside.
std::optional<std::string> ProcessRedoWithRetry(senzing::sdk::SzEngine& engine,
                                                const std::string& redo,
                                                senzing::sdk::SzFlags flags,
                                                std::ostream& failed) {
    for (int attempt = 0;; ++attempt) {
        try {
            return engine.ProcessRedoRecord(redo, flags);
        } catch (const senzing::sdk::SzRetryableException& e) {
            if (attempt < kMaxRetries) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds{100 << (attempt + 1)});
                continue;
            }
            std::cerr << "Redo still failing after " << kMaxRetries
                      << " retries, set aside: " << e.what() << "\n";
        } catch (const senzing::sdk::SzBadInputException& e) {
            std::cerr << "Redo record rejected, set aside: " << e.what() << "\n";
        }
        failed << redo << "\n";
        return std::nullopt;
    }
}

/// Records that share names, addresses and phones: loading them queues redo.
void LoadSampleRecords(senzing::sdk::SzEngine& engine) {
    const std::array<std::pair<const char*, const char*>, 8> records{{
        {"R1",
         R"({"NAME_FULL":"Robert Smith","DATE_OF_BIRTH":"1978-12-11","ADDR_FULL":"123 Main St, Las Vegas NV 89132","PHONE_NUMBER":"702-919-1300"})"},
        {"R2",
         R"({"NAME_FULL":"Bob Smith","DATE_OF_BIRTH":"1978-12-11","ADDR_FULL":"123 Main Street, Las Vegas NV 89132","EMAIL_ADDRESS":"bsmith@work.com"})"},
        {"R3",
         R"({"NAME_FULL":"Robert Smith Jr","DATE_OF_BIRTH":"2004-02-03","ADDR_FULL":"123 Main St, Las Vegas NV 89132","PHONE_NUMBER":"702-919-1300"})"},
        {"R4",
         R"({"NAME_FULL":"B Smith","EMAIL_ADDRESS":"bsmith@work.com","PHONE_NUMBER":"702-919-1300"})"},
        {"R5",
         R"({"NAME_FULL":"Robbie Smith","DRIVERS_LICENSE_NUMBER":"112233","DRIVERS_LICENSE_STATE":"NV","ADDR_FULL":"123 Main St, Las Vegas NV 89132"})"},
        {"R6",
         R"({"NAME_FULL":"Robert Smith","DRIVERS_LICENSE_NUMBER":"112233","DRIVERS_LICENSE_STATE":"NV","DATE_OF_BIRTH":"1978-12-11"})"},
        {"R7",
         R"({"NAME_FULL":"Jane Smith","ADDR_FULL":"123 Main St, Las Vegas NV 89132","PHONE_NUMBER":"702-919-1300"})"},
        {"R8",
         R"({"NAME_FULL":"Janie Smith","EMAIL_ADDRESS":"jsmith@home.com","PHONE_NUMBER":"702-919-1300"})"},
    }};
    for (const auto& [recordID, record] : records) {
        engine.AddRecord("TEST", recordID, record);
    }
}

}  // namespace

int main() {
    std::signal(SIGINT, OnSigint);
    try {
        const auto env = CreateEnvironment("redo_continuous");
        senzing::sdk::SzEngine& engine = env->GetEngine();
        LoadSampleRecords(engine);

        std::cout << "Processing redo for up to " << kMaxRuntime.count()
                  << " s (Ctrl+C stops)\n";
        const auto start = std::chrono::steady_clock::now();
        std::ofstream failed{kFailedRedoFile, std::ios::app};
        int processed = 0;
        int errors = 0;
        while (gStopRequested == 0 &&
               std::chrono::steady_clock::now() - start < kMaxRuntime) {
            if (engine.CountRedoRecords() == 0) {
                std::this_thread::sleep_for(kPollInterval);
                continue;
            }
            const std::string redo = engine.GetRedoRecord();
            if (redo.empty()) {
                continue;  // another process took it
            }
            if (!ProcessRedoWithRetry(engine, redo, senzing::sdk::SzRedoDefaultFlags,
                                      failed)) {
                ++errors;
            } else if (++processed % kStatsInterval == 0) {
                std::cout << "Processed " << processed << " redo records\n";
            }
        }

        const std::chrono::duration<double> elapsed =
            std::chrono::steady_clock::now() - start;
        std::cout << (gStopRequested != 0 ? "Stopped by Ctrl+C"
                                          : "Reached the demo time limit")
                  << " after " << elapsed.count() << " s\n"
                  << "Redo records processed: " << processed << "\n"
                  << "Errors (set aside in " << kFailedRedoFile
                  << "): " << errors << "\n";
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
