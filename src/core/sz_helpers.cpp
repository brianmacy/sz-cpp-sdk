// sz_helpers.cpp -- native call pattern helpers.
#include "sz_helpers.hpp"

#include <array>
#include <cstddef>
#include <cstring>

#include "SzExceptionMapper.hpp"

namespace senzing::sdk::core {

namespace {

// Buffer size for last-exception message retrieval (matches the C# SDK's 4KB).
constexpr std::size_t kExceptionBufferSize = 4096;

}  // namespace

int64_t GetLastExceptionCode(SzModule module) {
    switch (module) {
        case SzModule::Engine:
            return Sz_getLastExceptionCode();
        case SzModule::Config:
            return SzConfig_getLastExceptionCode();
        case SzModule::ConfigMgr:
            return SzConfigMgr_getLastExceptionCode();
        case SzModule::Diagnostic:
            return SzDiagnostic_getLastExceptionCode();
        case SzModule::Product:
            return SzProduct_getLastExceptionCode();
    }
    return 0;
}

std::string GetLastException(SzModule module) {
    std::array<char, kExceptionBufferSize> buffer{};
    int64_t copied = 0;
    switch (module) {
        case SzModule::Engine:
            copied = Sz_getLastException(buffer.data(), buffer.size());
            break;
        case SzModule::Config:
            copied = SzConfig_getLastException(buffer.data(), buffer.size());
            break;
        case SzModule::ConfigMgr:
            copied = SzConfigMgr_getLastException(buffer.data(), buffer.size());
            break;
        case SzModule::Diagnostic:
            copied = SzDiagnostic_getLastException(buffer.data(), buffer.size());
            break;
        case SzModule::Product:
            copied = SzProduct_getLastException(buffer.data(), buffer.size());
            break;
    }
    if (copied <= 0) {
        return std::string{};
    }
    // The returned length INCLUDES the trailing NUL (verified empirically).
    // Bound the scan by the buffer size anyway: a message that fills the
    // buffer without a terminator must not be read past the end.
    return std::string{buffer.data(), strnlen(buffer.data(), buffer.size())};
}

void ClearLastException(SzModule module) {
    switch (module) {
        case SzModule::Engine:
            Sz_clearLastException();
            break;
        case SzModule::Config:
            SzConfig_clearLastException();
            break;
        case SzModule::ConfigMgr:
            SzConfigMgr_clearLastException();
            break;
        case SzModule::Diagnostic:
            SzDiagnostic_clearLastException();
            break;
        case SzModule::Product:
            SzProduct_clearLastException();
            break;
    }
}

void CheckReturnCode(int64_t returnCode, SzModule module) {
    if (returnCode == 0) {
        return;
    }
    const int64_t errorCode = GetLastExceptionCode(module);
    const std::string message = GetLastException(module);
    ClearLastException(module);
    ThrowSzException(errorCode, message);
}

std::string TakeResponse(int64_t returnCode, char* response, SzModule module) {
    // Own the response before the return-code check so a response returned
    // alongside an error is still freed when CheckReturnCode throws.
    const SzResponsePtr owned{response, &SzHelper_free};
    CheckReturnCode(returnCode, module);
    return owned ? std::string{owned.get()} : std::string{};
}

}  // namespace senzing::sdk::core
