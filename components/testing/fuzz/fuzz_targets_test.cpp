// Runs every fuzz target over a fixed set of inputs, so the targets compile
// and run on every platform and in every build, not only in the clang
// sanitizer build that has libFuzzer. An input a fuzzer once found goes here,
// so it stays fixed.

#include "fuzz/fuzz_targets.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

std::string WithNul(std::string_view before, std::string_view after) {
    std::string out(before);
    out.push_back('\0');
    out.append(after);
    return out;
}

TEST(FuzzTargetsTest, JsonInputs) {
    const std::vector<std::string> inputs = {
        "", "{", "}", "[]", "{}", "null", "true", "-0", "0002", "\"0002\"", "1.0", "1e400",
        "-1e-400", "99999999999999999999", "-9223372036854775809", "18446744073709551616",
        "{\"a\":[1,2.5,\"x\",null,{\"b\":false}]}", "\"\\u0000\"", "\"\\ud800\"",
        "\"\\uD83D\\uDE00\"", "[1,]", "{\"a\" 1}", "\"\x01\"", "\"\xff\xfe\"",
        std::string(200, '[') + std::string(200, ']'),
        WithNul("[1", "]"),
    };
    for (const std::string& input : inputs) {
        Fuzz::FuzzJson(input);
    }
}

TEST(FuzzTargetsTest, CookieInputs) {
    const std::vector<std::string> inputs = {
        "", "=", ";", "csrft", "csrft=", "csrft=\"", "csrft=\"\"", "csrft=abc\nabc",
        "csrft=abc\nabd", "a=1; csrft = abc ;b=2\nabc", "csrft=abc; csrft=xyz\nxyz",
        " ; ; =;=\n", "csrft=\"abc\"\nabc", "csrft=\"abc\"\n\"abc\"", "\n", "csrft=a\n",
        WithNul("csrft=a", "b\na"),
    };
    for (const std::string& input : inputs) {
        Fuzz::FuzzCookies(input);
    }
}

TEST(FuzzTargetsTest, QueryStringInputs) {
    const std::vector<std::string> inputs = {
        "", "&", "=", "a", "a=", "=b", "a=1&a=2", "a[]=1&a[]=2", "a[x]=1&a[y]=2", "a[=1",
        "a]=1", "%", "%4", "%zz", "%00", "a=%C3%A9", "+", "a=b+c", "a&&&b=&=c", "?a=1",
        "\xff\xfe", WithNul("a=1", "&b=2"),
    };
    for (const std::string& input : inputs) {
        Fuzz::FuzzQueryString(input);
    }
}

TEST(FuzzTargetsTest, FormatStringInputs) {
    const std::vector<std::string> inputs = {
        "", "{", "}", "{}", "{a}", "{a}\na=1", "{a}{b}\na={b}\nb=2", "{b}{a}\na={b}\nb=2",
        "{a}\na={a}{a}", "{{a}}\na=x", "\n=empty", "{}\n=empty", "x\n\n\n", "{a\na=1",
    };
    for (const std::string& input : inputs) {
        Fuzz::FuzzFormatString(input);
    }
}

}  // namespace
