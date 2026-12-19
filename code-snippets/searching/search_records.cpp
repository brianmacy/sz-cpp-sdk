// search_records.cpp -- search for entities with SzEngine::SearchByAttributes.
//
// Shows: loading two records, then SearchByAttributes with a JSON search
// document, and reading the result: RESOLVED_ENTITIES[], each with
// ENTITY.RESOLVED_ENTITY.ENTITY_ID and MATCH_INFO.MATCH_KEY.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk and nlohmann/json.
// Run:   ./code-snippets/searching/search_records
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

}  // namespace

int main() {
    try {
        const auto env = CreateEnvironment("search_records");
        senzing::sdk::SzEngine& engine = env->GetEngine();

        engine.AddRecord(
            "TEST", "SEARCH_1",
            R"({"NAME_FIRST":"John","NAME_LAST":"Smith","PHONE_NUMBER":"555-1234"})");
        engine.AddRecord(
            "TEST", "SEARCH_2",
            R"({"NAME_FIRST":"John","NAME_LAST":"Smith","EMAIL_ADDRESS":"john.smith@company.com"})");
        std::cout << "Added two test records\n";

        // SearchByAttributes(attributes, flags); an overload also takes a
        // search profile.
        const std::string results = engine.SearchByAttributes(
            R"({"NAME_FIRST":"John","NAME_LAST":"Smith"})",
            senzing::sdk::SzSearchByAttributesDefaultFlags);

        const auto json = nlohmann::json::parse(results);
        const auto& entities = json.at("RESOLVED_ENTITIES");
        std::cout << "Found " << entities.size() << " matching entities\n";
        for (const auto& match : entities) {
            std::cout << "  Entity "
                      << match.at("ENTITY")
                             .at("RESOLVED_ENTITY")
                             .at("ENTITY_ID")
                             .get<int64_t>()
                      << " (match key "
                      << match.at("MATCH_INFO").value("MATCH_KEY", "") << ")\n";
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
