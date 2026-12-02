// SzCoreEnvironment.cpp -- native-backed SzEnvironment implementation.
#include "senzing/sdk/core/SzCoreEnvironment.hpp"

#include <cstddef>
#include <cstdio>
#include <stdexcept>
#include <utility>

#include "native_ffi.hpp"
#include "senzing/sdk/SzException.hpp"
#include "senzing/sdk/core/SzCoreConfigManager.hpp"
#include "senzing/sdk/core/SzCoreDiagnostic.hpp"
#include "senzing/sdk/core/SzCoreEngine.hpp"
#include "senzing/sdk/core/SzCoreProduct.hpp"
#include "sz_helpers.hpp"

namespace senzing::sdk::core {

namespace {

// The SzSession_getActiveConfigID failure of a session that runs no config.
constexpr int64_t kErrSessionNoConfig = 9836;

// The JSON object value of the top-level member `key` of `doc`, the canonical
// document Szinternal_splitSettings returns ({"RUNTIME":{...},"SESSION":{...}},
// no whitespace), searched from `from`. "{}" when the member is absent.
std::string TierOf(const std::string& doc, const std::string& key,
                   std::size_t& from) {
    const std::string needle = "\"" + key + "\":{";
    const std::size_t at = doc.find(needle, from);
    if (at == std::string::npos) {
        // Szinternal_splitSettings always returns both tiers: a missing one is a
        // malformed document, never a reason to run on empty settings.
        throw std::logic_error("Szinternal_splitSettings returned no \"" + key + "\" tier");
    }
    const std::size_t start = at + needle.size() - 1;
    int depth = 0;
    bool inString = false;
    for (std::size_t i = start; i < doc.size(); ++i) {
        const char ch = doc[i];
        if (inString) {
            if (ch == '\\') {
                ++i;
            } else if (ch == '"') {
                inString = false;
            }
        } else if (ch == '"') {
            inString = true;
        } else if (ch == '{') {
            ++depth;
        } else if (ch == '}' && --depth == 0) {
            from = i + 1;
            return doc.substr(start, i - start + 1);
        }
    }
    throw std::logic_error("Szinternal_splitSettings returned a malformed document");
}

}  // namespace

// ---- Builder ----

SzCoreEnvironment::Builder& SzCoreEnvironment::Builder::InstanceName(
    const std::string& instanceName) {
    instanceName_ = instanceName;
    return *this;
}

SzCoreEnvironment::Builder& SzCoreEnvironment::Builder::Settings(
    const std::string& settings) {
    settings_ = settings;
    return *this;
}

SzCoreEnvironment::Builder& SzCoreEnvironment::Builder::VerboseLogging(
    bool verboseLogging) {
    verboseLogging_ = verboseLogging;
    return *this;
}

SzCoreEnvironment::Builder& SzCoreEnvironment::Builder::ConfigID(
    int64_t configID) {
    configID_ = configID;
    return *this;
}

std::unique_ptr<SzCoreEnvironment> SzCoreEnvironment::Builder::Build() {
    // Normalize instance name / settings (mirrors C# Builder): a null/whitespace
    // value falls back to the default; a non-blank value is trimmed of leading and
    // trailing whitespace.
    const auto normalize = [](const std::string& s, const char* fallback) {
        const auto first = s.find_first_not_of(" \t\n\r\f\v");
        if (first == std::string::npos) {
            return std::string{fallback};
        }
        const auto last = s.find_last_not_of(" \t\n\r\f\v");
        return s.substr(first, last - first + 1);
    };
    const std::string instanceName = normalize(instanceName_, kDefaultInstanceName);
    const std::string settings = normalize(settings_, kDefaultSettings);
    // Private constructor; use `new` since make_unique cannot access it.
    return std::unique_ptr<SzCoreEnvironment>(
        new SzCoreEnvironment(instanceName, settings, verboseLogging_, configID_));
}

SzCoreEnvironment::Builder SzCoreEnvironment::NewBuilder() { return Builder{}; }

// ---- Per-process singleton enforcement (mirrors C# active-instance) ----

std::mutex SzCoreEnvironment::s_classMutex_;
SzCoreEnvironment* SzCoreEnvironment::s_activeInstance_ = nullptr;

SzCoreEnvironment* SzCoreEnvironment::GetActiveInstance() {
    std::lock_guard<std::mutex> guard(s_classMutex_);
    return s_activeInstance_;
}

// ---- Construction / destruction ----

SzCoreEnvironment::SzCoreEnvironment(std::string instanceName,
                                     std::string settings, bool verboseLogging,
                                     std::optional<int64_t> configID)
    : instanceName_(std::move(instanceName)),
      settings_(std::move(settings)),
      verboseLogging_(verboseLogging),
      configID_(configID) {
    // Enforce the per-process singleton: a second active environment is a misuse
    // error (mirrors C#'s InvalidOperationException -> our std::logic_error).
    {
        std::lock_guard<std::mutex> guard(s_classMutex_);
        if (s_activeInstance_ != nullptr) {
            throw std::logic_error(
                "Only one active SzEnvironment is permitted per process; the "
                "existing instance must be destroyed first.");
        }
        s_activeInstance_ = this;
    }
    // Open the native environment and the session now (ruling R93), so a
    // misconfiguration fails Build rather than the first call. On a failure
    // nothing is left behind: the session and environment this constructor
    // opened are ended and the singleton slot is released.
    try {
        std::lock_guard<std::mutex> guard(monitor_);
        EnsureSessionLocked();
    } catch (...) {
        // The open failure is the one thrown. Nothing else holds the session or
        // the environment yet, so no call can be in flight to fail their end;
        // the environment destroy closes the session if its close fails.
        if (session_ != 0) {
            static_cast<void>(SzSession_close(session_));
            session_ = 0;
        }
        if (environmentInitialized_) {
            static_cast<void>(SzEnvironment_destroy());
            environmentInitialized_ = false;
        }
        SzEnvironment_clearLastException();
        ReleaseActiveInstance(); // no object is left to hold it
        throw;
    }
}

SzCoreEnvironment::~SzCoreEnvironment() {
    // A destructor cannot throw: a failed native teardown is reported on
    // stderr, and Destroy() must be called (and retried) to handle it.
    try {
        Destroy();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "SzCoreEnvironment: destroy failed: %s\n", e.what());
        ReleaseActiveInstance();
    }
}

