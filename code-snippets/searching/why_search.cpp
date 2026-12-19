// why_search.cpp -- explain why each search result matched, with
// SzEngine::WhySearch.
//
// Shows: SearchByAttributes to find candidate entities, then
// WhySearch(attributes, entityID) for each one, reading WHY_RESULTS[] ->
// MATCH_INFO (WHY_KEY, WHY_ERRULE_CODE, MATCH_LEVEL_CODE and the
// FEATURE_SCORES per feature type), and GetEntity with
// SzEntityIncludeRecordData to list the records behind the entity.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk and nlohmann/json.
// Run:   ./code-snippets/searching/why_search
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

constexpr const char* kSearchAttributes =
    R"({"NAME_FIRST":"John","NAME_LAST":"Smith","PHONE_NUMBER":"555-1234"})";

void LoadTestData(senzing::sdk::SzEngine& engine) {
    engine.AddRecord(
        "TEST", "WHY_1",
        R"({"NAME_FIRST":"John","NAME_LAST":"Smith","PHONE_NUMBER":"555-1234","ADDR_FULL":"12 Elm St, Springfield IL 62701"})");
    engine.AddRecord(
        "TEST", "WHY_2",
        R"({"NAME_FIRST":"Jon","NAME_LAST":"Smith","PHONE_NUMBER":"555-1234","EMAIL_ADDRESS":"jsmith@example.com"})");
    engine.AddRecord(
        "TEST", "WHY_3",
        R"({"NAME_FIRST":"Jane","NAME_LAST":"Smith","PHONE_NUMBER":"555-1234"})");
}

/// Prints MATCH_INFO from one WHY_RESULTS entry.
void PrintMatchInfo(const nlohmann::json& matchInfo) {
    std::cout << "  Why key:     " << matchInfo.value("WHY_KEY", "") << "\n"
              << "  Rule:        " << matchInfo.value("WHY_ERRULE_CODE", "")
              << "\n"
              << "  Match level: " << matchInfo.value("MATCH_LEVEL_CODE", "")
              << "\n";
    const auto scores = matchInfo.find("FEATURE_SCORES");
    if (scores == matchInfo.end()) {
        return;
    }
    for (const auto& [featureType, comparisons] : scores->items()) {
        for (const auto& score : comparisons) {
            std::cout << "    " << featureType << ": "
                      << score.value("INBOUND_FEAT_DESC", "") << " vs "
                      << score.value("CANDIDATE_FEAT_DESC", "") << " -> "
                      << score.value("SCORE_BUCKET", "") << " ("
                      << score.value("SCORE", 0) << ")\n";
        }
    }
}

/// Lists the records in the entity (GetEntity with record data).
void PrintEntityRecords(senzing::sdk::SzEngine& engine, int64_t entityID) {
    const auto entity = nlohmann::json::parse(
        engine.GetEntity(entityID, senzing::sdk::SzEntityIncludeRecordData));
    for (const auto& record : entity.at("RESOLVED_ENTITY").at("RECORDS")) {
        std::cout << "  Record " << record.value("DATA_SOURCE", "") << ":"
                  << record.value("RECORD_ID", "") << "\n";
    }
}

}  // namespace

int main() {
    try {
        const auto env = CreateEnvironment("why_search");
        senzing::sdk::SzEngine& engine = env->GetEngine();
        LoadTestData(engine);

        std::cout << "Search criteria: " << kSearchAttributes << "\n";
        const auto search =
            nlohmann::json::parse(engine.SearchByAttributes(kSearchAttributes));
        const auto& matches = search.at("RESOLVED_ENTITIES");
        std::cout << "Found " << matches.size() << " entities\n";

        for (const auto& match : matches) {
            const auto entityID = match.at("ENTITY")
                                      .at("RESOLVED_ENTITY")
                                      .at("ENTITY_ID")
                                      .get<int64_t>();
            std::cout << "\n--- Why entity " << entityID << " matched ---\n";

            // WhySearch(attributes, entityID, searchProfile, flags)
            const auto why = nlohmann::json::parse(
                engine.WhySearch(kSearchAttributes, entityID));
            for (const auto& result : why.at("WHY_RESULTS")) {
                PrintMatchInfo(result.at("MATCH_INFO"));
            }
            PrintEntityRecords(engine, entityID);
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
