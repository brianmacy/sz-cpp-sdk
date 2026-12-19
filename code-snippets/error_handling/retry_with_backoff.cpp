// retry_with_backoff.cpp -- retry retryable Senzing errors with bounded
// exponential backoff.
//
// Shows: catching SzRetryableException (transient database errors and the
// like) to retry AddRecord with a growing delay, skipping records that fail
// with SzBadInputException (retrying cannot fix bad input), and aborting the
// batch on any other error.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk (and Threads).
// Run:   ./code-snippets/error_handling/retry_with_backoff
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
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

constexpr int kMaxRetries = 3;

/// Adds a record, retrying SzRetryableException up to maxRetries times with
/// a delay of 200 ms, 400 ms, 800 ms, ... Other errors propagate at once.
std::string AddRecordWithRetry(senzing::sdk::SzEngine& engine,
                               const std::string& dataSource,
                               const std::string& recordID,
                               const std::string& record, int maxRetries) {
    for (int attempt = 0;; ++attempt) {
        try {
            return engine.AddRecord(dataSource, recordID, record);
        } catch (const senzing::sdk::SzRetryableException& e) {
            if (attempt >= maxRetries) {
                throw;
            }
            const std::chrono::milliseconds delay{100 << (attempt + 1)};
            std::cerr << "  Retryable error on " << recordID << " (attempt "
                      << attempt + 1 << "/" << maxRetries << "): " << e.what()
                      << "\n";
            std::this_thread::sleep_for(delay);
        }
    }
}

}  // namespace

int main() {
    try {
        const auto env = CreateEnvironment("retry_with_backoff");
        senzing::sdk::SzEngine& engine = env->GetEngine();

        const std::array<std::pair<const char*, const char*>, 3> records{{
            {"1001",
             R"({"NAME_FULL":"Alice Smith","EMAIL_ADDRESS":"alice@example.com"})"},
            {"1002", R"({"NAME_FULL":"Bob Jones","PHONE_NUMBER":"555-1234"})"},
            {"1003",
             R"({"NAME_FULL":"Carol White","EMAIL_ADDRESS":"carol@example.com"})"},
        }};

        for (const auto& [recordID, record] : records) {
            try {
                AddRecordWithRetry(engine, "TEST", recordID, record,
                                   kMaxRetries);
                std::cout << "Added record " << recordID << "\n";
            } catch (const senzing::sdk::SzBadInputException& e) {
                // Bad input will not succeed on retry -- skip the record.
                std::cerr << "Skipping " << recordID << ": bad input - "
                          << e.what() << "\n";
            }
            // Anything else (retries exhausted, unrecoverable) aborts the
            // batch via the handlers below.
        }
        std::cout << "All records processed.\n";
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
