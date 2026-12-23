#include "business_logic/video/playback_resolver.h"

#include <string>

#include <gtest/gtest.h>

#include "sql_util/table_helpers/video_sources.h"
#include "sql_util/table_helpers/video_table_test_support.h"
#include "test/src/util/database_test_helper.h"

namespace Video {
namespace {

VideoSourceRecord Source(
    const std::string& provider, const std::string& externalRef, const std::string& mimeType = "") {
    VideoSourceRecord source;
    source.provider = provider;
    source.externalRef = externalRef;
    source.mimeType = mimeType;
    return source;
}

void ExpectNothingToPlay(const VideoSourceRecord& source) {
    const PlaybackDescriptor playback = PlaybackResolver::Resolve(source);
    EXPECT_EQ(playback.kind, "none") << source.externalRef;
    EXPECT_EQ(playback.youtubeId, "") << source.externalRef;
    EXPECT_EQ(playback.url, "") << source.externalRef;
    EXPECT_EQ(playback.mimeType, "") << source.externalRef;
    EXPECT_EQ(PlaybackResolver::SourceAddress(source), "") << source.externalRef;
}

TEST(PlaybackResolverTest, YouTubePlaysByItsId) {
    const VideoSourceRecord source = Source("youtube", "00123456789");
    const PlaybackDescriptor playback = PlaybackResolver::Resolve(source);
    EXPECT_EQ(playback.kind, "youtube");
    EXPECT_EQ(playback.youtubeId, "00123456789");
    EXPECT_EQ(playback.url, "");
    EXPECT_EQ(playback.mimeType, "");
    EXPECT_EQ(PlaybackResolver::SourceAddress(source), "https://www.youtube.com/watch?v=00123456789");
}

TEST(PlaybackResolverTest, AFilePlaysWithTheTypeOfItsAddress) {
    // The stored type is not believed: a page would put it in its markup.
    const VideoSourceRecord source =
        Source("file", "https://cdn.example.com/tour.webm?sig=1", "text/html");
    const PlaybackDescriptor playback = PlaybackResolver::Resolve(source);
    EXPECT_EQ(playback.kind, "file");
    EXPECT_EQ(playback.url, "https://cdn.example.com/tour.webm?sig=1");
    EXPECT_EQ(playback.mimeType, "video/webm");
    EXPECT_EQ(playback.youtubeId, "");
    EXPECT_EQ(PlaybackResolver::SourceAddress(source), "https://cdn.example.com/tour.webm?sig=1");
}

// Hostile or broken values that got into the table some other way.
TEST(PlaybackResolverTest, ABadAddressAlreadyInTheDatabaseIsNotPlayed) {
    for (const char* ref : {
             "", "short", "dQw4w9\"onload=\"x", "<script>alert(1)</script>", "../../evil",
             "javascript:alert(1)", "https://youtu.be/dQw4w9WgXcQ" }) {
        ExpectNothingToPlay(Source("youtube", ref));
    }
    for (const char* ref : {
             "", "javascript:alert(1)//tour.mp4", "data:video/mp4;base64,AAAA",
             "http://cdn.example.com/tour.mp4", "https://evil.test/page",
             "https://user@evil.test/tour.mp4", "https://youtu.be/dQw4w9WgXcQ" }) {
        ExpectNothingToPlay(Source("file", ref, "video/mp4"));
    }
}

TEST(PlaybackResolverTest, AKindOfSourceItCannotPlayYet) {
    ExpectNothingToPlay(Source("hls", "https://cdn.example.com/tour.m3u8"));
    ExpectNothingToPlay(Source("vimeo", "123456789"));
}

TEST(PlaybackResolverTest, AVideoPlaysItsPrimarySource) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("PlaybackPrimary", [&](Transaction& transaction) {
        TableHelpers::VideoSources sources(testDb.GetDatabaseHelper());
        const PlaybackResolver resolver(testDb.GetDatabaseHelper());
        const int64_t owner = VideoTest::AddPerson(transaction, testDb, "playback@example.com");
        const int64_t video = VideoTest::AddVideo(transaction, testDb, owner, "One");
        EXPECT_EQ(resolver.ResolveVideo(transaction, video).kind, "none");

        auto add = [&](const std::string& ref) {
            return sources.AddSource(transaction, {
                { "video_id", std::to_string(video) }, { "provider", "youtube" }, { "external_ref", ref } });
        };
        add("first-source");
        const int64_t second = add("second-source");
        const int64_t hostile = add("\"><script>");
        EXPECT_EQ(resolver.ResolveVideo(transaction, video).kind, "none");
        sources.SetPrimary(transaction, video, second);
        EXPECT_EQ(resolver.ResolveVideo(transaction, video).youtubeId, "second-source");
        sources.SetPrimary(transaction, video, hostile);
        EXPECT_EQ(resolver.ResolveVideo(transaction, video).kind, "none");
    });
}

}  // namespace
}  // namespace Video
