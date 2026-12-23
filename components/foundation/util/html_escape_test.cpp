#include "html_escape.h"

#include <gtest/gtest.h>

namespace {

TEST(HtmlEscapeTest, EscapesTheFiveHtmlCharacters) {
    EXPECT_EQ(EscapeHtml("a & b < c > d \" e ' f"),
              "a &amp; b &lt; c &gt; d &quot; e &#39; f");
    EXPECT_EQ(EscapeHtml("<a href=\"x\">Pay</a> & co"),
              "&lt;a href=&quot;x&quot;&gt;Pay&lt;/a&gt; &amp; co");
    // Text that is already escaped is typed text too: it shows as it was typed.
    EXPECT_EQ(EscapeHtml("&amp;"), "&amp;amp;");
    EXPECT_EQ(EscapeHtml("plain, caf\xC3\xA9"), "plain, caf\xC3\xA9");
    EXPECT_EQ(EscapeHtml(""), "");
}

TEST(HtmlEscapeTest, FormatHtmlEscapesEveryValueByDefault) {
    EXPECT_EQ(
        FormatHtml("<p title=\"{title}\">{name}, {name}</p>", {
            { "name", "<b>x</b>" }, { "title", "\" onclick='y'" } }),
        "<p title=\"&quot; onclick=&#39;y&#39;\">"
        "&lt;b&gt;x&lt;/b&gt;, &lt;b&gt;x&lt;/b&gt;</p>");
}

TEST(HtmlEscapeTest, FormatHtmlKeepsOnlyTheNamedKeysRaw) {
    EXPECT_EQ(
        FormatHtml("{rows}{name}", {
            { "name", "<b>x</b>" }, { "rows", "<tr></tr>" } }, { "rows" }),
        "<tr></tr>&lt;b&gt;x&lt;/b&gt;");
    // A raw key the template doesn't have changes nothing.
    EXPECT_EQ(FormatHtml("{name}", { { "name", "<" } }, { "rows" }), "&lt;");
}

TEST(HtmlEscapeTest, FormatHtmlNeverReadsAValueAsTemplate) {
    // Each way round, as FormatString's answer depended on the keys' order.
    EXPECT_EQ(
        FormatHtml("{a} {z}", { { "a", "{z}" }, { "z", "{a}" } }), "{z} {a}");
    // So typed text can't pull in a raw piece either.
    EXPECT_EQ(
        FormatHtml("{name}|{rows}", {
            { "name", "{rows}" }, { "rows", "<i>{name}</i>" } }, { "rows" }),
        "{rows}|<i>{name}</i>");
}

TEST(HtmlEscapeTest, FormatHtmlFillsAPlaceholderInsideACssRule) {
    EXPECT_EQ(
        FormatHtml(".box { color: {ink}; } .a{margin:0}", { { "ink", "#123456" } }),
        ".box { color: #123456; } .a{margin:0}");
}

TEST(HtmlEscapeTest, FormatHtmlLeavesWhatIsNotAPlaceholder) {
    EXPECT_EQ(FormatHtml("{unknown} {", { { "a", "b" } }), "{unknown} {");
    EXPECT_EQ(FormatHtml("{a", { { "a", "b" } }), "{a");
    EXPECT_EQ(FormatHtml("a}{a}}", { { "a", "b" } }), "a}b}");
    EXPECT_EQ(FormatHtml("{a}", { { "a", "" } }), "");
    EXPECT_EQ(FormatHtml("no placeholders", {}), "no placeholders");
    EXPECT_EQ(FormatHtml("", { { "a", "b" } }), "");
}

}  // namespace
