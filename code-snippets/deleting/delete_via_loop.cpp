// delete_via_loop.cpp -- delete many records in batches, retrying retryable
// failures.
//
// Shows: loading test records, then a DeleteRecord loop in batches with
// progress reporting, a bounded retry on SzRetryableException, and a final
// check with GetRecord (SzNotFoundException means deleted).
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk (and Threads).
// Run:   ./code-snippets/deleting/delete_via_loop
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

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

constexpr const char* kDataSource = "TEST";
constexpr int kTotalRecords = 200;  // records to create, then delete
constexpr int kBatchSize = 50;      // records per batch
constexpr int kMaxAttempts = 3;     // attempts per record before giving up
constexpr int kProgressInterval = 25;
constexpr std::chrono::milliseconds kRetryDelay{100};

struct Counters {
    int deleted = 0;
    int errors = 0;
    int retries = 0;
};

std::string RecordID(int number) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "DELETE_LOOP_REC_%04d", number);
    return buffer;
}

void CreateTestRecords(senzing::sdk::SzEngine& engine) {
    for (int i = 1; i <= kTotalRecords; ++i) {
        const std::string n = std::to_string(i);
        const std::string record =
            R"({"NAME_FIRST":"TestPerson)" + n +
            R"(","NAME_LAST":"ForDeletion","EMAIL_ADDRESS":"test.person.)" + n +
            R"(@example.com","PHONE_NUMBER":"555-)" + std::to_string(1000 + i) +
            R"(","ADDR_FULL":")" + n +
            R"( Test Street, Delete City, DC 20001"})";
        engine.AddRecord(kDataSource, RecordID(i), record);
        if (i % 50 == 0) {
            std::cout << "Created " << i << " of " << kTotalRecords
                      << " records\n";
        }
    }
}

/// Deletes one record, retrying only errors Senzing marks as retryable.
void DeleteWithRetry(senzing::sdk::SzEngine& engine, const std::string& id,
                     Counters& counters) {
    for (int attempt = 1;; ++attempt) {
        try {
            engine.DeleteRecord(kDataSource, id);
            return;
        } catch (const senzing::sdk::SzRetryableException& e) {
            if (attempt >= kMaxAttempts) {
                throw;
            }
            ++counters.retries;
            std::cerr << "Attempt " << attempt << " for " << id << " failed ("
                      << e.what() << "); retrying\n";
            std::this_thread::sleep_for(kRetryDelay);
        }
    }
}

void DeleteInBatches(senzing::sdk::SzEngine& engine, Counters& counters) {
    for (int start = 1; start <= kTotalRecords; start += kBatchSize) {
        const int end = std::min(start + kBatchSize - 1, kTotalRecords);
        std::cout << "Batch: records " << start << " to " << end << "\n";
        for (int i = start; i <= end; ++i) {
            try {
                DeleteWithRetry(engine, RecordID(i), counters);
                ++counters.deleted;
            } catch (const senzing::sdk::SzException& e) {
                ++counters.errors;
                std::cerr << "Failed to delete " << RecordID(i) << ": "
                          << e.what() << "\n";
            }
            const int processed = counters.deleted + counters.errors;
            if (processed % kProgressInterval == 0) {
                std::cout << "Progress: " << processed << "/" << kTotalRecords
                          << " (" << counters.deleted << " deleted, "
                          << counters.errors << " errors, " << counters.retries
                          << " retries)\n";
            }
        }
    }
}

/// Samples every 20th record: GetRecord must throw SzNotFoundException.
std::vector<std::string> FindRemaining(senzing::sdk::SzEngine& engine) {
    std::vector<std::string> remaining;
    for (int i = 20; i <= kTotalRecords; i += 20) {
        try {
            engine.GetRecord(kDataSource, RecordID(i));
            remaining.push_back(RecordID(i));
        } catch (const senzing::sdk::SzNotFoundException&) {
            // Deleted, as expected.
        }
    }
    return remaining;
}

}  // namespace

int main() {
    try {
        const auto env = CreateEnvironment("delete_via_loop");
        senzing::sdk::SzEngine& engine = env->GetEngine();

        std::cout << "1. Creating " << kTotalRecords << " test records\n";
        CreateTestRecords(engine);

        std::cout << "2. Deleting them in batches of " << kBatchSize << "\n";
        Counters counters;
        const auto start = std::chrono::steady_clock::now();
        DeleteInBatches(engine, counters);
        const std::chrono::duration<double> elapsed =
            std::chrono::steady_clock::now() - start;

        std::cout << "3. Deleted " << counters.deleted << ", errors "
                  << counters.errors << ", retries " << counters.retries
                  << " in " << elapsed.count() << " s\n";

        const auto remaining = FindRemaining(engine);
        std::cout << "4. Verification: " << remaining.size()
                  << " sampled records remain\n";
        if (counters.errors > 0 || !remaining.empty()) {
            return EXIT_FAILURE;
        }
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
