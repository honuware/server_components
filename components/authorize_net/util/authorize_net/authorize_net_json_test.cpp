#include "authorize_net_json.h"

#include <gtest/gtest.h>

#include "util/json_value.h"

namespace AuthorizeNet {
namespace {

TEST(AuthorizeNetJsonTest, FieldsStayInTheOrderTheyWereAdded) {
    OrderedObject object;
    object.Add("zebra", "1").Add("apple", "2").Add("mango", "3");
    EXPECT_EQ(object.ToString(), R"({"zebra":"1","apple":"2","mango":"3"})");
}

TEST(AuthorizeNetJsonTest, ObjectsNestInOrderToo) {
    OrderedObject inner;
    inner.Add("name", "login").Add("transactionKey", "key");
    OrderedObject outer;
    outer.AddObject("merchantAuthentication", inner).Add("amount", "25.00");
    EXPECT_EQ(
        outer.ToString(),
        R"({"merchantAuthentication":{"name":"login","transactionKey":"key"},"amount":"25.00"})");
}

TEST(AuthorizeNetJsonTest, ArraysHoldObjectsInOrder) {
    OrderedObject first, second;
    first.Add("a", "1");
    second.Add("b", "2");
    OrderedObject outer;
    outer.AddObjects("setting", {first, second});
    EXPECT_EQ(outer.ToString(), R"({"setting":[{"a":"1"},{"b":"2"}]})");
    OrderedObject none;
    none.AddObjects("setting", {});
    EXPECT_EQ(none.ToString(), R"({"setting":[]})");
}

TEST(AuthorizeNetJsonTest, AnEmptyObjectIsBraces) {
    EXPECT_EQ(OrderedObject().ToString(), "{}");
    EXPECT_TRUE(OrderedObject().Empty());
}

TEST(AuthorizeNetJsonTest, BooleansAreStrings) {
    OrderedObject object;
    object.AddBool("unmaskExpirationDate", true).AddBool("other", false);
    EXPECT_EQ(object.ToString(), R"({"unmaskExpirationDate":"true","other":"false"})");
}

TEST(AuthorizeNetJsonTest, AddIfPresentSkipsAnEmptyValue) {
    OrderedObject object;
    object.AddIfPresent("description", "").AddIfPresent("amount", "1.00");
    EXPECT_EQ(object.ToString(), R"({"amount":"1.00"})");
}

TEST(AuthorizeNetJsonTest, QuotesBackslashesAndControlCharactersAreEscaped) {
    EXPECT_EQ(JsonQuote("a\"b\\c\nd\te\x01"), "\"a\\\"b\\\\c\\nd\\te\\u0001\"");
    // The result is valid JSON that reads back as what went in.
    const std::string tricky = "He said \"hi\"\\ \n\t \x1f end";
    OrderedObject object;
    object.Add("k", tricky);
    Json::Value parsed = Json::Value::FromText(object.ToString());
    EXPECT_EQ(parsed["k"].Get<std::string>(), tricky);
}

TEST(AuthorizeNetJsonTest, AValueCannotBreakOutOfItsString) {
    OrderedObject object;
    object.Add("name", R"(x","transactionKey":"stolen)");
    Json::Value parsed = Json::Value::FromText(object.ToString());
    EXPECT_FALSE(parsed.HasChild("transactionKey"));
    EXPECT_EQ(parsed["name"].Get<std::string>(), R"(x","transactionKey":"stolen)");
}

}  // namespace
}  // namespace AuthorizeNet
