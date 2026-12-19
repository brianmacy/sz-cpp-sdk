// register_data_sources.cpp -- add data sources to the default configuration.
//
// Shows: SzConfigManager::CreateConfig, SzConfig::RegisterDataSource,
// SzConfig::Export, RegisterConfig + ReplaceDefaultConfigID, then Reinitialize
// so the running engine can load records for the new data sources. ("TEST" is
// in the default configuration already; register your own sources like this.)
// ReplaceDefaultConfigID only succeeds if the default is still the one the
// change was built from, so two processes adding data sources at once cannot
// silently discard each other's: the loser re-reads the default and retries.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk.
// Run:   ./code-snippets/configuration/register_data_sources
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

#include "senzing/sdk/SzConfig.hpp"
#include "senzing/sdk/SzConfigManager.hpp"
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

constexpr int kMaxAttempts = 5;

}  // namespace

int main() {
    try {
        const auto env = CreateEnvironment("register_data_sources");
        senzing::sdk::SzConfigManager& configManager = env->GetConfigManager();

        int64_t configID = 0;
        std::string registry;
        for (int attempt = 1;; ++attempt) {
            // Start from the current default configuration so nothing in it
            // is lost (CreateConfig() with no argument starts from the
            // template).
            const int64_t currentDefault = configManager.GetDefaultConfigID();
            const auto config = configManager.CreateConfig(currentDefault);
            for (const char* dataSource :
                 {"CUSTOMERS", "EMPLOYEES", "PARTNERS"}) {
                config->RegisterDataSource(dataSource);
            }

            // Register the modified configuration, then make it the default
            // ONLY if the default is still the one it was built from.
            configID = configManager.RegisterConfig(config->Export(),
                                                    "Added data sources");
            try {
                configManager.ReplaceDefaultConfigID(currentDefault, configID);
                registry = config->GetDataSourceRegistry();
                break;
            } catch (const senzing::sdk::SzReplaceConflictException&) {
                if (attempt >= kMaxAttempts) {
                    throw;
                }
                std::cout << "The default configuration changed meanwhile;"
                             " rebuilding from the new one\n";
            }
        }
        std::cout << "Registered configuration " << configID
                  << " and set it as the default\n";

        // Adopt it in this running environment.
        env->Reinitialize(configID);
        std::cout << "Data sources now registered: " << registry << "\n";
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
