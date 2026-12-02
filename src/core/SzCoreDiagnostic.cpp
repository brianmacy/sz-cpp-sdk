// SzCoreDiagnostic.cpp -- native-backed SzDiagnostic implementation.
#include "senzing/sdk/core/SzCoreDiagnostic.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <optional>

#include "native_ffi.hpp"
#include "senzing/sdk/core/SzCoreEnvironment.hpp"
#include "sz_helpers.hpp"

namespace senzing::sdk::core {

namespace {

// The string value of `"repositoryId"` in a SzDiagnostic_getRepositoryInfo_V5
// document (an ID is a plain token: no escapes).
std::string RepositoryIdOf(const std::string& info) {
    const std::string key = "\"repositoryId\"";
    std::size_t at = info.find(key);
    if (at != std::string::npos) {
        at = info.find('"', info.find(':', at + key.size()));
    }
    const std::size_t end =
        at == std::string::npos ? std::string::npos : info.find('"', at + 1);
    if (end == std::string::npos) {
        throw SzException(
            "The repository info has no repositoryId; cannot purge: " + info);
    }
    return info.substr(at + 1, end - at - 1);
}

}  // namespace

SzCoreDiagnostic::SzCoreDiagnostic(SzCoreEnvironment& env) : env_(env) {
    // The environment opened the session (and adopted a config) before
    // constructing the diagnostic: v5 has no per-module diagnostic init.
}

std::string SzCoreDiagnostic::GetRepositoryInfo() {
    return TakeResult(SzDiagnostic_getRepositoryInfo_V5(env_.SessionHandle()));
}

std::string SzCoreDiagnostic::CheckRepositoryPerformance(int32_t secondsToRun) {
    return TakeResult(SzDiagnostic_checkRepositoryPerformance_V5(
        env_.SessionHandle(), secondsToRun));
}

void SzCoreDiagnostic::PurgeRepository() {
    // A v5 purge names the repository it means to purge: the session's own,
    // read from its repository info.
    const SzSessionHandle session = env_.SessionHandle();
    const std::string repositoryId =
        RepositoryIdOf(TakeResult(SzDiagnostic_getRepositoryInfo_V5(session)));
    CheckReturnCode(SzDiagnostic_purgeRepository_V5(session, repositoryId.c_str()));
}

std::string SzCoreDiagnostic::GetFeature(int64_t featureID) {
    return TakeResult(SzDiagnostic_getFeature_V5(env_.SessionHandle(), featureID));
}

void SzCoreDiagnostic::Destroy() {
    std::lock_guard<std::mutex> guard(monitor_);
    // The session (closed by the environment's Destroy) owns every native
    // resource: nothing to release here.
    destroyed_ = true;
}

bool SzCoreDiagnostic::IsDestroyed() {
    std::lock_guard<std::mutex> guard(monitor_);
    return destroyed_;
}

}  // namespace senzing::sdk::core
