// SzExceptionMapperTest.cpp -- the errno -> SzException mapping asks libSz for
// the category names (SzError_getCategory / SzError_getCategories). Needs only
// the linked libSz: the category functions are pure and need no environment.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <regex>
#include <string>
#include <typeinfo>

#if !defined(_MSC_VER)
#include <cxxabi.h>
#endif

#include "SzExceptionMapper.hpp"
#include "senzing/sdk/SzException.hpp"

namespace {

using senzing::sdk::SzException;
using senzing::sdk::SzNotFoundException;
using senzing::sdk::SzRetryableException;
using senzing::sdk::core::CategoryChain;
using senzing::sdk::core::ListedCategories;
using senzing::sdk::core::MappedCategory;
using senzing::sdk::core::ThrowForCategory;

constexpr const char* kRoot = "SzError";

// The categories this SDK deliberately throws an ancestor's class for, and that
// ancestor (test/data/error_categories_mapped_by_parent.yaml: one
// `Category: MappedCategory` per line).
std::map<std::string, std::string> MappedByParent() {
    std::ifstream in(SZ_TEST_MAPPED_BY_PARENT);
    EXPECT_TRUE(in.good()) << "cannot read " << SZ_TEST_MAPPED_BY_PARENT;
    static const std::regex kEntry(R"(^\s*(\w+)\s*:\s*(\w+)\s*$)");
    std::map<std::string, std::string> mapped;
    std::smatch match;
    for (std::string line; std::getline(in, line);) {
        if (std::regex_match(line, match, kEntry)) {
            mapped[match[1].str()] = match[2].str();
        }
    }
    return mapped;
}

// The unqualified name of the dynamic class of @p type ("SzNotFoundException").
std::string ClassName(const std::type_info& type) {
#if defined(_MSC_VER)
    std::string name = type.name();  // "class senzing::sdk::SzNotFoundException"
#else
    int status = 0;
    const std::unique_ptr<char, void (*)(void*)> demangled(
        abi::__cxa_demangle(type.name(), nullptr, nullptr, &status), std::free);
    std::string name = status == 0 && demangled ? demangled.get() : type.name();
#endif
    const auto colons = name.rfind("::");
    return colons == std::string::npos ? name : name.substr(colons + 2);
}

// The class a category's exception must be: SzFooError -> SzFooException (the
// root, SzError, is SzException).
std::string ClassForCategory(const std::string& category) {
    static const std::string kError = "Error";
    if (category.size() <= kError.size() ||
        category.compare(category.size() - kError.size(), kError.size(), kError) != 0) {
        return category;
    }
    return category.substr(0, category.size() - kError.size()) + "Exception";
}

// Every category libSz lists has a class of its own name, except those the data
// file maps to an ancestor's; those map exactly to the ancestor it names. A
// category in neither set (new in libSz, or a class removed here) fails.
TEST(SzExceptionMapperTest, EveryListedCategoryHasItsOwnClassOrAListedParentMapping) {
    const auto byParent = MappedByParent();
    const auto categories = ListedCategories();
    ASSERT_FALSE(categories.empty()) << "libSz lists no error categories";
    for (const auto& category : categories) {
        EXPECT_EQ(CategoryChain(category).back(), kRoot) << category;
        const auto entry = byParent.find(category);
        const std::string expected = entry == byParent.end() ? category : entry->second;
        EXPECT_EQ(MappedCategory(category), expected) << category;
        if (entry != byParent.end()) {
            EXPECT_NE(MappedCategory(category), category)
                << category << " has a class: drop its data entry";
        }
        try {
            ThrowForCategory(category, 9999, "probe");
            ADD_FAILURE() << category << " did not throw an SzException";
        } catch (const SzException& e) {
            EXPECT_EQ(e.ErrorCode(), 9999) << category;
            // The class thrown, not just the name looked up: a category wired to
            // another category's class fails here.
            EXPECT_EQ(ClassName(typeid(e)), ClassForCategory(expected)) << category;
        }
    }
    for (const auto& [category, mapped] : byParent) {
        EXPECT_NE(std::find(categories.begin(), categories.end(), category), categories.end())
            << category << " is not a libSz category";
    }
}

// A category maps to its own class when the SDK has one, else to its nearest
// ancestor's: a retryable session code is an SzRetryableException.
TEST(SzExceptionMapperTest, CategoryMapsToItsOwnClassElseItsNearestAncestors) {
    EXPECT_EQ(MappedCategory("SzNotFoundError"), "SzNotFoundError");
    EXPECT_EQ(MappedCategory("SzSessionCapReachedError"), "SzRetryableError");
    EXPECT_EQ(MappedCategory("SzNoSuchCategoryError"), kRoot);
    EXPECT_THROW(ThrowForCategory("SzSessionCapReachedError", 9819, "cap"),
                 SzRetryableException);
    EXPECT_THROW(ThrowForCategory("SzNotFoundError", 33, "nf"), SzNotFoundException);
}

}  // namespace