void SzCoreEnvironment::ReleaseActiveInstance() noexcept {
    std::lock_guard<std::mutex> classGuard(s_classMutex_);
    if (s_activeInstance_ == this) {
        s_activeInstance_ = nullptr;
    }
}

// ---- Internal accessors ----

const std::string& SzCoreEnvironment::GetInstanceName() const noexcept {
    return instanceName_;
}

const std::string& SzCoreEnvironment::GetSettings() const noexcept {
    return settings_;
}

bool SzCoreEnvironment::IsVerboseLogging() const noexcept {
    return verboseLogging_;
}

std::optional<int64_t> SzCoreEnvironment::GetConfigID() const noexcept {
    return configID_;
}

void SzCoreEnvironment::EnsureActiveLocked() const {
    if (destroyed_ || teardownPending_) {
        throw SzEnvironmentDestroyedException(
            "The Senzing environment has already been destroyed.");
    }
}

void SzCoreEnvironment::EnsureActive() {
    std::lock_guard<std::mutex> guard(monitor_);
    EnsureActiveLocked();
}

SzCoreEngine& SzCoreEnvironment::EnsureEngine() {
    if (coreEngine_ == nullptr) {
        EnsureSessionLocked();
        AdoptConfigLocked();
        coreEngine_ = std::make_unique<SzCoreEngine>(*this);
    }
    return *coreEngine_;
}

