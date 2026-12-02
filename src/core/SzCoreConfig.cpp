// SzCoreConfig.cpp -- native-backed SzConfig implementation.
#include "senzing/sdk/core/SzCoreConfig.hpp"

#include <cstdint>
#include <utility>

#include "native_ffi.hpp"
#include "senzing/sdk/core/SzCoreConfigManager.hpp"
#include "senzing/sdk/core/SzCoreEnvironment.hpp"
#include "sz_helpers.hpp"

namespace senzing::sdk::core {

namespace {

// RAII guard that loads `configDefinition` into a native config handle and
// guarantees the handle is closed via SzConfig_close_V5 (NOT SzHelper_free)
// on scope exit -- mirroring the try/finally close in SzCoreConfig.cs.
class ConfigHandleGuard {
public:
    explicit ConfigHandleGuard(const std::string& configDefinition) {
        const SzHandleResult result = SzConfig_load_V5(configDefinition.c_str());
        CheckReturnCode(result.returnCode);
        handle_ = result.response;
    }

    ~ConfigHandleGuard() {
        // Close ignoring the return code in the destructor: a throw from a
        // destructor would terminate, and any close failure on an in-memory
        // handle is not actionable here. The handle close releases native
        // memory regardless of the reported code.
        if (SzConfig_close_V5(handle_) != 0) {
            SzEnvironment_clearLastException();
        }
    }

    ConfigHandleGuard(const ConfigHandleGuard&) = delete;
    ConfigHandleGuard& operator=(const ConfigHandleGuard&) = delete;

    [[nodiscard]] SzConfigHandle Get() const noexcept { return handle_; }

private:
    SzConfigHandle handle_{0};
};

}  // namespace

SzCoreConfig::SzCoreConfig(SzCoreEnvironment& env, std::string configDefinition)
    : env_(env), configDefinition_(std::move(configDefinition)) {}

std::string SzCoreConfig::Export() {
    env_.EnsureEnvironment();
    // Mirrors C#: the export simply returns the backing config definition.
    return configDefinition_;
}

std::string SzCoreConfig::GetDataSourceRegistry() {
    env_.EnsureEnvironment();
    ConfigHandleGuard guard(configDefinition_);
    return TakeResult(SzConfig_getDataSourceRegistry_V5(guard.Get()));
}

// The v5 config calls take the data source code itself (no JSON wrapper).
// Mirrors C#: load the current definition into a transient handle, mutate,
// export the updated definition back into configDefinition_, close the handle.
std::string SzCoreConfig::RegisterDataSource(const std::string& dataSourceCode) {
    env_.EnsureEnvironment();
    ConfigHandleGuard guard(configDefinition_);
    std::string result = TakeResult(
        SzConfig_registerDataSource_V5(guard.Get(), dataSourceCode.c_str()));
    configDefinition_ = TakeResult(SzConfig_export_V5(guard.Get()));
    return result;
}

void SzCoreConfig::UnregisterDataSource(const std::string& dataSourceCode) {
    env_.EnsureEnvironment();
    ConfigHandleGuard guard(configDefinition_);
    CheckReturnCode(
        SzConfig_unregisterDataSource_V5(guard.Get(), dataSourceCode.c_str()));
    configDefinition_ = TakeResult(SzConfig_export_V5(guard.Get()));
}

}  // namespace senzing::sdk::core
