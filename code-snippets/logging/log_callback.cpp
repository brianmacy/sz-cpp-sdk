// log_callback.cpp -- receive Senzing's log messages in your own callback
// with SzLogging (Senzing 4.5.0+).
//
// Shows: SzLogging is a static interface (no environment or logging object
// is needed); SzLogging::RegisterCallback with a minimum level and a format;
// the registration is RAII (destroying it unregisters the callback). Senzing
// 4.5.0 rule: register before the engine is initialized and unregister only
// after the environment is destroyed, so declare the registration before the
// environment.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk.
// Run:   ./code-snippets/logging/log_callback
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
#include "senzing/sdk/SzLogging.hpp"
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

}  // namespace

int main() {
    using senzing::sdk::SzLogCallbackOptions;
    using senzing::sdk::SzLogFormat;
    using senzing::sdk::SzLogging;
    using senzing::sdk::SzLogLevel;
    using senzing::sdk::SzLogRecord;

    try {
        // 1. Register a callback for INFO and above, one JSON object per
        //    message, before the engine is initialized. It runs on the thread
        //    that logs: keep it fast and never call the engine from it.
        const auto registration = SzLogging::RegisterCallback(
            SzLogCallbackOptions(SzLogLevel::Info)
                .WithFormat(SzLogFormat::Jsonl),
            [](const SzLogRecord& record) {
                std::cout << "[" << record.Level() << "] " << record << "\n";
            });

        // 2. Build the environment (declared after the registration, so it is
        //    destroyed first even if an exception propagates).
        const auto env = CreateEnvironment("log_callback");

        // 3. Use the engine: its initialization and work are logged to the
        //    callback.
        env->GetEngine().AddRecord("TEST", "1",
                                   R"({"NAME_FULL":"Robert Smith"})");

        // 4. Destroy the environment, then unregister the callback.
        env->Destroy();
        registration->Unregister();
        std::cout << "Log callback example complete\n";
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
