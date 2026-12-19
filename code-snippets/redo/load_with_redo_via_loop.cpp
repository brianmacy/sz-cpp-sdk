// load_with_redo_via_loop.cpp -- load records, then process the redo records
// the load produced.
//
// Shows: loading generates redo records -- deferred re-evaluations that keep
// entities correct as later records arrive. After the load, loop on
// GetRedoRecord (an empty string means none is left) and ProcessRedoRecord
// each one. Pass .jsonl files (one record per line, with DATA_SOURCE and
// RECORD_ID) to load them; with no argument the snippet loads its own small
// set of overlapping records. Failed records go to retry-<file>.jsonl beside
// each input file (the current directory for the built-in records).
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk and nlohmann/json.
// Run:   ./code-snippets/redo/load_with_redo_via_loop [file.jsonl ...]
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>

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

/// Used when no file is given: records that share names, addresses, phones
/// and identifiers, so loading them re-evaluates earlier entities.
constexpr const char* kSampleRecords =
    R"({"DATA_SOURCE":"TEST","RECORD_ID":"R1","NAME_FULL":"Robert Smith","DATE_OF_BIRTH":"1978-12-11","ADDR_FULL":"123 Main St, Las Vegas NV 89132","PHONE_NUMBER":"702-919-1300"}
{"DATA_SOURCE":"TEST","RECORD_ID":"R2","NAME_FULL":"Bob Smith","DATE_OF_BIRTH":"1978-12-11","ADDR_FULL":"123 Main Street, Las Vegas NV 89132","EMAIL_ADDRESS":"bsmith@work.com"}
{"DATA_SOURCE":"TEST","RECORD_ID":"R3","NAME_FULL":"Robert Smith Jr","DATE_OF_BIRTH":"2004-02-03","ADDR_FULL":"123 Main St, Las Vegas NV 89132","PHONE_NUMBER":"702-919-1300"}
{"DATA_SOURCE":"TEST","RECORD_ID":"R4","NAME_FULL":"B Smith","EMAIL_ADDRESS":"bsmith@work.com","PHONE_NUMBER":"702-919-1300"}
{"DATA_SOURCE":"TEST","RECORD_ID":"R5","NAME_FULL":"Robbie Smith","DRIVERS_LICENSE_NUMBER":"112233","DRIVERS_LICENSE_STATE":"NV","ADDR_FULL":"123 Main St, Las Vegas NV 89132"}
{"DATA_SOURCE":"TEST","RECORD_ID":"R6","NAME_FULL":"Robert Smith","DRIVERS_LICENSE_NUMBER":"112233","DRIVERS_LICENSE_STATE":"NV","DATE_OF_BIRTH":"1978-12-11"}
{"DATA_SOURCE":"TEST","RECORD_ID":"R7","NAME_FULL":"Jane Smith","ADDR_FULL":"123 Main St, Las Vegas NV 89132","PHONE_NUMBER":"702-919-1300"}
{"DATA_SOURCE":"TEST","RECORD_ID":"R8","NAME_FULL":"Janie Smith","EMAIL_ADDRESS":"jsmith@home.com","PHONE_NUMBER":"702-919-1300"}
)";

struct Counters {
    int loaded = 0;
    int errors = 0;
    int redone = 0;
};

/// The retry file for an input: retry-<stem>.jsonl BESIDE it, not in the
/// shared temp directory, so two inputs with the same name cannot overwrite
/// each other's.
std::filesystem::path RetryPathFor(const std::filesystem::path& input) {
    return input.parent_path() / ("retry-" + input.stem().string() + ".jsonl");
}

/// Loads one JSON-lines stream; failed lines go to `retryPath`.
void LoadStream(senzing::sdk::SzEngine& engine, std::istream& input,
                const std::filesystem::path& retryPath, Counters& counters) {
    std::ofstream retryFile;  // opened on the first failure
    std::string line;
    while (std::getline(input, line)) {
        if (line.find_first_not_of(" \t\r") == std::string::npos) {
            continue;
        }
        try {
            const auto record = nlohmann::json::parse(line);
            engine.AddRecord(record.at("DATA_SOURCE").get<std::string>(),
                             record.at("RECORD_ID").get<std::string>(), line);
            ++counters.loaded;
        } catch (const senzing::sdk::SzUnrecoverableException&) {
            throw;
        } catch (const std::exception& e) {
            ++counters.errors;
            std::cerr << retryPath.stem().string() << ": " << e.what() << "\n";
            if (!retryFile.is_open()) {
                retryFile.open(retryPath);
                std::cout << "Failed records go to " << retryPath.string()
                          << "\n";
            }
            retryFile << line << "\n";
        }
    }
}

/// Processes redo records until none is left.
void ProcessRedo(senzing::sdk::SzEngine& engine, Counters& counters) {
    std::cout << "Pending redo records: " << engine.CountRedoRecords() << "\n";
    for (std::string redo = engine.GetRedoRecord(); !redo.empty();
         redo = engine.GetRedoRecord()) {
        engine.ProcessRedoRecord(redo);
        if (++counters.redone % 10 == 0) {
            std::cout << "Processed " << counters.redone << " redo records\n";
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const auto env = CreateEnvironment("load_with_redo_via_loop");
        senzing::sdk::SzEngine& engine = env->GetEngine();
        Counters counters;

        // 1. Load.
        if (argc > 1) {
            for (int i = 1; i < argc; ++i) {
                std::ifstream file{argv[i]};
                if (!file) {
                    std::cerr << "Cannot open " << argv[i] << " (skipping)\n";
                    continue;
                }
                std::cout << "Loading " << argv[i] << "\n";
                LoadStream(engine, file, RetryPathFor(argv[i]), counters);
            }
        } else {
            std::istringstream sample{kSampleRecords};
            std::cout << "Loading the built-in sample records\n";
            LoadStream(engine, sample, "retry-sample_records.jsonl", counters);
        }

        // 2. Redo.
        ProcessRedo(engine, counters);

        std::cout << "Records loaded: " << counters.loaded << "\n"
                  << "Records with errors: " << counters.errors << "\n"
                  << "Redo records processed: " << counters.redone << "\n";
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
