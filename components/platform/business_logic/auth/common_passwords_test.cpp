#include "common_passwords.h"

#include <string>
#include <string_view>

#include <gtest/gtest.h>

namespace Auth {
namespace {

TEST(CommonPasswordsTest, TheListIsTenThousandLowerCaseOnesOfEightOrMoreInOrder) {
    ASSERT_EQ(CommonPasswordCount(), 10000u);
    for (std::size_t i = 0; i < CommonPasswordCount(); ++i) {
        const std::string_view password = CommonPasswordAt(i);
        EXPECT_GE(password.size(), 8u) << password;
        for (char c : password) {
            EXPECT_TRUE(c > ' ' && c < 127 && !(c >= 'A' && c <= 'Z')) << password;
        }
        if (i > 0) {
            // Out of order, the search would miss some.
            EXPECT_LT(CommonPasswordAt(i - 1), password);
        }
        EXPECT_TRUE(IsCommonPassword(password)) << password;
    }
}

TEST(CommonPasswordsTest, OnlyTheWholePasswordCounts) {
    EXPECT_TRUE(IsCommonPassword("password"));
    EXPECT_TRUE(IsCommonPassword("1234567890"));
    EXPECT_FALSE(IsCommonPassword("password of mine"));
    EXPECT_FALSE(IsCommonPassword("passwor"));
    EXPECT_FALSE(IsCommonPassword(""));
    EXPECT_FALSE(IsCommonPassword("123456")) << "shorter than 8: the length rule's job";
}

}  // namespace
}  // namespace Auth
