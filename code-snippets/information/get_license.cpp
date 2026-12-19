// get_license.cpp -- read the Senzing license with SzProduct::GetLicense.
//
// Shows: SzProduct::GetLicense (raw JSON, then selected fields such as the
// license type, expiration and record limit) and SzProduct::GetVersion for
// context.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk and nlohmann/json.
// Run:   ./code-snippets/information/get_license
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

/// Formats 1234567 as "1,234,567".
std::string WithThousands(int64_t value) {
    std::string digits = std::to_string(value);
    for (auto pos = static_cast<int64_t>(digits.size()) - 3; pos > 0;
         pos -= 3) {
        digits.insert(static_cast<std::string::size_type>(pos), ",");
    }
    return digits;
}

void PrintLicense(const std::string& licenseJson) {
    const auto license = nlohmann::json::parse(licenseJson);
    for (const char* key : {"customer", "contract", "licenseType",
                            "licenseLevel", "issueDate", "expireDate"}) {
        std::cout << "  " << key << ": " << license.value(key, "") << "\n";
    }
    if (license.contains("recordLimit") &&
        license["recordLimit"].is_number_integer()) {
        const auto limit = license["recordLimit"].get<int64_t>();
        std::cout << "  recordLimit: "
                  << (limit > 0 ? WithThousands(limit) : "unlimited") << "\n";
    }
    if (license.contains("advSearch") &&
        license["advSearch"].is_number_integer()) {
        std::cout << "  advSearch: " << license["advSearch"].get<int64_t>()
                  << "\n";
    }
}

void PrintVersion(const std::string& versionJson) {
    const auto version = nlohmann::json::parse(versionJson);
    for (const char* key :
         {"PRODUCT_NAME", "VERSION", "BUILD_VERSION", "BUILD_DATE"}) {
        std::cout << "  " << key << ": " << version.value(key, "") << "\n";
    }
    const auto compatibility = version.find("COMPATIBILITY_VERSION");
    if (compatibility != version.end() && compatibility->is_object()) {
        std::cout << "  CONFIG_VERSION: "
                  << compatibility->value("CONFIG_VERSION", "") << "\n";
    }
}

}  // namespace

int main() {
    try {
        const auto env = CreateEnvironment("get_license");
        senzing::sdk::SzProduct& product = env->GetProduct();

        std::cout << "1. Raw license information:\n";
        const std::string licenseJson = product.GetLicense();
        std::cout << licenseJson << "\n";

        std::cout << "\n2. License details:\n";
        PrintLicense(licenseJson);

        std::cout << "\n3. Version information:\n";
        PrintVersion(product.GetVersion());
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
