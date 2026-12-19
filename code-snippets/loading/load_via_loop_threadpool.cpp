// load_via_loop_threadpool.cpp -- load records concurrently from a pool of
// worker threads.
//
// Shows: SzEngine is thread-safe, so one engine (env->GetEngine()) is shared
// by every worker. The main thread produces records into a bounded queue;
// worker std::threads take them and call AddRecord. Closing the queue tells
// the workers to finish.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk (and Threads).
// Run:   ./code-snippets/loading/load_via_loop_threadpool
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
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

constexpr int kTotalRecords = 100;
constexpr int kWorkerCount = 4;
constexpr std::size_t kQueueCapacity = 50;
constexpr int kProgressInterval = 25;

struct LoadTask {
    std::string recordID;
    std::string record;
};

/// A bounded multi-producer/multi-consumer queue. Push blocks while full;
/// Pop blocks while empty and returns nullopt once closed and drained.
class TaskQueue {
   public:
    void Push(LoadTask task) {
        std::unique_lock lock{mutex_};
        notFull_.wait(lock, [this] { return tasks_.size() < kQueueCapacity; });
        tasks_.push_back(std::move(task));
        notEmpty_.notify_one();
    }
    std::optional<LoadTask> Pop() {
        std::unique_lock lock{mutex_};
        notEmpty_.wait(lock, [this] { return closed_ || !tasks_.empty(); });
        if (tasks_.empty()) {
            return std::nullopt;
        }
        LoadTask task = std::move(tasks_.front());
        tasks_.pop_front();
        notFull_.notify_one();
        return task;
    }
    void Close() {
        std::lock_guard lock{mutex_};
        closed_ = true;
        notEmpty_.notify_all();
    }

   private:
    std::mutex mutex_;
    std::condition_variable notEmpty_;
    std::condition_variable notFull_;
    std::deque<LoadTask> tasks_;
    bool closed_ = false;
};

LoadTask MakeTask(int i) {
    char id[32];
    std::snprintf(id, sizeof id, "THREAD_LOAD_REC_%06d", i);
    char dob[16];
    std::snprintf(dob, sizeof dob, "199%d-%02d-%02d", i % 10, i % 12 + 1,
                  i % 28 + 1);
    const std::string n = std::to_string(i);
    return {
        id,
        R"({"NAME_FIRST":"ThreadPerson)" + n +
            R"(","NAME_LAST":"TestRecord","EMAIL_ADDRESS":"thread.person.)" +
            n + R"(@example.com","PHONE_NUMBER":"555-)" +
            std::to_string(1000 + i) + R"(","ADDR_FULL":")" + n +
            R"( Thread Avenue, Load City, LC 30001","DATE_OF_BIRTH":")" + dob +
            R"("})"};
}

}  // namespace

int main() {
    try {
        const auto env = CreateEnvironment("load_via_loop_threadpool");
        senzing::sdk::SzEngine& engine = env->GetEngine();

        TaskQueue queue;
        std::atomic<int> loaded{0};
        std::atomic<int> errors{0};

        std::cout << "Loading " << kTotalRecords << " records with "
                  << kWorkerCount << " threads\n";
        const auto start = std::chrono::steady_clock::now();

        std::vector<std::thread> workers;
        // Closes the queue and joins every worker on ANY exit from this
        // scope. Destroying a joinable std::thread calls std::terminate, so
        // without it an exception on this thread (MakeTask, Push, a failed
        // thread start) would abort the process instead of reaching the catch
        // below.
        struct JoinGuard {
            TaskQueue& queue;
            std::vector<std::thread>& threads;
            ~JoinGuard() {
                queue.Close();
                for (auto& thread : threads) {
                    if (thread.joinable()) {
                        thread.join();
                    }
                }
            }
        } joinGuard{queue, workers};
        for (int id = 0; id < kWorkerCount; ++id) {
            workers.emplace_back([&engine, &queue, &loaded, &errors, id] {
                while (auto task = queue.Pop()) {
                    try {
                        engine.AddRecord("TEST", task->recordID, task->record);
                        const int done = ++loaded;
                        if (done % kProgressInterval == 0) {
                            std::cout << "Loaded " << done << " records\n";
                        }
                    } catch (const std::exception& e) {
                        // std::exception, not only SzException: an exception
                        // escaping a thread function calls std::terminate.
                        ++errors;
                        std::cerr << "Worker " << id << ": " << task->recordID
                                  << ": " << e.what() << "\n";
                    }
                }
            });
        }

        for (int i = 1; i <= kTotalRecords; ++i) {
            queue.Push(MakeTask(i));
        }
        queue.Close();  // no more work: workers exit once the queue drains
        for (auto& worker : workers) {
            worker.join();  // joinGuard skips threads already joined
        }

        const std::chrono::duration<double> elapsed =
            std::chrono::steady_clock::now() - start;
        std::cout << "Records loaded: " << loaded << "\n"
                  << "Errors: " << errors << "\n"
                  << "Time: " << elapsed.count() << " s ("
                  << loaded / elapsed.count() << " records/s)\n";
        if (errors > 0) {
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
