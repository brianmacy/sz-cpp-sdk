// redo_continuous_via_futures.cpp -- a continuous redo processor that runs
// ProcessRedoRecord concurrently with std::async futures.
//
// Shows: one thread polls GetRedoRecord and hands each redo record to
// std::async; at most kMaxInFlight futures run at once (when full, wait for
// the oldest). SzEngine is thread-safe, so all tasks share one engine.
// future::get() rethrows a task's exception, so errors surface where the
// result is collected. Stops on Ctrl+C or after kMaxRuntime (demo cap);
// with an empty repository it first loads a few overlapping records.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk (and Threads).
// Run:   ./code-snippets/redo/redo_continuous_via_futures
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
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
constexpr std::size_t kMaxInFlight = 4;                  // concurrent tasks

volatile std::sig_atomic_t gStopRequested = 0;

extern "C" void OnSigint(int /*signal*/) { gStopRequested = 1; }

constexpr int kMaxRetries = 3;
constexpr const char* kFailedRedoFile = "failed_redo.jsonl";

struct Counters {
    int processed = 0;
    int errors = 0;
};

/// A redo record and the task processing it. The record is kept beside its
/// task because GetRedoRecord has already removed it from the queue: if the
/// task fails, this is the only copy left.
struct RedoTask {
    std::string redo;
    std::future<void> done;
};

/// Runs on a worker: processes one redo record, retrying SzRetryableException
/// with bounded backoff (200 ms, 400 ms, 800 ms). A final failure propagates
/// to CollectOldest through the future.
void ProcessRedoWithRetry(senzing::sdk::SzEngine& engine,
                          const std::string& redo) {
    for (int attempt = 0;; ++attempt) {
        try {
            engine.ProcessRedoRecord(redo);
            return;
        } catch (const senzing::sdk::SzRetryableException&) {
            if (attempt >= kMaxRetries) {
                throw;
            }
            std::this_thread::sleep_for(
                std::chrono::milliseconds{100 << (attempt + 1)});
        }
    }
}

/// Waits for the oldest task and records its outcome. A record that still
/// fails after its retries, or is rejected as bad input, is appended to
/// `failed` (one JSON per line) for replay rather than dropped. Unrecoverable
/// errors propagate and stop the service.
void CollectOldest(std::deque<RedoTask>& inFlight, Counters& counters,
                   std::ostream& failed) {
    RedoTask task = std::move(inFlight.front());
    inFlight.pop_front();
    try {
        task.done.get();  // rethrows the task's exception, if any
        ++counters.processed;
    } catch (const senzing::sdk::SzRetryableException& e) {
        ++counters.errors;
        failed << task.redo << "\n";
        std::cerr << "Redo still failing after " << kMaxRetries
                  << " retries, set aside: " << e.what() << "\n";
    } catch (const senzing::sdk::SzBadInputException& e) {
        ++counters.errors;
        failed << task.redo << "\n";
        std::cerr << "Redo record rejected, set aside: " << e.what() << "\n";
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
        const auto env = CreateEnvironment("redo_continuous_via_futures");
        senzing::sdk::SzEngine& engine = env->GetEngine();
        LoadSampleRecords(engine);

        std::cout << "Processing redo with up to " << kMaxInFlight
                  << " concurrent tasks for up to " << kMaxRuntime.count()
                  << " s (Ctrl+C stops)\n";
        const auto start = std::chrono::steady_clock::now();
        std::deque<RedoTask> inFlight;
        Counters counters;
        std::ofstream failed{kFailedRedoFile, std::ios::app};
        // A std::async future waits for its task when destroyed, so every
        // task finishes before the environment goes away, also when an
        // unrecoverable error unwinds the loop below.
        while (gStopRequested == 0 &&
               std::chrono::steady_clock::now() - start < kMaxRuntime) {
            // Make room BEFORE fetching, so no fetched record is held while
            // a collected task's error unwinds.
            if (inFlight.size() >= kMaxInFlight) {
                CollectOldest(inFlight, counters, failed);
            }
            std::string redo = engine.GetRedoRecord();
            if (redo.empty()) {
                // Nothing waiting: finish what is running, then idle.
                while (!inFlight.empty()) {
                    CollectOldest(inFlight, counters, failed);
                }
                std::this_thread::sleep_for(kPollInterval);
                continue;
            }
            auto done = std::async(std::launch::async, [&engine, redo] {
                ProcessRedoWithRetry(engine, redo);
            });
            inFlight.push_back({std::move(redo), std::move(done)});
        }
        while (!inFlight.empty()) {
            CollectOldest(inFlight, counters, failed);
        }

        const std::chrono::duration<double> elapsed =
            std::chrono::steady_clock::now() - start;
        std::cout << (gStopRequested != 0 ? "Stopped by Ctrl+C"
                                          : "Reached the demo time limit")
                  << " after " << elapsed.count() << " s\n"
                  << "Redo records processed: " << counters.processed << "\n"
                  << "Errors (set aside in " << kFailedRedoFile
                  << "): " << counters.errors << "\n";
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
