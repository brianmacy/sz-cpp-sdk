// search_threadpool.cpp -- run many searches concurrently on a pool of worker
// threads.
//
// Shows: SzEngine is thread-safe, so one engine is shared by every worker.
// Worker std::threads claim search tasks from a shared atomic index, call
// SearchByAttributes, time each search and count RESOLVED_ENTITIES; the
// main thread then summarizes the results (fastest, slowest, most matches).
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk and nlohmann/json (and
//        Threads).
// Run:   ./code-snippets/searching/search_threadpool
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <utility>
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

constexpr std::size_t kSearchCount = 20;
constexpr int kWorkerCount = 4;

struct SearchTask {
    std::string name;
    std::string attributes;
};

struct SearchResult {
    std::string name;
    std::size_t matches = 0;
    double millis = 0.0;
};

void LoadTestData(senzing::sdk::SzEngine& engine) {
    const std::array<std::pair<const char*, const char*>, 5> records{{
        {"SEARCH_TEST_001",
         R"({"NAME_FIRST":"Alice","NAME_LAST":"Johnson","EMAIL_ADDRESS":"alice.johnson@email.com","PHONE_NUMBER":"555-0001"})"},
        {"SEARCH_TEST_002",
         R"({"NAME_FIRST":"Bob","NAME_LAST":"Smith","EMAIL_ADDRESS":"bob.smith@email.com","PHONE_NUMBER":"555-0002"})"},
        {"SEARCH_TEST_003",
         R"({"NAME_FIRST":"Carol","NAME_LAST":"Williams","EMAIL_ADDRESS":"carol.williams@email.com","PHONE_NUMBER":"555-0003"})"},
        {"SEARCH_TEST_004",
         R"({"NAME_FIRST":"David","NAME_LAST":"Brown","EMAIL_ADDRESS":"david.brown@email.com","PHONE_NUMBER":"555-0004"})"},
        {"SEARCH_TEST_005",
         R"({"NAME_FIRST":"Emma","NAME_LAST":"Davis","EMAIL_ADDRESS":"emma.davis@email.com","PHONE_NUMBER":"555-0005"})"},
    }};
    for (const auto& [recordID, record] : records) {
        engine.AddRecord("TEST", recordID, record);
    }
    std::cout << "Loaded " << records.size() << " records to search\n";
}

std::vector<SearchTask> MakeTasks() {
    const std::array<std::pair<const char*, const char*>, 8> patterns{{
        {"Full name - Alice Johnson", R"({"NAME_FULL":"Alice Johnson"})"},
        {"Name - Bob Smith", R"({"NAME_FIRST":"Bob","NAME_LAST":"Smith"})"},
        {"Email", R"({"EMAIL_ADDRESS":"alice.johnson@email.com"})"},
        {"Phone", R"({"PHONE_NUMBER":"555-0002"})"},
        {"Name + phone",
         R"({"NAME_FULL":"Carol Williams","PHONE_NUMBER":"555-0003"})"},
        {"Name - David Brown", R"({"NAME_FIRST":"David","NAME_LAST":"Brown"})"},
        {"Name + email",
         R"({"NAME_FULL":"Emma Davis","EMAIL_ADDRESS":"emma.davis@email.com"})"},
        {"No match", R"({"NAME_FULL":"Nonexistent Person"})"},
    }};
    std::vector<SearchTask> tasks;
    for (std::size_t i = 0; i < kSearchCount; ++i) {
        const auto& [name, attributes] = patterns[i % patterns.size()];
        tasks.push_back(
            {std::string{name} + " #" + std::to_string(i + 1), attributes});
    }
    return tasks;
}

SearchResult RunSearch(senzing::sdk::SzEngine& engine, const SearchTask& task) {
    const auto start = std::chrono::steady_clock::now();
    const std::string response = engine.SearchByAttributes(task.attributes);
    const std::chrono::duration<double, std::milli> elapsed =
        std::chrono::steady_clock::now() - start;
    const auto json = nlohmann::json::parse(response);
    const auto matches = json.contains("RESOLVED_ENTITIES")
                             ? json["RESOLVED_ENTITIES"].size()
                             : std::size_t{0};
    return {task.name, matches, elapsed.count()};
}

void Summarize(const std::vector<SearchResult>& results, double seconds) {
    std::size_t total = 0;
    double totalMillis = 0.0;
    for (const auto& result : results) {
        total += result.matches;
        totalMillis += result.millis;
    }
    const auto byTime = [](const SearchResult& a, const SearchResult& b) {
        return a.millis < b.millis;
    };
    const auto& fastest =
        *std::min_element(results.begin(), results.end(), byTime);
    const auto& slowest =
        *std::max_element(results.begin(), results.end(), byTime);
    const auto& most =
        *std::max_element(results.begin(), results.end(),
                          [](const SearchResult& a, const SearchResult& b) {
                              return a.matches < b.matches;
                          });
    std::cout << "Searches: " << results.size() << ", matches: " << total
              << "\n"
              << "Average search: "
              << totalMillis / static_cast<double>(results.size()) << " ms\n"
              << "Fastest: " << fastest.name << " (" << fastest.millis
              << " ms)\n"
              << "Slowest: " << slowest.name << " (" << slowest.millis
              << " ms)\n"
              << "Most matches: " << most.name << " (" << most.matches << ")\n"
              << "Wall time: " << seconds << " s, "
              << static_cast<double>(results.size()) / seconds
              << " searches/s with " << kWorkerCount << " threads\n";
}

}  // namespace

int main() {
    try {
        const auto env = CreateEnvironment("search_threadpool");
        senzing::sdk::SzEngine& engine = env->GetEngine();
        LoadTestData(engine);

        const std::vector<SearchTask> tasks = MakeTasks();
        std::vector<SearchResult> results(tasks.size());
        std::atomic<std::size_t> next{0};
        std::atomic<int> errors{0};

        const auto start = std::chrono::steady_clock::now();
        std::vector<std::thread> workers;
        // Joins every worker on ANY exit from this scope. Destroying a
        // joinable std::thread calls std::terminate, so without it an
        // exception on this thread (such as a failed thread start) would abort
        // the process instead of reaching the catch below.
        struct JoinGuard {
            std::vector<std::thread>& threads;
            ~JoinGuard() {
                for (auto& thread : threads) {
                    if (thread.joinable()) {
                        thread.join();
                    }
                }
            }
        } joinGuard{workers};
        for (int id = 0; id < kWorkerCount; ++id) {
            workers.emplace_back([&] {
                // Each worker claims the next unclaimed task until none is
                // left.
                for (std::size_t i = next++; i < tasks.size(); i = next++) {
                    try {
                        results[i] = RunSearch(engine, tasks[i]);
                    } catch (const std::exception& e) {
                        ++errors;
                        results[i].name = tasks[i].name;
                        std::cerr << tasks[i].name << ": " << e.what() << "\n";
                    }
                }
            });
        }
        for (auto& worker : workers) {
            worker.join();  // joinGuard skips threads already joined
        }
        const std::chrono::duration<double> elapsed =
            std::chrono::steady_clock::now() - start;

        Summarize(results, elapsed.count());
        if (errors > 0) {
            std::cerr << "Searches failed: " << errors << "\n";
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
