// redo_with_info_continuous.cpp -- a continuous redo processor that asks for
// the "with info" document and reports what each redo changed.
//
// Shows: ProcessRedoRecord(redo, SzWithInfo) returns a JSON document naming
// the record (DATA_SOURCE, RECORD_ID) and the AFFECTED_ENTITIES -- the input
// downstream systems use to refresh the entities that changed. The loop
// polls GetRedoRecord, sleeps when idle and stops on Ctrl+C or after
// kMaxRuntime (demo cap); with an empty repository it first loads a few
// overlapping records.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk and nlohmann/json (and
//        Threads).
// Run:   ./code-snippets/redo/redo_with_info_continuous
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
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <ostream>
#include <set>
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

volatile std::sig_atomic_t gStopRequested = 0;

extern "C" void OnSigint(int /*signal*/) { gStopRequested = 1; }

/// What the "with info" documents reported.
struct InfoTracker {
    int processed = 0;
    int errors = 0;
    std::map<std::string, int> byDataSource;
    std::set<int64_t> affectedEntities;

    void Add(const std::string& infoJson) {
        const auto info = nlohmann::json::parse(infoJson);
        // A redo for a record names it; a redo that re-evaluates an entity
        // has an empty DATA_SOURCE / RECORD_ID.
        const std::string dataSource = info.value("DATA_SOURCE", "");
        if (!dataSource.empty()) {
            ++byDataSource[dataSource];
            std::cout << "Redo for record " << dataSource << ":"
                      << info.value("RECORD_ID", "");
        } else {
            ++byDataSource["(entity re-evaluation)"];
            std::cout << "Redo entity re-evaluation";
        }
        std::cout << " affected entities";
        for (const auto& entity :
             info.value("AFFECTED_ENTITIES", nlohmann::json::array())) {
            const auto entityID = entity.at("ENTITY_ID").get<int64_t>();
            affectedEntities.insert(entityID);
            std::cout << " " << entityID;
        }
        std::cout << "\n";
    }
};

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
        const auto env = CreateEnvironment("redo_with_info_continuous");
        senzing::sdk::SzEngine& engine = env->GetEngine();
        LoadSampleRecords(engine);

        std::cout << "Processing redo with info for up to "
                  << kMaxRuntime.count() << " s (Ctrl+C stops)\n";
        const auto start = std::chrono::steady_clock::now();
        InfoTracker tracker;
        std::ofstream failed{kFailedRedoFile, std::ios::app};
        while (gStopRequested == 0 &&
               std::chrono::steady_clock::now() - start < kMaxRuntime) {
            const std::string redo = engine.GetRedoRecord();
            if (redo.empty()) {
                std::this_thread::sleep_for(kPollInterval);
                continue;
            }
            const auto info = ProcessRedoWithRetry(
                engine, redo, senzing::sdk::SzWithInfo, failed);
            if (!info) {
                ++tracker.errors;
                continue;
            }
            ++tracker.processed;
            // The redo is already applied; an unexpected info shape must not
            // stop the service, only skip this record's statistics.
            try {
                tracker.Add(*info);
            } catch (const nlohmann::json::exception& e) {
                std::cerr << "Could not read the redo info: " << e.what() << "\n";
            }
        }

        std::cout << "\nRedo records processed: " << tracker.processed << "\n"
                  << "Errors (set aside in " << kFailedRedoFile
                  << "): " << tracker.errors << "\n"
                  << "Distinct entities affected: "
                  << tracker.affectedEntities.size() << "\n";
        for (const auto& [dataSource, count] : tracker.byDataSource) {
            std::cout << "  " << dataSource << ": " << count
                      << " redo records\n";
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
