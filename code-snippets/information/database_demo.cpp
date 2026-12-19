// database_demo.cpp -- read repository information and check repository
// performance with SzDiagnostic.
//
// Shows: SzDiagnostic::GetRepositoryInfo, CheckRepositoryPerformance (a
// timed insert test against the repository), GetFeature, and the active and
// default configuration IDs. Calls that a repository type may not support
// are reported instead of failing the program.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk and nlohmann/json.
// Run:   ./code-snippets/information/database_demo
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>

#include "senzing/sdk/SzConfigManager.hpp"
#include "senzing/sdk/SzDiagnostic.hpp"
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

void ShowRepositoryInfo(senzing::sdk::SzDiagnostic& diagnostic) {
    std::cout << "\n--- Repository information ---\n";
    try {
        const auto info = nlohmann::json::parse(diagnostic.GetRepositoryInfo());
        std::cout << info.dump(2) << "\n";
    } catch (const senzing::sdk::SzException& e) {
        std::cout << "Repository information not available: " << e.what()
                  << "\n";
    }
}

void ShowPerformance(senzing::sdk::SzDiagnostic& diagnostic) {
    std::cout << "\n--- Repository performance (1 second) ---\n";
    const auto performance =
        nlohmann::json::parse(diagnostic.CheckRepositoryPerformance(1));
    std::cout << performance.dump(2) << "\n";
}

void ShowFeature(senzing::sdk::SzDiagnostic& diagnostic, int64_t featureID) {
    std::cout << "\n--- Feature " << featureID << " ---\n";
    try {
        const auto feature =
            nlohmann::json::parse(diagnostic.GetFeature(featureID));
        std::cout << feature.dump(2) << "\n";
    } catch (const senzing::sdk::SzException& e) {
        std::cout << "Feature information not available: " << e.what() << "\n";
    }
}

}  // namespace

int main() {
    try {
        const auto env = CreateEnvironment("database_demo");

        // Load one record so the repository has a feature to look up.
        env->GetEngine().AddRecord(
            "TEST", "1",
            R"({"NAME_FULL":"Robert Smith","PHONE_NUMBER":"702-919-1300"})");

        senzing::sdk::SzDiagnostic& diagnostic = env->GetDiagnostic();
        ShowRepositoryInfo(diagnostic);
        ShowPerformance(diagnostic);
        ShowFeature(diagnostic, 1);

        std::cout << "\n--- Configuration ---\n"
                  << "Active config ID:  " << env->GetActiveConfigID() << "\n"
                  << "Default config ID: "
                  << env->GetConfigManager().GetDefaultConfigID() << "\n";
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
