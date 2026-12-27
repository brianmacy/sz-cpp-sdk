// SzCoreEngine.cpp -- native-backed SzEngine implementation.
//
// Mirrors core/SzCoreEngine.cs, on the v5 session-handle C API (libSzEngine.h):
// each call takes the environment's session handle first and the caller's
// flags whole (SZ_WITH_INFO included: the engine builds an info document only
// when it is set). One C function per method: the v4 _V2/_V3 and *WithInfo
// variants are collapsed into it.
#include "senzing/sdk/core/SzCoreEngine.hpp"

#include <cstdint>
#include <optional>
#include <string>

#include "native_ffi.hpp"
#include "senzing/sdk/core/SzCoreEnvironment.hpp"
#include "sz_helpers.hpp"

namespace senzing::sdk::core {

namespace {

// Escapes a string as a JSON string literal (including surrounding quotes).
// Mirrors C# Utilities.JsonEscape (also used in SzCoreConfig.cpp).
std::string JsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 2);
    out.push_back('"');
    for (const char ch : value) {
        switch (ch) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    static const char* kHex = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(kHex[(ch >> 4) & 0xF]);
                    out.push_back(kHex[ch & 0xF]);
                } else {
                    out.push_back(ch);
                }
        }
    }
    out.push_back('"');
    return out;
}

}  // namespace

// ---- Encode helpers (mirror C# EncodeEntityIDs/EncodeRecordKeys/EncodeDataSources) ----

std::string SzCoreEngine::EncodeEntityIDs(const std::set<int64_t>& entityIDs) {
    std::string out = "{\"ENTITIES\":[";
    const char* prefix = "";
    for (const int64_t entityID : entityIDs) {
        out += prefix;
        out += "{\"ENTITY_ID\":";
        out += std::to_string(entityID);
        out += "}";
        prefix = ",";
    }
    out += "]}";
    return out;
}

std::string SzCoreEngine::EncodeRecordKeys(
    const std::set<std::pair<std::string, std::string>>& recordKeys) {
    std::string out = "{\"RECORDS\":[";
    const char* prefix = "";
    for (const auto& [dataSourceCode, recordID] : recordKeys) {
        out += prefix;
        out += "{\"DATA_SOURCE\":";
        out += JsonEscape(dataSourceCode);
        out += ",\"RECORD_ID\":";
        out += JsonEscape(recordID);
        out += "}";
        prefix = ",";
    }
    out += "]}";
    return out;
}

std::string SzCoreEngine::EncodeDataSources(
    const std::set<std::string>& dataSources) {
    std::string out = "{\"DATA_SOURCES\":[";
    const char* prefix = "";
    for (const auto& dataSourceCode : dataSources) {
        out += prefix;
        out += JsonEscape(dataSourceCode);
        prefix = ",";
    }
    out += "]}";
    return out;
}

// ---- Construction / lifecycle ----

SzCoreEngine::SzCoreEngine(SzCoreEnvironment& env) : env_(env) {
    // The environment opened the session (and adopted a config) before
    // constructing the engine: v5 has no per-module engine init.
}

void SzCoreEngine::Destroy() {
    std::lock_guard<std::mutex> guard(monitor_);
    // The session (closed by the environment's Destroy) owns every native
    // resource: nothing to release here.
    destroyed_ = true;
}

bool SzCoreEngine::IsDestroyed() {
    std::lock_guard<std::mutex> guard(monitor_);
    return destroyed_;
}

void SzCoreEngine::PrimeEngine() {
    CheckReturnCode(SzEngine_primeEngine(env_.SessionHandle()));
}

std::string SzCoreEngine::GetStats() {
    return TakeResult(SzEngine_getStats(env_.SessionHandle()));
}

// The v5 write calls take the caller's flags whole: the engine builds the info
// document only when SZ_WITH_INFO is set (an empty response otherwise).
std::string SzCoreEngine::AddRecord(const std::string& dataSourceCode,
                                    const std::string& recordID,
                                    const std::string& recordDefinition,
                                    SzFlags flags) {
    return TakeResult(SzEngine_addRecord(env_.SessionHandle(),
                                         CString(dataSourceCode), CString(recordID),
                                         CString(recordDefinition), flags.Value()));
}

std::string SzCoreEngine::GetRecordPreview(const std::string& recordDefinition,
                                           SzFlags flags) {
    return TakeResult(SzEngine_getRecordPreview(
        env_.SessionHandle(), CString(recordDefinition), flags.Value()));
}

std::string SzCoreEngine::DeleteRecord(const std::string& dataSourceCode,
                                       const std::string& recordID,
                                       SzFlags flags) {
    return TakeResult(SzEngine_deleteRecord(env_.SessionHandle(),
                                            CString(dataSourceCode),
                                            CString(recordID), flags.Value()));
}

