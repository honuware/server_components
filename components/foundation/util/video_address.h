#pragma once

#include <string>
#include <string_view>

namespace Util {

// What a pasted video address turned out to be.
struct VideoAddress {
    enum class Kind {
        Invalid,  // refused
        YouTube,  // youtubeId is set
        File,     // url and mimeType are set
    };

    Kind kind = Kind::Invalid;
    std::string youtubeId;
    std::string url;
    std::string mimeType;
};

// Reads an address somebody pasted: a YouTube link in any of its usual shapes,
// or an https link to an .mp4, .webm, .ogg or .ogv file. Everything else is
// Invalid, because what this accepts ends up in an iframe or a <video> on a
// studio's own page.
//
// Only the video's ID is kept from a YouTube link, and a file's address is
// built again from its parsed parts, so nothing is ever passed through as it was
// typed. The rules are those of the web app's parseVideoUrl; where they differ
// this one is the stricter, refusing what a browser would quietly repair:
// a user name in the address, a backslash, a control character, "." and ".."
// path segments, and a host that isn't plain ASCII.
//
// The url of a File parses to itself, so a stored address can be checked again.
VideoAddress ParseVideoAddress(std::string_view pasted);

// Whether this could be a YouTube video's ID. Safe to put in an address: it
// holds nothing but letters, digits, '-' and '_'.
bool IsYouTubeVideoId(std::string_view id);

}  // namespace Util
