// error_inspection.cpp -- inspect Senzing errors, including ones wrapped
// inside other exceptions.
//
// Shows: the SzException hierarchy (catch the most specific class first:
// SzNotFoundException and SzUnknownDataSourceException derive from
// SzBadInputException), SzException::ErrorCode(), and finding a Senzing error
// inside a std::nested_exception chain (std::throw_with_nested /
// std::rethrow_if_nested) -- the C++ counterpart of the Rust SzErrorInspect
// trait on Box<dyn Error> chains.
//
// Build: part of sz-cpp-sdk (cmake -DSZ_BUILD_SNIPPETS=ON, the default for a
//        standalone build); links SzCppSdk::sz_cpp_sdk.
// Run:   ./code-snippets/error_handling/error_inspection
//        Uses SENZING_ENGINE_CONFIGURATION_JSON when set, otherwise an
//        in-memory repository. The Senzing library directory must be on the
//        loader path (LD_LIBRARY_PATH on Linux, DYLD_LIBRARY_PATH on macOS).
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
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

/// True when `e`, or any exception nested inside it, is a T.
template <typename T>
bool IsInChain(const std::exception& e) {
    if (dynamic_cast<const T*>(&e) != nullptr) {
        return true;
    }
    try {
        std::rethrow_if_nested(e);
    } catch (const std::exception& inner) {
        return IsInChain<T>(inner);
    } catch (...) {
    }
    return false;
}

/// Prints the first SzException found in the chain of `e`.
void DescribeSzError(const std::exception& e) {
    using senzing::sdk::SzException;
    if (const auto* sz = dynamic_cast<const SzException*>(&e)) {
        std::cout << "   Message:      " << sz->what() << "\n";
        std::cout << "   Error code:   "
                  << (sz->ErrorCode() ? std::to_string(*sz->ErrorCode())
                                      : std::string{"(none)"})
                  << "\n";
        std::cout << "   BadInput:     "
                  << IsInChain<senzing::sdk::SzBadInputException>(e) << "\n";
        std::cout << "   Retryable:    "
                  << IsInChain<senzing::sdk::SzRetryableException>(e) << "\n";
        std::cout << "   Unrecoverable: "
                  << IsInChain<senzing::sdk::SzUnrecoverableException>(e)
                  << "\n";
        return;
    }
    try {
        std::rethrow_if_nested(e);
    } catch (const std::exception& inner) {
        DescribeSzError(inner);
        return;
    } catch (...) {
    }
    std::cout << "   Non-Senzing error: " << e.what() << "\n";
}

/// Mixes file I/O and a Senzing call. A failure is rethrown wrapped in a
/// std::runtime_error (std::throw_with_nested), the way application code
/// often adds context to a lower-level error.
void MixedOperations(senzing::sdk::SzEngine& engine) {
    try {
        std::ifstream file{"/nonexistent/path.json"};
        std::string record{std::istreambuf_iterator<char>{file}, {}};
        if (record.empty()) {
            record = R"({"NAME_FULL":"Test Person"})";  // file missing
        }
        // An unregistered data source makes Senzing throw.
        engine.AddRecord("NONEXISTENT_SOURCE", "1", record);
    } catch (...) {
        std::throw_with_nested(std::runtime_error("mixed operation failed"));
    }
}

}  // namespace

int main() {
    using senzing::sdk::SzBadInputException;
    using senzing::sdk::SzNotFoundException;
    using senzing::sdk::SzRetryableException;
    try {
        const auto env = CreateEnvironment("error_inspection");
        senzing::sdk::SzEngine& engine = env->GetEngine();

        // 1. Classify a wrapped error by walking its nested chain.
        std::cout << "1. Classifying a wrapped error\n";
        try {
            MixedOperations(engine);
            std::cout << "   All operations succeeded\n";
        } catch (const std::exception& e) {
            if (IsInChain<SzRetryableException>(e)) {
                std::cout << "   Retryable Senzing error: " << e.what() << "\n";
            } else if (IsInChain<SzBadInputException>(e)) {
                std::cout << "   Bad input (expected): " << e.what() << "\n";
            } else {
                std::cout << "   Other error: " << e.what() << "\n";
            }
        }

        // 2. Catch specific classes before their bases: SzNotFoundException
        //    derives from SzBadInputException.
        std::cout << "\n2. Catching by class\n";
        try {
            engine.GetRecord("TEST", "NONEXISTENT_RECORD");
        } catch (const SzNotFoundException&) {
            std::cout << "   NotFound (expected): the record does not exist\n";
        } catch (const SzBadInputException& e) {
            std::cout << "   BadInput: " << e.what() << "\n";
        }

        // 3. Detailed inspection of the Senzing error inside the chain.
        std::cout << "\n3. Inspecting the wrapped Senzing error\n";
        try {
            MixedOperations(engine);
        } catch (const std::exception& e) {
            DescribeSzError(e);
        }

        // 4. A non-Senzing error matches none of the Senzing classes.
        std::cout << "\n4. A non-Senzing error\n";
        const std::runtime_error ioError{"file missing"};
        std::cout << "   Retryable: "
                  << IsInChain<SzRetryableException>(ioError)
                  << ", BadInput: " << IsInChain<SzBadInputException>(ioError)
                  << ", Senzing: "
                  << IsInChain<senzing::sdk::SzException>(ioError) << "\n";
        std::cout << "\nDone.\n";
    } catch (const senzing::sdk::SzException& e) {
        PrintSzException(e);
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
