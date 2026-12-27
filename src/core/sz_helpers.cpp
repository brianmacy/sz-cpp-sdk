// sz_helpers.cpp -- native call pattern helpers.
#include "sz_helpers.hpp"

#include <array>
#include <cstddef>

#include "SzExceptionMapper.hpp"

namespace senzing::sdk::core {

namespace {
// Buffer size for last-exception message retrieval (matches the C# SDK's 4KB).
constexpr std::size_t kExceptionBufferSize = 4096;
}  // namespace

void CheckReturnCode(int64_t returnCode) {
    if (returnCode == 0) {
        return;
    }
    const int64_t errorCode = SzEnvironment_getLastExceptionCode();
    std::array<char, kExceptionBufferSize> buffer{};
    const int64_t copied =
        SzEnvironment_getLastException(buffer.data(), buffer.size());
    // The copy is NUL-terminated (truncated to fit), so constructing from the C
    // string yields exactly the message without the terminator.
    const std::string message = copied > 0 ? std::string{buffer.data()} : std::string{};
    SzEnvironment_clearLastException();
    ThrowSzException(errorCode, message);
}

const char* CString(const std::string& text) {
    if (text.find('\0') != std::string::npos) {
        throw SzBadInputException("A string argument contains a NUL character");
    }
    return text.c_str();
}

std::string TakeResult(SzStringResult result) {
    if (result.returnCode != 0) {
        SzHelper_free(result.response);
        CheckReturnCode(result.returnCode);
    }
    return TakeResponse(result.response);
}

std::string TakeResponse(char* response) {
    if (response == nullptr) {
        return std::string{};
    }
    std::string result{response};
    SzHelper_free(response);
    return result;
}

}  // namespace senzing::sdk::core
