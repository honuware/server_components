#include "util/video_address.h"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace Util {
namespace {

using Kind = VideoAddress::Kind;

constexpr const char* kId = "dQw4w9WgXcQ";

// The first groups are the cases of the web app's video-url.types.spec.ts. A
// shape accepted on one side has to be accepted on the other.
TEST(VideoAddressTest, YouTubeLinksInEveryUsualShape) {
    const std::string id = kId;
    for (const std::string& address : {
             "https://www.youtube.com/watch?v=" + id,
             "https://youtube.com/watch?v=" + id,
             "https://m.youtube.com/watch?v=" + id,
             "https://youtu.be/" + id,
             "https://www.youtube.com/shorts/" + id,
             "https://www.youtube.com/embed/" + id,
             "https://www.youtube.com/v/" + id,
             "https://www.youtube-nocookie.com/embed/" + id,
             "https://www.youtube.com/watch?v=" + id + "&t=42s",
             "https://www.youtube.com/watch?app=desktop&v=" + id,
             "https://youtu.be/" + id + "?si=abc123",
             "HTTPS://WWW.YouTube.COM/watch?v=" + id,
             "  https://youtu.be/" + id + " \n",
         }) {
        const VideoAddress parsed = ParseVideoAddress(address);
        EXPECT_EQ(parsed.kind, Kind::YouTube) << address;
        EXPECT_EQ(parsed.youtubeId, id) << address;
        EXPECT_EQ(parsed.url, "") << address;
    }
}

TEST(VideoAddressTest, AnAllDigitIdStaysText) {
    EXPECT_EQ(ParseVideoAddress("https://youtu.be/00123456789").youtubeId, "00123456789");
}

TEST(VideoAddressTest, FilesByTheirExtension) {
    for (const auto& [address, mimeType] : std::vector<std::pair<std::string, std::string>>{
             { "https://cdn.example.com/tour.mp4", "video/mp4" },
             { "https://cdn.example.com/tour.webm", "video/webm" },
             { "https://cdn.example.com/tour.ogg", "video/ogg" },
             { "https://cdn.example.com/tour.ogv", "video/ogg" },
             { "https://cdn.example.com/deep/path/tour.MP4", "video/mp4" },
             { "https://cdn.example.com/tour.mp4?token=abc", "video/mp4" },
             { "https://cdn.example.com:8443/tour.mp4?a=1&b=2#t=10", "video/mp4" },
         }) {
        const VideoAddress parsed = ParseVideoAddress(address);
        EXPECT_EQ(parsed.kind, Kind::File) << address;
        EXPECT_EQ(parsed.url, address);
        EXPECT_EQ(parsed.mimeType, mimeType) << address;
        EXPECT_EQ(parsed.youtubeId, "") << address;
    }
}

TEST(VideoAddressTest, AFileAddressIsBuiltAgainFromItsParts) {
    for (const auto& [pasted, built] : std::vector<std::pair<std::string, std::string>>{
             { " HTTPS://CDN.Example.com:443/Tour.mp4 ", "https://cdn.example.com/Tour.mp4" },
             { "https://cdn.example.com/my tour.mp4", "https://cdn.example.com/my%20tour.mp4" },
             { "https://cdn.example.com/a%20b.mp4?sig=x%2Fy", "https://cdn.example.com/a%20b.mp4?sig=x%2Fy" },
             { "https://cdn.example.com/100%.mp4", "https://cdn.example.com/100%25.mp4" },
             { "https://cdn.example.com/a.mp4?q=\"><script>alert('1')</script>",
               "https://cdn.example.com/a.mp4?q=%22%3E%3Cscript%3Ealert(%271%27)%3C/script%3E" },
             { "https://cdn.example.com/caf\xC3\xA9.mp4", "https://cdn.example.com/caf%C3%A9.mp4" },
         }) {
        const VideoAddress parsed = ParseVideoAddress(pasted);
        EXPECT_EQ(parsed.kind, Kind::File) << pasted;
        EXPECT_EQ(parsed.url, built);
        // A stored address is checked again before it plays.
        EXPECT_EQ(ParseVideoAddress(parsed.url).url, built);
    }
}

TEST(VideoAddressTest, RefusesEverythingElse) {
    for (const std::string address : {
             "",
             "   ",
             "not a url",
             "https://",
             "https:///tour.mp4",
             "//cdn.example.com/tour.mp4",
             "cdn.example.com/tour.mp4",
             // http, which a page served over https wouldn't play anyway.
             "http://cdn.example.com/tour.mp4",
             "http://www.youtube.com/watch?v=dQw4w9WgXcQ",
             // Schemes that run or carry something.
             "javascript:alert(1)",
             "javascript:alert(1)//https://youtu.be/dQw4w9WgXcQ",
             "JavaScript://cdn.example.com/%0aalert(1)//tour.mp4",
             "data:text/html,<script>alert(1)</script>",
             "data:video/mp4;base64,AAAA",
             "blob:https://cdn.example.com/tour.mp4",
             "file:///etc/tour.mp4",
             // Pages, not videos.
             "https://example.com/watch-me",
             "https://vimeo.com/123456",
             "https://www.youtube.com/@someone",
             "https://www.youtube.com/results?search_query=yoga",
             "https://www.youtube.com/watch",
             "https://www.youtube.com/watch?v=",
             "https://cdn.example.com/photo.jpg",
             "https://cdn.example.com/tour.mp4/index.html",
             "https://cdn.example.com/page?file=tour.mp4",
         }) {
        EXPECT_EQ(ParseVideoAddress(address).kind, Kind::Invalid) << address;
    }
}

// The host is read, not searched for.
TEST(VideoAddressTest, RefusesHostsThatOnlyLookLikeYouTube) {
    for (const std::string address : {
             "https://evil.test/?x=youtube.com/watch?v=abc",
             "https://evil.test/youtu.be/dQw4w9WgXcQ",
             "https://evil.test/embed/dQw4w9WgXcQ",
             "https://youtube.com.evil.test/watch?v=dQw4w9WgXcQ",
             "https://notyoutube.com/watch?v=dQw4w9WgXcQ",
             "https://youtu.be.evil.test/dQw4w9WgXcQ",
             "https://y\xD0\xBEutube.com/watch?v=dQw4w9WgXcQ",
         }) {
        EXPECT_EQ(ParseVideoAddress(address).kind, Kind::Invalid) << address;
    }
}

TEST(VideoAddressTest, RefusesAUserNameInTheAddress) {
    for (const std::string address : {
             "https://www.youtube.com@evil.test/tour.mp4",
             "https://user:secret@cdn.example.com/tour.mp4",
             "https://youtube.com:443@evil.test/tour.mp4",
             "https://@cdn.example.com/tour.mp4",
         }) {
        EXPECT_EQ(ParseVideoAddress(address).kind, Kind::Invalid) << address;
    }
}

TEST(VideoAddressTest, RefusesMarkupAndEscapesInAnId) {
    for (const std::string address : {
             "https://youtu.be/../../evil",
             "https://www.youtube.com/watch?v=a.b.c.d.e.f",
             "https://www.youtube.com/watch?v=\"><script>alert(1)</script>",
             "https://youtu.be/dQw4w9\"onload=\"x",
             "https://www.youtube.com/embed/<img src=x onerror=alert(1)>",
             "https://www.youtube.com/watch?v=dQw4w9%2FgXcQ",
             "https://www.youtube.com/watch?v=dQw4 9WgXcQ",
             "https://youtu.be/short",
             "https://youtu.be/aaaaaaaaaaaaaaaaaaaaa",
         }) {
        EXPECT_EQ(ParseVideoAddress(address).kind, Kind::Invalid) << address;
    }
}

TEST(VideoAddressTest, RefusesWhatABrowserWouldRepair) {
    for (const std::string& address : std::vector<std::string>{
             "https:\\\\cdn.example.com\\tour.mp4",
             "https://cdn.example.com\\@evil.test/tour.mp4",
             "https://cdn.example.com/a/../tour.mp4",
             "https://cdn.example.com/%2e%2E/tour.mp4",
             "https://cdn.example.com/to\nur.mp4",
             std::string("https://cdn.example.com/to\0ur.mp4", 33),
             "https://cdn..example.com/tour.mp4",
             "https://.example.com/tour.mp4",
             "https://cdn.example.com./tour.mp4",
             "https://[::1]/tour.mp4",
             "https://cdn.example.com:/tour.mp4",
             "https://cdn.example.com:0/tour.mp4",
             "https://cdn.example.com:70000/tour.mp4",
             "https://cdn.example.com:80a/tour.mp4",
         }) {
        EXPECT_EQ(ParseVideoAddress(address).kind, Kind::Invalid) << address;
    }
}

TEST(VideoAddressTest, RefusesAnAddressTooLongToStoreAndReadAgain) {
    const std::string base = "https://cdn.example.com/";
    EXPECT_EQ(ParseVideoAddress(base + std::string(2000, 'a') + ".mp4").kind, Kind::File);
    EXPECT_EQ(ParseVideoAddress(base + std::string(2100, 'a') + ".mp4").kind, Kind::Invalid);
    // Short enough as pasted, three times as long once encoded.
    EXPECT_EQ(ParseVideoAddress(base + std::string(1000, '"') + ".mp4").kind, Kind::Invalid);
}

TEST(VideoAddressTest, YouTubeIds) {
    EXPECT_TRUE(IsYouTubeVideoId(kId));
    EXPECT_TRUE(IsYouTubeVideoId("a-b_c0"));
    for (const char* id : { "", "short", "aaaaaaaaaaaaaaaaaaaaa", "dQw4w9/gXcQ", "dQw4w9.gXcQ",
             "dQw4w9 gXcQ", "<script>", "dQw4w9WgXc\"" }) {
        EXPECT_FALSE(IsYouTubeVideoId(id)) << id;
    }
}

}  // namespace
}  // namespace Util
