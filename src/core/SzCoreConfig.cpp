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
// guarantees the handle is closed via SzConfig_close (NOT SzHelper_free)
// on scope exit -- mirroring the try/finally close in SzCoreConfig.cs.
class ConfigHandleGuard {
public:
    explicit ConfigHandleGuard(const std::string& configDefinition) {
        const SzHandleResult result = SzConfig_load(CString(configDefinition));
        CheckReturnCode(result.returnCode);
        handle_ = result.response;
    }

    ~ConfigHandleGuard() {
        // Close ignoring the return code in the destructor: a throw from a
        // destructor would terminate, and any close failure on an in-memory
        // handle is not actionable here. The handle close releases native
        // memory regardless of the reported code.
        if (SzConfig_close(handle_) != 0) {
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
    : env_(env),
      envLifetime_(env.Lifetime()),
      configDefinition_(std::move(configDefinition)) {}

// Detects an environment that is already gone. It does not hold the environment:
// the caller must not destroy it while a config call runs.
void SzCoreConfig::EnsureEnvironment() const {
    if (envLifetime_.expired()) {
        throw SzEnvironmentDestroyedException(
            "The Senzing environment has already been destroyed.");
    }
    env_.EnsureEnvironment();
}

std::string SzCoreConfig::Export() {
    EnsureEnvironment();
    // Mirrors C#: the export simply returns the backing config definition.
    return configDefinition_;
}

std::string SzCoreConfig::GetDataSourceRegistry() {
    EnsureEnvironment();
    ConfigHandleGuard guard(configDefinition_);
    return TakeResult(SzConfig_getDataSourceRegistry(guard.Get()));
}

// The v5 config calls take the data source code itself (no JSON wrapper).
// Mirrors C#: load the current definition into a transient handle, mutate,
// export the updated definition back into configDefinition_, close the handle.
std::string SzCoreConfig::RegisterDataSource(const std::string& dataSourceCode) {
    EnsureEnvironment();
    ConfigHandleGuard guard(configDefinition_);
    std::string result = TakeResult(
        SzConfig_registerDataSource(guard.Get(), CString(dataSourceCode)));
    configDefinition_ = TakeResult(SzConfig_export(guard.Get()));
    return result;
}

void SzCoreConfig::UnregisterDataSource(const std::string& dataSourceCode) {
    EnsureEnvironment();
    ConfigHandleGuard guard(configDefinition_);
    CheckReturnCode(
        SzConfig_unregisterDataSource(guard.Get(), CString(dataSourceCode)));
    configDefinition_ = TakeResult(SzConfig_export(guard.Get()));
}

}  // namespace senzing::sdk::core