void SzCoreEnvironment::EnsureEnvironmentLocked() {
    if (environmentInitialized_) {
        return;
    }
    // One settings document holds both tiers: split it by the engine's rules.
    const std::string tiers = TakeResult(Szinternal_splitSettings(settings_.c_str()));
    std::size_t from = 0;
    runtimeSettings_ = TierOf(tiers, "RUNTIME", from);
    sessionSettings_ = TierOf(tiers, "SESSION", from);
    CheckReturnCode(SzEnvironment_init(instanceName_.c_str(),
                                       runtimeSettings_.c_str(),
                                       verboseLogging_ ? 1 : 0));
    environmentInitialized_ = true;
}

std::uint64_t SzCoreEnvironment::EnsureSessionLocked() {
    EnsureEnvironmentLocked();
    if (session_ != 0) {
        return session_;
    }
    SzSessionHandle session = 0;
    const int64_t returnCode =
        configID_.has_value()
            ? SzSession_openWithConfigID(instanceName_.c_str(),
                                         sessionSettings_.c_str(), *configID_,
                                         &session)
            : SzSession_open(instanceName_.c_str(), sessionSettings_.c_str(),
                             &session);
    CheckReturnCode(returnCode);
    session_ = session;
    return session_;
}

// The first engine or diagnostic runs the config a v4 engine picked at its init: the pinned config ID, else the
// repository's default config as of now. The session may have been opened earlier for config-manager calls, so it
// can run an older default, or none on an empty repository (SENZ9836); then it is reinitialized onto the target. With
// no default config at all, the reinit fails the way a v4 engine init did.
void SzCoreEnvironment::AdoptConfigLocked() {
    if (coreEngine_ != nullptr || coreDiagnostic_ != nullptr) {
        return;
    }
    int64_t target = 0;
    if (configID_.has_value()) {
        target = *configID_;
    } else {
        const SzInt64Result defaultConfig = SzConfigManager_getDefaultConfigID(session_);
        CheckReturnCode(defaultConfig.returnCode);
        target = defaultConfig.response;
    }
    int64_t activeConfigID = 0;
    if (SzSession_getActiveConfigID(session_, &activeConfigID) == 0) {
        if (target == 0 || activeConfigID == target) {
            return;
        }
    } else {
        if (SzEnvironment_getLastExceptionCode() != kErrSessionNoConfig) {
            CheckReturnCode(-1);
        }
        SzEnvironment_clearLastException();
    }
    CheckReturnCode(SzSession_reinit(session_, target));
}

std::uint64_t SzCoreEnvironment::SessionHandle() {
    std::lock_guard<std::mutex> guard(monitor_);
    EnsureActiveLocked();
    return EnsureSessionLocked();
}

void SzCoreEnvironment::EnsureEnvironment() {
    std::lock_guard<std::mutex> guard(monitor_);
    EnsureActiveLocked();
    EnsureEnvironmentLocked();
}

// ---- SzEnvironment ----

SzProduct& SzCoreEnvironment::GetProduct() {
    std::lock_guard<std::mutex> guard(monitor_);
    EnsureActiveLocked();
    if (coreProduct_ == nullptr) {
        EnsureEnvironmentLocked();
        coreProduct_ = std::make_unique<SzCoreProduct>(*this);
    }
    return *coreProduct_;
}

SzEngine& SzCoreEnvironment::GetEngine() {
    std::lock_guard<std::mutex> guard(monitor_);
    EnsureActiveLocked();
    return EnsureEngine();
}

SzConfigManager& SzCoreEnvironment::GetConfigManager() {
    std::lock_guard<std::mutex> guard(monitor_);
    EnsureActiveLocked();
    if (coreConfigManager_ == nullptr) {
        EnsureEnvironmentLocked();
        coreConfigManager_ = std::make_unique<SzCoreConfigManager>(*this);
    }
    return *coreConfigManager_;
}