std::string SzCoreEngine::ReevaluateRecord(const std::string& dataSourceCode,
                                           const std::string& recordID,
                                           SzFlags flags) {
    return TakeResult(SzEngine_reevaluateRecord(env_.SessionHandle(),
                                                CString(dataSourceCode),
                                                CString(recordID), flags.Value()));
}

std::string SzCoreEngine::ReevaluateEntity(int64_t entityID, SzFlags flags) {
    return TakeResult(
        SzEngine_reevaluateEntity(env_.SessionHandle(), entityID, flags.Value()));
}

std::string SzCoreEngine::SearchByAttributes(const std::string& attributes,
                                             const std::string& searchProfile,
                                             SzFlags flags) {
    // An empty profile means the default search profile (a null pointer).
    const char* profile = searchProfile.empty() ? nullptr : CString(searchProfile);
    return TakeResult(SzEngine_searchByAttributes(
        env_.SessionHandle(), CString(attributes), profile, flags.Value()));
}

std::string SzCoreEngine::SearchByAttributes(const std::string& attributes,
                                             SzFlags flags) {
    return TakeResult(SzEngine_searchByAttributes(
        env_.SessionHandle(), CString(attributes), nullptr, flags.Value()));
}

std::string SzCoreEngine::WhySearch(const std::string& attributes,
                                    int64_t entityID,
                                    const std::string& searchProfile,
                                    SzFlags flags) {
    const char* profile = searchProfile.empty() ? nullptr : CString(searchProfile);
    return TakeResult(SzEngine_whySearch(env_.SessionHandle(), CString(attributes),
                                         entityID, profile, flags.Value()));
}

std::string SzCoreEngine::GetEntity(int64_t entityID, SzFlags flags) {
    return TakeResult(SzEngine_getEntityByEntityID(env_.SessionHandle(), entityID,
                                                   flags.Value()));
}

std::string SzCoreEngine::GetEntity(const std::string& dataSourceCode,
                                    const std::string& recordID,
                                    SzFlags flags) {
    return TakeResult(SzEngine_getEntityByRecordID(env_.SessionHandle(),
                                                   CString(dataSourceCode),
                                                   CString(recordID), flags.Value()));
}

std::string SzCoreEngine::GetRecord(const std::string& dataSourceCode,
                                    const std::string& recordID,
                                    SzFlags flags) {
    return TakeResult(SzEngine_getRecord(env_.SessionHandle(),
                                         CString(dataSourceCode), CString(recordID),
                                         flags.Value()));
}

std::string SzCoreEngine::FindInterestingEntities(int64_t entityID,
                                                  SzFlags flags) {
    return TakeResult(SzEngine_findInterestingEntitiesByEntityID(
        env_.SessionHandle(), entityID, flags.Value()));
}

std::string SzCoreEngine::FindInterestingEntities(
    const std::string& dataSourceCode, const std::string& recordID,
    SzFlags flags) {
    return TakeResult(SzEngine_findInterestingEntitiesByRecordID(
        env_.SessionHandle(), CString(dataSourceCode), CString(recordID),
        flags.Value()));
}

std::string SzCoreEngine::FindPath(
    int64_t startEntityID, int64_t endEntityID, int32_t maxDegrees,
    const std::set<int64_t>& avoidEntityIDs,
    const std::set<std::string>& requiredDataSources, SzFlags flags) {
    // An empty avoid / required set is passed as null (no constraint).
    const std::string avoidanceJson =
        avoidEntityIDs.empty() ? std::string{} : EncodeEntityIDs(avoidEntityIDs);
    const std::string dataSourceJson = requiredDataSources.empty()
                                           ? std::string{}
                                           : EncodeDataSources(requiredDataSources);
    return TakeResult(SzEngine_findPathByEntityID(
        env_.SessionHandle(), startEntityID, endEntityID, maxDegrees,
        avoidEntityIDs.empty() ? nullptr : CString(avoidanceJson),
        requiredDataSources.empty() ? nullptr : CString(dataSourceJson),
        flags.Value()));
}

std::string SzCoreEngine::FindPath(
    const std::string& startDataSourceCode, const std::string& startRecordID,
    const std::string& endDataSourceCode, const std::string& endRecordID,
    int32_t maxDegrees,
    const std::set<std::pair<std::string, std::string>>& avoidRecordKeys,
    const std::set<std::string>& requiredDataSources, SzFlags flags) {
    const std::string avoidanceJson =
        avoidRecordKeys.empty() ? std::string{} : EncodeRecordKeys(avoidRecordKeys);
    const std::string dataSourceJson = requiredDataSources.empty()
                                           ? std::string{}
                                           : EncodeDataSources(requiredDataSources);
    return TakeResult(SzEngine_findPathByRecordID(
        env_.SessionHandle(), CString(startDataSourceCode), CString(startRecordID),
        CString(endDataSourceCode), CString(endRecordID), maxDegrees,
        avoidRecordKeys.empty() ? nullptr : CString(avoidanceJson),
        requiredDataSources.empty() ? nullptr : CString(dataSourceJson),
        flags.Value()));
}

