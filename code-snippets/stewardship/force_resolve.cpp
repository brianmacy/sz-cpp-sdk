// force_resolve.cpp -- force two records into the same entity with a
// TRUSTED_ID.
//
// Shows: data stewardship by record update. Records 1 and 3 do not resolve on
// their own; giving both the same TRUSTED_ID_NUMBER with TRUSTED_ID_TYPE
// "FORCE_RESOLVE" and re-adding them (AddRecord replaces a record with the
// same data source and record ID) forces them together. GetRecord returns the
// stored record (its JSON_DATA is the original record definition) and
// GetEntity(dataSourceCode, recordID, SzEntityBriefDefaultFlags) shows which
// entity a record belongs to. Mirrors the official Senzing C# snippet
// stewardship/ForceResolve.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk and nlohmann/json.
// Run:   ./code-snippets/stewardship/force_resolve
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <array>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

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

constexpr const char* kDataSource = "TEST";

const std::array<std::pair<const char*, const char*>, 3> kRecords{{
    {"1",
     R"({"DATA_SOURCE":"TEST","RECORD_ID":"1","PRIMARY_NAME_FULL":"Patrick Smith","AKA_NAME_FULL":"Paddy Smith","ADDR_FULL":"787 Rotary Dr, Rotorville, RI, 78720","PHONE_NUMBER":"787-767-2688","DATE_OF_BIRTH":"1/12/1990"})"},
    {"2",
     R"({"DATA_SOURCE":"TEST","RECORD_ID":"2","PRIMARY_NAME_FULL":"Patricia Smith","ADDR_FULL":"787 Rotary Dr, Rotorville, RI, 78720","PHONE_NUMBER":"787-767-2688","DATE_OF_BIRTH":"5/4/1994"})"},
    {"3",
     R"({"DATA_SOURCE":"TEST","RECORD_ID":"3","PRIMARY_NAME_FULL":"Pat Smith","ADDR_FULL":"787 Rotary Dr, Rotorville, RI, 78720","PHONE_NUMBER":"787-767-2688"})"},
}};

int64_t EntityOf(senzing::sdk::SzEngine& engine, const std::string& recordID) {
    const auto entity = nlohmann::json::parse(engine.GetEntity(
        kDataSource, recordID, senzing::sdk::SzEntityBriefDefaultFlags));
    return entity.at("RESOLVED_ENTITY").at("ENTITY_ID").get<int64_t>();
}

void PrintEntities(senzing::sdk::SzEngine& engine, const char* when) {
    for (const auto& [recordID, record] : kRecords) {
        std::cout << "Record " << kDataSource << ":" << recordID << " " << when
                  << " resolves to entity " << EntityOf(engine, recordID)
                  << "\n";
    }
    std::cout << "\n";
}

/// Re-adds a record with a TRUSTED_ID added to its stored definition.
void AddTrustedID(senzing::sdk::SzEngine& engine, const std::string& recordID,
                  const std::string& trustedID, const std::string& type) {
    auto record = nlohmann::json::parse(engine.GetRecord(
        kDataSource, recordID, senzing::sdk::SzRecordDefaultFlags));
    auto definition = record.at("JSON_DATA");
    definition["TRUSTED_ID_NUMBER"] = trustedID;
    definition["TRUSTED_ID_TYPE"] = type;
    engine.AddRecord(kDataSource, recordID, definition.dump());
}

}  // namespace

int main() {
    try {
        const auto env = CreateEnvironment("force_resolve");
        senzing::sdk::SzEngine& engine = env->GetEngine();

        for (const auto& [recordID, record] : kRecords) {
            engine.AddRecord(kDataSource, recordID, record,
                             senzing::sdk::SzNoFlags);
            std::cout << "Record " << recordID << " added\n";
        }
        std::cout << "\n";
        PrintEntities(engine, "originally");

        std::cout << "Updating records 1 and 3 with a TRUSTED_ID to force "
                     "resolve...\n\n";
        AddTrustedID(engine, "1", "TEST_R1-TEST_R3", "FORCE_RESOLVE");
        AddTrustedID(engine, "3", "TEST_R1-TEST_R3", "FORCE_RESOLVE");

        PrintEntities(engine, "now");
        if (EntityOf(engine, "1") != EntityOf(engine, "3")) {
            std::cerr << "Records 1 and 3 did not resolve together\n";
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
