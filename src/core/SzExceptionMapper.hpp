// SzExceptionMapper.hpp -- maps a Senzing errno to an SzException subclass.
//
// Ports core/SzExceptionMapper.cs + SzCoreUtilities.CreateSzException. The
// linked libSz names each error code's category at runtime
// (SzError_getCategory, libSzError.h) and each category's parent
// (SzError_getCategories). A category maps to the SzException subclass of the
// same name (SzFooError -> SzFooException), else to the class of its nearest
// ancestor category, ending at the base SzException. No error code or code
// table lives here, so a category libSz adds later maps to an ancestor's class.
#ifndef SENZING_SDK_CORE_SZEXCEPTIONMAPPER_HPP
#define SENZING_SDK_CORE_SZEXCEPTIONMAPPER_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace senzing::sdk::core {

/// The category libSz names for `errorCode` ("SzError" for an unknown code).
std::string CategoryForErrorCode(int64_t errorCode);

/// `category`, then each parent libSz lists up to the root ("SzError").
std::vector<std::string> CategoryChain(const std::string& category);

/// Every category name libSz lists (SzError_getCategories).
std::vector<std::string> ListedCategories();

/// The category whose SzException subclass `category` maps to: itself when
/// the SDK has a class of that name, else its nearest ancestor that has one,
/// else "SzError" (the base SzException).
std::string MappedCategory(const std::string& category);

/// Constructs and throws the SzException subclass `category` maps to.
[[noreturn]] void ThrowForCategory(const std::string& category,
                                   std::optional<int64_t> errorCode,
                                   const std::string& message);

/// Constructs and throws the appropriate SzException subclass for the given
/// error code and message. Always throws (never returns).
[[noreturn]] void ThrowSzException(int64_t errorCode, const std::string& message);

}  // namespace senzing::sdk::core

#endif  // SENZING_SDK_CORE_SZEXCEPTIONMAPPER_HPP
