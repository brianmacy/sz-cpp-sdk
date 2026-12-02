// SzCoreConfigManager.cpp -- native-backed SzConfigManager implementation.
#include "senzing/sdk/core/SzCoreConfigManager.hpp"

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>

#include "native_ffi.hpp"
#include "senzing/sdk/core/SzCoreConfig.hpp"
#include "senzing/sdk/core/SzCoreEnvironment.hpp"
#include "sz_helpers.hpp"

namespace senzing::sdk::core {

namespace {

// Default data sources excluded from auto-generated config comments (mirrors
// C# SzCoreUtilities.DefaultSources).
const std::set<std::string> kDefaultSources{"TEST", "SEARCH"};

// Advances past whitespace from `fromIndex` (mirrors SzCoreUtilities.EatWhiteSpace).
std::size_t EatWhiteSpace(std::string_view text, std::size_t fromIndex) {
    std::size_t index = fromIndex;
    while (index < text.size() &&
           std::isspace(static_cast<unsigned char>(text[index]))) {
        ++index;
    }
    return index;
}

// Generates a human-readable "Data Sources: ..." comment from a config
// definition by extracting the non-default DSRC_CODE values under CFG_DSRC.
// Faithful port of SzCoreUtilities.CreateConfigComment.
std::string CreateConfigComment(const std::string& configDefinition) {
    std::string_view text{configDefinition};

    std::size_t index = text.find("\"CFG_DSRC\"");
    if (index == std::string_view::npos) {
        return "";
    }
    index = EatWhiteSpace(text, index + std::string_view{"\"CFG_DSRC\""}.size());

    if (index >= text.size() || text[index++] != ':') {
        return "";
    }
    index = EatWhiteSpace(text, index);
    if (index >= text.size() || text[index++] != '[') {
        return "";
    }

    const std::size_t endIndex = text.find(']', index);
    if (endIndex == std::string_view::npos) {
        return "";
    }

    std::string result = "Data Sources: ";
    std::string prefix;
    int dataSourceCount = 0;
    std::set<std::string> defaultSources;

    while (index < endIndex) {
        const std::size_t found = text.find("\"DSRC_CODE\"", index);
        if (found == std::string_view::npos || found >= endIndex) {
            break;
        }
        index =
            EatWhiteSpace(text, found + std::string_view{"\"DSRC_CODE\""}.size());

        if (index >= endIndex || text[index++] != ':') {
            return "";
        }
        index = EatWhiteSpace(text, index);
        if (index >= endIndex || text[index++] != '"') {
            return "";
        }
        const std::size_t start = index;
        while (index < endIndex && text[index] != '"') {
            ++index;
        }
        if (index >= endIndex) {
            return "";
        }
        const std::string dataSource{text.substr(start, index - start)};
        if (kDefaultSources.count(dataSource) != 0) {
            defaultSources.insert(dataSource);
            continue;
        }
        result += prefix;
        result += dataSource;
        ++dataSourceCount;
        prefix = ", ";
    }

    if (dataSourceCount == 0 && defaultSources.empty()) {
        result += "[ NONE ]";
    } else if (dataSourceCount == 0 &&
               defaultSources.size() == kDefaultSources.size()) {
        result += "[ ONLY DEFAULT ]";
    } else if (dataSourceCount == 0) {
        result += "[ SOME DEFAULT (";
        prefix.clear();
        for (const std::string& source : defaultSources) {
            result += prefix;
            result += source;
            prefix = ", ";
        }
        result += ") ]";
    }

    return result;
}

}  // namespace

SzCoreConfigManager::SzCoreConfigManager(SzCoreEnvironment& env) : env_(env) {
    // The environment initialized the native environment before constructing
    // the config manager: the in-memory config calls need only that, and the
    // repository calls run on the environment's session (opened on first use).
}

namespace {

// Export the in-memory config `handle` (closing it either way) and return its
// definition.
std::string ExportAndClose(const SzHandleResult& created) {
    CheckReturnCode(created.returnCode);
    const SzStringResult exported = SzConfig_export_V5(created.response);
    const int64_t closeCode = SzConfig_close_V5(created.response);
    std::string configDef = TakeResult(exported);
    CheckReturnCode(closeCode);
    return configDef;
}

}  // namespace

std::unique_ptr<SzConfig> SzCoreConfigManager::CreateConfig() {
    env_.EnsureEnvironment();
    std::lock_guard<std::mutex> guard(monitor_);
    std::string configDef = ExportAndClose(SzConfig_create_V5());
    return std::make_unique<SzCoreConfig>(env_, std::move(configDef));
}

std::unique_ptr<SzConfig> SzCoreConfigManager::CreateConfig(
    const std::string& configDefinition) {
    env_.EnsureEnvironment();
    std::lock_guard<std::mutex> guard(monitor_);
    std::string configDef =
        ExportAndClose(SzConfig_load_V5(configDefinition.c_str()));
    return std::make_unique<SzCoreConfig>(env_, std::move(configDef));
}

std::unique_ptr<SzConfig> SzCoreConfigManager::CreateConfig(int64_t configID) {
    const SzSessionHandle session = env_.SessionHandle();
    std::lock_guard<std::mutex> guard(monitor_);
    std::string configDef = TakeResult(SzConfigManager_getConfig(session, configID));
    return std::make_unique<SzCoreConfig>(env_, std::move(configDef));
}

int64_t SzCoreConfigManager::RegisterConfig(const std::string& configDefinition,
                                            const std::string& configComment) {
    const SzSessionHandle session = env_.SessionHandle();
    std::lock_guard<std::mutex> guard(monitor_);
    const SzInt64Result result = SzConfigManager_registerConfig(
        session, configDefinition.c_str(), configComment.c_str());
    CheckReturnCode(result.returnCode);
    return result.response;
}

int64_t SzCoreConfigManager::RegisterConfig(
    const std::string& configDefinition) {
    return RegisterConfig(configDefinition,
                          CreateConfigComment(configDefinition));
}

std::string SzCoreConfigManager::GetConfigRegistry() {
    const SzSessionHandle session = env_.SessionHandle();
    std::lock_guard<std::mutex> guard(monitor_);
    return TakeResult(SzConfigManager_getConfigRegistry(session));
}

int64_t SzCoreConfigManager::GetDefaultConfigID() {
    const SzSessionHandle session = env_.SessionHandle();
    std::lock_guard<std::mutex> guard(monitor_);
    const SzInt64Result result = SzConfigManager_getDefaultConfigID(session);
    CheckReturnCode(result.returnCode);
    return result.response;
}

void SzCoreConfigManager::ReplaceDefaultConfigID(int64_t currentDefaultConfigID,
                                                 int64_t newDefaultConfigID) {
    const SzSessionHandle session = env_.SessionHandle();
    std::lock_guard<std::mutex> guard(monitor_);
    CheckReturnCode(SzConfigManager_replaceDefaultConfigID(
        session, currentDefaultConfigID, newDefaultConfigID));
}

void SzCoreConfigManager::SetDefaultConfigID(int64_t configID) {
    const SzSessionHandle session = env_.SessionHandle();
    std::lock_guard<std::mutex> guard(monitor_);
    CheckReturnCode(SzConfigManager_setDefaultConfigID(session, configID));
}

int64_t SzCoreConfigManager::SetDefaultConfig(
    const std::string& configDefinition, const std::string& configComment) {
    const int64_t configID = RegisterConfig(configDefinition, configComment);
    SetDefaultConfigID(configID);
    return configID;
}

int64_t SzCoreConfigManager::SetDefaultConfig(
    const std::string& configDefinition) {
    const int64_t configID = RegisterConfig(configDefinition);
    SetDefaultConfigID(configID);
    return configID;
}

void SzCoreConfigManager::Destroy() {
    std::lock_guard<std::mutex> guard(monitor_);
    // The session and environment (ended by the environment's Destroy) own
    // every native resource: nothing to release here.
    destroyed_ = true;
}

bool SzCoreConfigManager::IsDestroyed() {
    std::lock_guard<std::mutex> guard(monitor_);
    return destroyed_;
}

}  // namespace senzing::sdk::core
