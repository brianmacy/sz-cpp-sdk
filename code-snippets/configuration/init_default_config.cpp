// init_default_config.cpp -- create a configuration and make it the default
// in one call with SzConfigManager::SetDefaultConfig.
//
// Shows: GetDefaultConfigID, CreateConfig + Export, SetDefaultConfig (which
// registers the definition and sets it as the default), then Reinitialize so
// the running environment adopts the new default. It only initializes a
// repository that has NO default configuration yet: replacing an existing
// default with the bare template would drop every data source registered in
// it.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk.
// Run:   ./code-snippets/configuration/init_default_config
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

/// Builds the environment (one per process). Unlike the other snippets, this
/// one does NOT register a default configuration during setup: registering
/// the first default is what this snippet demonstrates. The returned
/// environment calls Destroy() when it goes out of scope.
std::unique_ptr<senzing::sdk::core::SzCoreEnvironment> CreateEnvironment(
    const std::string& instanceName) {
    return senzing::sdk::core::SzCoreEnvironment::NewBuilder()
        .InstanceName(instanceName)
        .Settings(GetSettings())
        .VerboseLogging(false)
        .Build();
}

/// Prints a Senzing exception with its error code.
void PrintSzException(const senzing::sdk::SzException& e) {
    std::cerr << "Senzing error";
    if (e.ErrorCode()) {
        std::cerr << " " << *e.ErrorCode();
    }
    std::cerr << ": " << e.what() << "\n";
}

}  // namespace

int main() {
    try {
        const std::string instanceName = "init_default_config";
        const auto env = CreateEnvironment(instanceName);
        senzing::sdk::SzConfigManager& configManager = env->GetConfigManager();

        // 1. The current default configuration (0 means none is set).
        const int64_t currentDefault = configManager.GetDefaultConfigID();
        std::cout << "1. Current default configuration ID: " << currentDefault
                  << "\n";
        if (currentDefault != 0) {
            // Never overwrite an existing default with the bare template: it
            // would drop the data sources and settings registered in it.
            std::cout << "   The repository already has a default configuration;"
                         " leaving it unchanged.\n";
            return EXIT_SUCCESS;
        }

        // 2. Create a configuration from the template and export it as JSON.
        const auto config = configManager.CreateConfig();
        const std::string configDefinition = config->Export();
        std::cout << "2. Created a configuration (" << configDefinition.size()
                  << " bytes)\n";

        // 3. SetDefaultConfig registers the definition and makes it the
        //    default in one call, returning the new configuration ID.
        const int64_t newDefault = configManager.SetDefaultConfig(
            configDefinition,
            "Default configuration initialized by " + instanceName);
        std::cout << "3. New default configuration ID: " << newDefault << "\n";

        // 4. Verify it.
        std::cout << "4. Verified default configuration ID: "
                  << configManager.GetDefaultConfigID() << "\n";

        // 5. Adopt the new default in this running environment.
        env->Reinitialize(newDefault);
        std::cout << "5. Environment reinitialized; active configuration ID: "
                  << env->GetActiveConfigID() << "\n";
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
