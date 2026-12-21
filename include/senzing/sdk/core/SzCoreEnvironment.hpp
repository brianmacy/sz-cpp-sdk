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

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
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
        Builder& VerboseLogging(bool verboseLogging);
        /// Pins an explicit configuration ID for native initialization (mirrors
        /// C# AbstractBuilder.ConfigID). When set, engine/diagnostic init goes
        /// through the *_initWithConfigID native path instead of the plain init.
        Builder& ConfigID(int64_t configID);
        std::unique_ptr<SzCoreEnvironment> Build();

    private:
        std::string instanceName_{kDefaultInstanceName};
        std::string settings_{kDefaultSettings};
        bool verboseLogging_{false};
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
    [[nodiscard]] bool IsVerboseLogging() const noexcept;

    /// The explicit configuration ID this environment is pinned to, or
    /// std::nullopt to use the repository's default configuration. Mirrors C#
    /// SzCoreEnvironment.GetConfigID(). Consulted by the engine/diagnostic
    /// constructors to choose between the plain init and the initWithConfigID
    /// native path. Caller must hold monitor_ (the owned subsystems are only
    /// constructed from within a Get* that already holds it).
    [[nodiscard]] std::optional<int64_t> GetConfigID() const noexcept;

    /// Locks the environment mutex and throws SzEnvironmentDestroyedException
    /// if this environment has been destroyed. Mirrors C# SzCoreEnvironment's
    /// EnsureActive liveness check. It is a point-in-time probe only: subsystem
    /// methods use AcquireActive() instead, which also keeps the environment
    /// alive across the native call (the C# Execute/executing-count role).
    void EnsureActive();

    /// Shared lifecycle lock returned by AcquireActive(). While a caller holds
    /// one, Destroy() cannot tear down the native modules.
    using ActiveLock = std::shared_lock<std::shared_mutex>;

    /// Takes the lifecycle lock in SHARED mode and throws
    /// SzEnvironmentDestroyedException if this environment has been destroyed.
    /// Every subsystem method holds the returned lock across its native call,
    /// so Destroy() (which takes the lock EXCLUSIVELY) waits for in-flight
    /// native calls to finish, and calls that start after Destroy() fail
    /// cleanly instead of entering a torn-down native module. The lock is not
    /// recursive: a thread holding it must not call another subsystem method
    /// or Destroy() (for example from an SzLogging callback).
    [[nodiscard]] ActiveLock AcquireActive();

private:
    SzCoreEnvironment(std::string instanceName, std::string settings,
                      bool verboseLogging, std::optional<int64_t> configID);

    /// Throws SzEnvironmentDestroyedException if this environment has been
    /// destroyed. Caller must hold monitor_ or lifecycle_ (either mode).
    void EnsureActiveLocked() const;

    /// Lazily creates and caches the engine. Caller must hold monitor_ and have
    /// called EnsureActive(). Mirrors C# GetEngine's lazy init: the SzCoreEngine
    /// is the sole owner of the native `Sz_*` engine init.
    SzCoreEngine& EnsureEngine();

    std::string instanceName_;
    std::string settings_;
    bool verboseLogging_;
    std::optional<int64_t> configID_;

    mutable std::mutex monitor_;
    /// Lifecycle lock: shared across each subsystem native call
    /// (AcquireActive), exclusive in Destroy(). Lock order: lifecycle_ before
    /// monitor_.
    mutable std::shared_mutex lifecycle_;
    /// Written only while holding BOTH lifecycle_ (exclusive) and monitor_, so
    /// it may be read under either one.
    bool destroyed_{false};
    /// Set by Destroy() BEFORE it waits for the exclusive lifecycle_ lock.
    /// AcquireActive() refuses new calls once it is set, so a steady stream of
    /// shared (reader) locks cannot starve Destroy(): std::shared_mutex makes
    /// no fairness promise, and glibc's default rwlock prefers readers.
    std::atomic<bool> destroying_{false};

    // Per-process singleton enforcement (mirrors C# active-instance pattern).
    static std::mutex s_classMutex_;
    static SzCoreEnvironment* s_activeInstance_;

    std::unique_ptr<SzCoreProduct> coreProduct_;
    std::unique_ptr<SzCoreConfigManager> coreConfigManager_;
    std::unique_ptr<SzCoreDiagnostic> coreDiagnostic_;
    std::unique_ptr<SzCoreEngine> coreEngine_;
};

}  // namespace senzing::sdk::core

#endif  // SENZING_SDK_CORE_SZCOREENVIRONMENT_HPP
