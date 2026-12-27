// SzCoreEnvironment.hpp -- native-backed SzEnvironment implementation +
// builder.
//
// Ports core/SzCoreEnvironment.cs. Owns one lazily-created, cached instance of
// each subsystem, guarded by a mutex. Get* accessors call EnsureActive() (which
// throws SzEnvironmentDestroyedException after Destroy()) and return a
// non-owning reference to the env-owned subsystem.
//
// All accessors are implemented: GetProduct, GetEngine, GetConfigManager,
// GetDiagnostic, plus Destroy, IsDestroyed, GetActiveConfigID, and
// Reinitialize. Logging is not part of the environment: it is the static
// SzLogging interface (SzLogging.hpp), and the environment uses whatever
// logging is configured.
#ifndef SENZING_SDK_CORE_SZCOREENVIRONMENT_HPP
#define SENZING_SDK_CORE_SZCOREENVIRONMENT_HPP

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "senzing/sdk/SzEnvironment.hpp"

namespace senzing::sdk::core {

class SzCoreProduct;
class SzCoreConfigManager;
class SzCoreDiagnostic;
class SzCoreEngine;

/// Core implementation of SzEnvironment backed by the native libSz modules.
class SzCoreEnvironment final : public SzEnvironment {
public:
    /// Default native instance name when none is supplied (mirrors C#).
    static constexpr const char* kDefaultInstanceName = "Senzing Instance";
    /// Default settings when none are supplied (mirrors C#).
    static constexpr const char* kDefaultSettings = "{ }";

    /// Fluent builder for constructing an SzCoreEnvironment.
    class Builder {
    public:
        Builder& InstanceName(const std::string& instanceName);
        Builder& Settings(const std::string& settings);
        /// Pins an explicit configuration ID for native initialization (mirrors
        /// C# AbstractBuilder.ConfigID). When set, engine/diagnostic init goes
        /// through the *_initWithConfigID native path instead of the plain init.
        Builder& ConfigID(int64_t configID);
        std::unique_ptr<SzCoreEnvironment> Build();

    private:
        std::string instanceName_{kDefaultInstanceName};
        std::string settings_{kDefaultSettings};
        std::optional<int64_t> configID_;
    };

    /// Creates a new builder.
    static Builder NewBuilder();

    /// The single active environment instance for this process, or nullptr if
    /// none is active. Mirrors C# SzCoreEnvironment.GetActiveInstance(). The
    /// environment is a per-process singleton: constructing a second instance
    /// while one is active throws std::logic_error; Destroy() clears it.
    static SzCoreEnvironment* GetActiveInstance();

    ~SzCoreEnvironment() override;

    SzCoreEnvironment(const SzCoreEnvironment&) = delete;
    SzCoreEnvironment& operator=(const SzCoreEnvironment&) = delete;

    // ---- SzEnvironment ----
    SzProduct& GetProduct() override;
    SzEngine& GetEngine() override;
    SzConfigManager& GetConfigManager() override;
    SzDiagnostic& GetDiagnostic() override;
    int64_t GetActiveConfigID() override;
    void Reinitialize(int64_t configID) override;
    void Destroy() override;
    bool IsDestroyed() override;

    // ---- Internal accessors used by owned subsystems ----
    [[nodiscard]] const std::string& GetInstanceName() const noexcept;
    [[nodiscard]] const std::string& GetSettings() const noexcept;

    /// The explicit configuration ID this environment is pinned to, or
    /// std::nullopt to use the repository's default configuration. Mirrors C#
    /// SzCoreEnvironment.GetConfigID(). Consulted by the engine/diagnostic
    /// constructors to choose between the plain init and the initWithConfigID
    /// native path. Caller must hold monitor_ (the owned subsystems are only
    /// constructed from within a Get* that already holds it).
    [[nodiscard]] std::optional<int64_t> GetConfigID() const noexcept;

