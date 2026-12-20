#include "stripe_form.h"

#include <gtest/gtest.h>

namespace Stripe {
namespace {

TEST(StripeFormTest, FieldsStayInOrderAndJoinWithAmpersands) {
    FormBody body;
    body.Add("amount", 2500).Add("currency", "usd").AddBool("confirm", true);
    EXPECT_EQ(body.Encode(), "amount=2500&currency=usd&confirm=true");
}

TEST(StripeFormTest, ValuesArePercentEncoded) {
    FormBody body;
    // "\xC3\xA9" is the UTF-8 for an e with an acute accent, spelled out so the
    // test does not depend on the compiler's source character set.
    body.Add("description", "Yoga & Spa: 10% off / caf\xC3\xA9");
    EXPECT_EQ(body.Encode(), "description=Yoga%20%26%20Spa%3A%2010%25%20off%20%2F%20caf%C3%A9");
}

TEST(StripeFormTest, UnreservedCharactersAreLeftAlone) {
    EXPECT_EQ(PercentEncode("AZaz09-_.~"), "AZaz09-_.~");
}

TEST(StripeFormTest, BracketsInANameStayButNotInAValue) {
    FormBody body;
    body.Add("metadata[order id]", "a[1]");
    EXPECT_EQ(body.Encode(), "metadata[order%20id]=a%5B1%5D");
}

TEST(StripeFormTest, AddIfPresentSkipsEmptyValues) {
    FormBody body;
    body.AddIfPresent("customer", "").AddIfPresent("description", "Drop-in");
    ASSERT_EQ(body.Fields().size(), 1u);
    EXPECT_EQ(body.Encode(), "description=Drop-in");
}

TEST(StripeFormTest, AnEmptyBodyEncodesToNothing) {
    FormBody body;
    EXPECT_TRUE(body.Empty());
    EXPECT_EQ(body.Encode(), "");
}

}  // namespace
}  // namespace Stripe