std::string SzCoreEngine::FindNetwork(const std::set<int64_t>& entityIDs,
                                      int32_t maxDegrees,
                                      int32_t buildOutDegrees,
                                      int32_t buildOutMaxEntities,
                                      SzFlags flags) {
    const std::string jsonEntityIDs = EncodeEntityIDs(entityIDs);
    return TakeResult(SzEngine_findNetworkByEntityID(
        env_.SessionHandle(), CString(jsonEntityIDs), maxDegrees, buildOutDegrees,
        buildOutMaxEntities, flags.Value()));
}

std::string SzCoreEngine::FindNetwork(
    const std::set<std::pair<std::string, std::string>>& recordKeys,
    int32_t maxDegrees, int32_t buildOutDegrees, int32_t buildOutMaxEntities,
    SzFlags flags) {
    const std::string jsonRecordKeys = EncodeRecordKeys(recordKeys);
    return TakeResult(SzEngine_findNetworkByRecordID(
        env_.SessionHandle(), CString(jsonRecordKeys), maxDegrees, buildOutDegrees,
        buildOutMaxEntities, flags.Value()));
}

std::string SzCoreEngine::WhyRecordInEntity(const std::string& dataSourceCode,
                                            const std::string& recordID,
                                            SzFlags flags) {
    return TakeResult(SzEngine_whyRecordInEntity(env_.SessionHandle(),
                                                 CString(dataSourceCode),
                                                 CString(recordID), flags.Value()));
}

std::string SzCoreEngine::WhyRecords(const std::string& dataSourceCode1,
                                     const std::string& recordID1,
                                     const std::string& dataSourceCode2,
                                     const std::string& recordID2,
                                     SzFlags flags) {
    return TakeResult(SzEngine_whyRecords(
        env_.SessionHandle(), CString(dataSourceCode1), CString(recordID1),
        CString(dataSourceCode2), CString(recordID2), flags.Value()));
}

std::string SzCoreEngine::WhyEntities(int64_t entityID1, int64_t entityID2,
                                      SzFlags flags) {
    return TakeResult(SzEngine_whyEntities(env_.SessionHandle(), entityID1,
                                           entityID2, flags.Value()));
}

std::string SzCoreEngine::HowEntity(int64_t entityID, SzFlags flags) {
    return TakeResult(
        SzEngine_howEntity(env_.SessionHandle(), entityID, flags.Value()));
}

std::string SzCoreEngine::GetVirtualEntity(
    const std::set<std::pair<std::string, std::string>>& recordKeys,
    SzFlags flags) {
    const std::string jsonRecordKeys = EncodeRecordKeys(recordKeys);
    return TakeResult(SzEngine_getVirtualEntity(
        env_.SessionHandle(), CString(jsonRecordKeys), flags.Value()));
}

SzExportHandle SzCoreEngine::ExportJsonEntityReport(SzFlags flags) {
    const SzHandleResult result =
        SzEngine_exportJSONEntityReport(env_.SessionHandle(), flags.Value());
    CheckReturnCode(result.returnCode);
    return static_cast<SzExportHandle>(result.response);
}

SzExportHandle SzCoreEngine::ExportCsvEntityReport(
    const std::string& csvColumnList, SzFlags flags) {
    const SzHandleResult result = SzEngine_exportCSVEntityReport(
        env_.SessionHandle(), CString(csvColumnList), flags.Value());
    CheckReturnCode(result.returnCode);
    return static_cast<SzExportHandle>(result.response);
}

std::string SzCoreEngine::FetchNext(SzExportHandle exportHandle) {
    return TakeResult(SzEngine_fetchNext(env_.SessionHandle(), exportHandle));
}

void SzCoreEngine::CloseExportReport(SzExportHandle exportHandle) {
    CheckReturnCode(SzEngine_closeExportReport(env_.SessionHandle(), exportHandle));
}

std::string SzCoreEngine::ProcessRedoRecord(const std::string& redoRecord,
                                            SzFlags flags) {
    return TakeResult(SzEngine_processRedoRecord(
        env_.SessionHandle(), CString(redoRecord), flags.Value()));
}

std::string SzCoreEngine::GetRedoRecord() {
    return TakeResult(SzEngine_getRedoRecord(env_.SessionHandle()));
}

int64_t SzCoreEngine::CountRedoRecords() {
    const SzInt64Result result = SzEngine_countRedoRecords(env_.SessionHandle());
    CheckReturnCode(result.returnCode);
    return result.response;
}

}  // namespace senzing::sdk::core