    /// Locks the environment mutex and throws SzEnvironmentDestroyedException if
    /// this environment has been destroyed. Mirrors C# SzCoreEnvironment's
    /// Execute/EnsureActive liveness guard and is called at the top of every
    /// public subsystem method (SzCoreEngine/Product/ConfigManager/Diagnostic/
    /// Config) before touching native state, so calls made after Destroy() fail
    /// cleanly instead of using a torn-down native module.
    void EnsureActive();

    /// The handle of this environment's ONE session (v5 session-handle C API).
    /// Build initializes the native environment (SzEnvironment_init, on the
    /// runtime groups of the settings) and opens the session
    /// (SzSession_open / SzSession_openWithConfigID, on the session groups),
    /// so a misconfiguration fails Build (ruling R93). Throws
    /// SzEnvironmentDestroyedException after Destroy.
    std::uint64_t SessionHandle();

    /// Throws SzEnvironmentDestroyedException after Destroy: the process-level
    /// config and product calls need only the environment Build initialized.
    void EnsureEnvironment();

    /// Expires when this object is destroyed: lets an object that the caller
    /// owns (SzCoreConfig) check that its environment still exists.
    [[nodiscard]] std::weak_ptr<const void> Lifetime() const noexcept {
        return lifetime_;
    }

private:
    SzCoreEnvironment(std::string instanceName, std::string settings,
                      std::optional<int64_t> configID);

    /// Throws SzEnvironmentDestroyedException if this environment has been
    /// destroyed, or its teardown is pending. Caller must hold monitor_.
    void EnsureActiveLocked() const;

    /// The first part of Destroy: tears down the subsystems and closes the
    /// session, and marks the teardown pending. Caller holds monitor_.
    void TearDownLocked();

    /// Frees the per-process singleton slot if this instance holds it.
    void ReleaseActiveInstance() noexcept;

    /// Lazily creates and caches the engine. Caller must hold monitor_ and have
    /// called EnsureActive(). Mirrors C# GetEngine's lazy init: the SzCoreEngine
    /// is the sole owner of the native `Sz_*` engine init.
    SzCoreEngine& EnsureEngine();

    /// Caller holds monitor_. See EnsureEnvironment / SessionHandle.
    void EnsureEnvironmentLocked();
    std::uint64_t EnsureSessionLocked();

    /// Caller holds monitor_. When the first engine or diagnostic is created,
    /// the session runs the pinned config ID, else the repository's default
    /// config as of now, as the v4 engine init picked it: a session opened
    /// earlier for config-manager calls may run an older default, or none.
    void AdoptConfigLocked();

    std::string instanceName_;
    std::string settings_;
    std::optional<int64_t> configID_;

    mutable std::mutex monitor_;
    bool destroyed_{false};
    /// True once Destroy tore down the subsystems and the session, until the
    /// native environment destroy succeeds: a failed one (SENZ9832) leaves
    /// the instance pending, refusing use, for Destroy to be called again.
    bool teardownPending_{false};

    /// The two tiers of settings_ (Szinternal_splitSettings), set with the
    /// environment.
    std::string runtimeSettings_;
    std::string sessionSettings_;
    /// True once this instance initialized the native environment.
    bool environmentInitialized_{false};
    /// The open session (0: none yet).
    std::uint64_t session_{0};

    // Per-process singleton enforcement (mirrors C# active-instance pattern).
    static std::mutex s_classMutex_;
    static SzCoreEnvironment* s_activeInstance_;

    std::unique_ptr<SzCoreProduct> coreProduct_;
    std::unique_ptr<SzCoreConfigManager> coreConfigManager_;
    std::unique_ptr<SzCoreDiagnostic> coreDiagnostic_;
    std::unique_ptr<SzCoreEngine> coreEngine_;

    /// Expires with this object (see Lifetime).
    std::shared_ptr<const void> lifetime_{std::make_shared<char>()};
};

}  // namespace senzing::sdk::core

#endif  // SENZING_SDK_CORE_SZCOREENVIRONMENT_HPP