SzDiagnostic& SzCoreEnvironment::GetDiagnostic() {
    std::lock_guard<std::mutex> guard(monitor_);
    EnsureActiveLocked();
    if (coreDiagnostic_ == nullptr) {
        EnsureSessionLocked();
        AdoptConfigLocked();
        coreDiagnostic_ = std::make_unique<SzCoreDiagnostic>(*this);
    }
    return *coreDiagnostic_;
}

int64_t SzCoreEnvironment::GetActiveConfigID() {
    std::lock_guard<std::mutex> guard(monitor_);
    EnsureActiveLocked();
    // Ensure the engine is initialized (mirrors C#: GetActiveConfigID forces
    // GetEngine when the engine is not yet created), then query the session.
    EnsureEngine();
    int64_t configID = 0;
    CheckReturnCode(SzSession_getActiveConfigID(session_, &configID));
    return configID;
}

void SzCoreEnvironment::Reinitialize(int64_t configID) {
    std::lock_guard<std::mutex> guard(monitor_);
    EnsureActiveLocked();
    // Pin the config ID for any future native (re)initialization, mirroring C#
    // Reinitialize which sets `this.configID = configID` before branching. This
    // ensures a later lazily-created engine/diagnostic uses initWithConfigID.
    configID_ = configID;
    // The config ID is the session's: reinit the open session in place (calls
    // in flight finish on their config). Nothing open yet: open the session on
    // the pinned config (mirroring C#'s "force GetEngine").
    if (session_ != 0) {
        CheckReturnCode(SzSession_reinit(session_, configID));
    } else {
        EnsureEngine();
    }
}

void SzCoreEnvironment::Destroy() {
    std::lock_guard<std::mutex> guard(monitor_);
    if (destroyed_) {
        return;
    }
    if (!teardownPending_) {
        TearDownLocked();
    }
    // End the environment this instance initialized. A failure (SENZ9832: a
    // call was still in flight at the deadline) is thrown, and the instance
    // stays pending: not destroyed, refusing use, holding the singleton slot,
    // so that Destroy() can be called again to finish.
    if (environmentInitialized_) {
        CheckReturnCode(SzEnvironment_destroy());
        environmentInitialized_ = false;
    }
    destroyed_ = true;
    teardownPending_ = false;

    // Release the per-process singleton slot so a new environment may be built.
    ReleaseActiveInstance();
}

void SzCoreEnvironment::TearDownLocked() {
    teardownPending_ = true;
    // Tear down the native modules exactly once, but DO NOT reset the owning
    // unique_ptrs: a caller may still hold a reference returned by GetEngine /
    // GetProduct / GetConfigManager / GetDiagnostic. Destroying the C++ objects
    // here would dangle those references (use-after-free under ASan). Instead we
    // keep the C++ objects alive for the environment's lifetime and rely on
    // each subsystem's EnsureActive() guard (see EnsureActive) to throw
    // SzEnvironmentDestroyedException on any subsequent call -- mirroring C#,
    // where the subsystem objects outlive Destroy and Execute's state check
    // fast-fails. The native subsystem Destroy() calls are idempotent, and the
    // C++ objects are freed when the environment itself is destructed.
    if (coreDiagnostic_ != nullptr) {
        coreDiagnostic_->Destroy();
    }
    if (coreConfigManager_ != nullptr) {
        coreConfigManager_->Destroy();
    }
    if (coreProduct_ != nullptr) {
        coreProduct_->Destroy();
    }
    if (coreEngine_ != nullptr) {
        coreEngine_->Destroy();
    }
    // Close the session. A failed close (SENZ9833: a call outlived the close
    // timeout) is not final: the environment destroy closes any session still
    // open, and fails if it cannot.
    if (session_ != 0) {
        if (SzSession_close(session_) != 0) {
            SzEnvironment_clearLastException();
        }
        session_ = 0;
    }
}

bool SzCoreEnvironment::IsDestroyed() {
    std::lock_guard<std::mutex> guard(monitor_);
    return destroyed_;
}

}  // namespace senzing::sdk::core
