// load_via_loop.cpp -- load a JSON-lines stream of records in a loop, with
// error handling and a retry file.
//
// Shows: reading one JSON record per line, taking DATA_SOURCE and RECORD_ID
// from the record, AddRecord for each, progress reporting, and writing every
// record that failed to a retry file (retry-<input>.jsonl beside the input
// file, or in the current directory for the generated records) so it can be
// reloaded later. Pass a .jsonl file to load it;
// with no argument the snippet loads 50 generated test records.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk and nlohmann/json.
// Run:   ./code-snippets/loading/load_via_loop [records.jsonl]
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <cstdio>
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

constexpr int kGeneratedRecords = 50;
constexpr int kProgressInterval = 10;

/// 50 generated JSON lines, standing in for a file when none is given.
std::string GenerateTestRecords() {
    std::ostringstream lines;
    for (int i = 1; i <= kGeneratedRecords; ++i) {
        char id[32];
        std::snprintf(id, sizeof id, "LOOP_TEST_%06d", i);
        char dob[16];
        std::snprintf(dob, sizeof dob, "198%d-%02d-%02d", i % 10, i % 12 + 1,
                      i % 28 + 1);
        nlohmann::json record{
            {"DATA_SOURCE", "TEST"},
            {"RECORD_ID", id},
            {"NAME_FIRST", "Person" + std::to_string(i)},
            {"NAME_LAST", "TestLoop"},
            {"EMAIL_ADDRESS", "person." + std::to_string(i) + "@testloop.com"},
            {"PHONE_NUMBER", "555-" + std::to_string(1000 + i)},
            {"ADDR_FULL",
             std::to_string(i) + " Loop Avenue, Test City, TC 20001"},
            {"DATE_OF_BIRTH", dob}};
        lines << record.dump() << "\n";
    }
    return lines.str();
}

/// Loads one JSON line; throws on bad JSON, missing keys or a Senzing error.
void LoadRecord(senzing::sdk::SzEngine& engine, const std::string& line) {
    const auto record = nlohmann::json::parse(line);
    engine.AddRecord(record.at("DATA_SOURCE").get<std::string>(),
                     record.at("RECORD_ID").get<std::string>(), line);
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const auto env = CreateEnvironment("load_via_loop");
        senzing::sdk::SzEngine& engine = env->GetEngine();

        std::filesystem::path retryPath = "retry-test_records.jsonl";
        std::ifstream file;
        std::istringstream generated;
        std::istream* input = &generated;
        if (argc > 1) {
            file.open(argv[1]);
            if (!file) {
                std::cerr << "Cannot open " << argv[1] << "\n";
                return EXIT_FAILURE;
            }
            input = &file;
            // Beside its input, not in the shared temp directory: two inputs
            // with the same name cannot overwrite each other's retry file.
            const std::filesystem::path inputPath{argv[1]};
            retryPath = inputPath.parent_path() /
                        ("retry-" + inputPath.stem().string() + ".jsonl");
        } else {
            generated.str(GenerateTestRecords());
        }

        std::ofstream retryFile;  // opened on the first failure
        int success = 0;
        int errors = 0;
        int lineNumber = 0;
        std::string line;
        while (std::getline(*input, line)) {
            ++lineNumber;
            if (line.find_first_not_of(" \t\r") == std::string::npos) {
                continue;  // skip blank lines
            }
            try {
                LoadRecord(engine, line);
                if (++success % kProgressInterval == 0) {
                    std::cout << "Loaded " << success << " records\n";
                }
            } catch (const senzing::sdk::SzUnrecoverableException&) {
                throw;  // the engine cannot continue: stop the load
            } catch (const std::exception& e) {
                // Bad JSON, a missing key, bad input or a retryable error:
                // record the line for a later retry and keep going.
                ++errors;
                std::cerr << "Line " << lineNumber << ": " << e.what() << "\n";
                if (!retryFile.is_open()) {
                    retryFile.open(retryPath);
                }
                retryFile << line << "\n";
            }
        }

        std::cout << "Records loaded: " << success << "\n"
                  << "Records with errors: " << errors << "\n";
        if (retryFile.is_open()) {
            std::cout << "Failed records written to " << retryPath.string()
                      << "\n";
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
