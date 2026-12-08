// SzExceptionMapper.cpp -- implementation of the errno -> SzException mapping.
#include "SzExceptionMapper.hpp"

#include <map>
#include <regex>
#include <string_view>

#include "native_ffi.hpp"
#include "senzing/sdk/SzException.hpp"

namespace senzing::sdk::core {

namespace {

constexpr const char* kRootCategory = "SzError";

using Thrower = void (*)(std::optional<int64_t>, const std::string&);

template <typename Exception>
[[noreturn]] void Throw(std::optional<int64_t> errorCode, const std::string& message) {
    throw Exception(errorCode, message);
}

// The SDK's SzException subclasses, by the category name each is for. C++ has
// no reflection, so the public class tree is listed here (names only: libSz
// names the categories, and a category missing here maps to an ancestor).
const std::map<std::string_view, Thrower>& KnownClasses() {
    static const std::map<std::string_view, Thrower> known{
        {kRootCategory, &Throw<SzException>},
        {"SzBadInputError", &Throw<SzBadInputException>},
        {"SzNotFoundError", &Throw<SzNotFoundException>},
        {"SzUnknownDataSourceError", &Throw<SzUnknownDataSourceException>},
        {"SzConfigurationError", &Throw<SzConfigurationException>},
        {"SzReplaceConflictError", &Throw<SzReplaceConflictException>},
        {"SzRetryableError", &Throw<SzRetryableException>},
        {"SzRetryTimeoutExceededError", &Throw<SzRetryTimeoutExceededException>},
        {"SzDatabaseConnectionLostError", &Throw<SzDatabaseConnectionLostException>},
        {"SzDatabaseTransientError", &Throw<SzDatabaseTransientException>},
        {"SzUnrecoverableError", &Throw<SzUnrecoverableException>},
        {"SzDatabaseError", &Throw<SzDatabaseException>},
        {"SzLicenseError", &Throw<SzLicenseException>},
        {"SzNotInitializedError", &Throw<SzNotInitializedException>},
        {"SzUnhandledError", &Throw<SzUnhandledException>},
    };
    return known;
}

// Each listed category's parent (the root has none), parsed once from the
// compact document libSz emits from its generated table:
// {"categories":[{"name":"SzError","parent":null},{"name":..,"parent":".."}]}
const std::map<std::string, std::string>& Parents() {
    static const std::map<std::string, std::string> parents = [] {
        std::map<std::string, std::string> out;
        static const std::regex entry(
            R"re(\{"name":"([A-Za-z]+)","parent":(?:null|"([A-Za-z]+)")\})re");
        const std::string json = SzError_getCategories();
        for (std::sregex_iterator it(json.begin(), json.end(), entry), end;
             it != end; ++it) {
            out.emplace((*it)[1].str(), (*it)[2].matched ? (*it)[2].str() : "");
        }
        return out;
    }();
    return parents;
}

}  // namespace

std::string CategoryForErrorCode(int64_t errorCode) {
    const char* category = SzError_getCategory(errorCode);
    return category != nullptr ? category : kRootCategory;
}

std::vector<std::string> CategoryChain(const std::string& category) {
    std::vector<std::string> chain{category};
    for (auto it = Parents().find(category);
         it != Parents().end() && !it->second.empty();
         it = Parents().find(it->second)) {
        for (const auto& seen : chain) {
            if (seen == it->second) {
                return chain;  // a loop: stop
            }
        }
        chain.push_back(it->second);
    }
    return chain;
}

std::vector<std::string> ListedCategories() {
    std::vector<std::string> names;
    for (const auto& [name, parent] : Parents()) {
        names.push_back(name);
    }
    return names;
}

std::string MappedCategory(const std::string& category) {
    for (const auto& name : CategoryChain(category)) {
        if (KnownClasses().count(name) != 0) {
            return name;
        }
    }
    return kRootCategory;
}

void ThrowForCategory(const std::string& category,
                      std::optional<int64_t> errorCode,
                      const std::string& message) {
    KnownClasses().at(MappedCategory(category))(errorCode, message);
    throw SzException(errorCode, message);  // unreachable: every thrower throws
}

void ThrowSzException(int64_t errorCode, const std::string& message) {
    ThrowForCategory(CategoryForErrorCode(errorCode), errorCode, message);
}

}  // namespace senzing::sdk::core
