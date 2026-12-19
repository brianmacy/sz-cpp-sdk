// lifecycle_patterns.cpp -- create, use and destroy the environment: RAII and
// explicit Destroy().
//
// Shows: only one environment may be active per process at a time
// (SzCoreEnvironment::GetActiveInstance), so destroy one before building the
// next. Pattern 1 lets std::unique_ptr's destructor destroy the environment at
// scope exit (recommended: it also runs when an exception propagates).
// Pattern 2 calls Destroy() explicitly; a subsystem reference used after that
// throws SzEnvironmentDestroyedException.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk.
// Run:   ./code-snippets/initialization/lifecycle_patterns
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

#include "senzing/sdk/SzConfigManager.hpp"
#include "senzing/sdk/SzEngine.hpp"
#include "senzing/sdk/SzException.hpp"
#include "senzing/sdk/SzProduct.hpp"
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

/// Pattern 1: RAII. The environment is destroyed when `env` leaves scope.
void PatternRaii() {
    std::cout << "--- Pattern 1: RAII ---\n";
    {
        const auto env = CreateEnvironment("lifecycle_raii");
        const std::string version = env->GetProduct().GetVersion();
        std::cout << "  Senzing version: " << version.substr(0, 50) << "...\n";
        std::cout << "  Engine ready: " << &env->GetEngine() << "\n";
        std::cout << "  Leaving scope: the destructor calls Destroy()\n";
    }
    std::cout << "  Active environment after scope exit: "
              << senzing::sdk::core::SzCoreEnvironment::GetActiveInstance()
              << "\n\n";
}

/// Pattern 2: explicit Destroy().
void PatternExplicitDestroy() {
    std::cout << "--- Pattern 2: explicit Destroy() ---\n";
    const auto env = CreateEnvironment("lifecycle_manual");
    senzing::sdk::SzProduct& product = env->GetProduct();
    std::cout << "  Got product version (" << product.GetVersion().size()
              << " chars)\n";

    env->Destroy();  // idempotent: the destructor's call is then a no-op
    std::cout << "  Destroyed: " << env->IsDestroyed() << "\n";

    try {
        product.GetVersion();
        std::cout << "  Unexpected: the call succeeded\n";
    } catch (const senzing::sdk::SzEnvironmentDestroyedException& e) {
        std::cout << "  Using it now throws SzEnvironmentDestroyedException: "
                  << e.what() << "\n\n";
    }
}

}  // namespace

int main() {
    try {
        PatternRaii();
        PatternExplicitDestroy();
        std::cout << "All patterns completed.\n";
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
