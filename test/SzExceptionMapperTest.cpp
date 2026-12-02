// SzExceptionMapperTest.cpp -- the errno -> SzException mapping asks libSz for
// the category names (SzError_getCategory / SzError_getCategories). Needs only
// the linked libSz: the category functions are pure and need no environment.
#include <gtest/gtest.h>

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

// Every category libSz lists resolves, through its parent chain, to a class
// the SDK has, and the thrown exception is an SzException.
TEST(SzExceptionMapperTest, EveryListedCategoryResolvesToAnSzException) {
    const auto categories = ListedCategories();
    ASSERT_FALSE(categories.empty()) << "libSz lists no error categories";
    for (const auto& category : categories) {
        EXPECT_EQ(CategoryChain(category).back(), kRoot) << category;
        try {
            ThrowForCategory(category, 9999, "probe");
        } catch (const SzException& e) {
            EXPECT_EQ(e.ErrorCode(), 9999) << category;
            continue;
        }
        ADD_FAILURE() << category << " did not throw an SzException";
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
