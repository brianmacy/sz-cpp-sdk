// SzExceptionMapperTest.cpp -- the errno -> SzException mapping asks libSz for
// the category names (SzError_getCategory / SzError_getCategories). Needs only
// the linked libSz: the category functions are pure and need no environment.
#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <regex>
#include <string>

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
