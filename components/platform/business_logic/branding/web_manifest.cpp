#include "business_logic/branding/web_manifest.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <iterator>
#include <string>

namespace Branding {

namespace {

constexpr std::size_t kShortNameLimit = 12;
constexpr std::string_view kSiteAssetPrefix = "/api/site_asset/";

std::string ThemeValue(const Json::Value& siteInfo, std::string_view cssVariable) {
    const Json::Value* theme = nullptr;
    if (!siteInfo.HasChild("theme", &theme) || !theme->Is<Json::JsonObject>()) {
        return std::string();
    }
    const Json::Value* value = nullptr;
    if (!theme->HasChild(cssVariable, &value) || !value->Is<std::string>()) {
        return std::string();
    }
    return value->Get<std::string>();
}

std::string StringField(const Json::Value& siteInfo, std::string_view key) {
    const Json::Value* value = nullptr;
    if (!siteInfo.HasChild(key, &value) || !value->Is<std::string>()) {
        return std::string();
    }
    return value->Get<std::string>();
}

// A theme value we'd put in a manifest: a colour we can read, written one way.
std::string NormalizedColor(const std::string& text) {
    std::optional<ImageResize::RgbColor> color = ParseHexColor(text);
    if (!color) {
        return std::string();
    }
    static const char* kHex = "0123456789abcdef";
    std::string out = "#";
    for (unsigned char channel : {color->red, color->green, color->blue}) {
        out.push_back(kHex[channel >> 4]);
        out.push_back(kHex[channel & 0x0F]);
    }
    return out;
}

int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace

bool IsManifestIconSize(int size) {
    return std::find(std::begin(kManifestIconSizes), std::end(kManifestIconSizes), size) !=
           std::end(kManifestIconSizes);
}

std::string ManifestShortName(std::string_view name) {
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.front()))) {
        name.remove_prefix(1);
    }
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) {
        name.remove_suffix(1);
    }
    // The limit is in characters, not bytes: a UTF-8 continuation byte
    // (10xxxxxx) belongs to the character before it. `byteEnd` is where the
    // limit-th character ends, or npos when the name has no more than that.
    const auto isContinuation = [&](std::size_t i) {
        return (static_cast<unsigned char>(name[i]) & 0xC0) == 0x80;
    };
    std::size_t characters = 0;
    std::size_t byteEnd = std::string_view::npos;
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (isContinuation(i)) {
            continue;
        }
        if (characters == kShortNameLimit) {
            byteEnd = i;
            break;
        }
        ++characters;
    }
    if (byteEnd == std::string_view::npos) {
        return std::string(name);
    }
    // A first word that fits within the limit (a space is one byte, so its
    // byte position is below byteEnd exactly when the word is short enough).
    const std::size_t firstSpace = name.find_first_of(" \t");
    if (firstSpace != std::string_view::npos && firstSpace > 0 && firstSpace <= byteEnd) {
        return std::string(name.substr(0, firstSpace));
    }
    return std::string(name.substr(0, byteEnd));
}

std::optional<ImageResize::RgbColor> ParseHexColor(std::string_view text) {
    if (text.empty() || text.front() != '#') {
        return std::nullopt;
    }
    text.remove_prefix(1);
    if (text.size() != 3 && text.size() != 6) {
        return std::nullopt;
    }
    int digits[6];
    for (std::size_t i = 0; i < text.size(); ++i) {
        digits[i] = HexDigit(text[i]);
        if (digits[i] < 0) {
            return std::nullopt;
        }
    }
    ImageResize::RgbColor color;
    if (text.size() == 3) {
        color.red = static_cast<unsigned char>(digits[0] * 17);
        color.green = static_cast<unsigned char>(digits[1] * 17);
        color.blue = static_cast<unsigned char>(digits[2] * 17);
    } else {
        color.red = static_cast<unsigned char>(digits[0] * 16 + digits[1]);
        color.green = static_cast<unsigned char>(digits[2] * 16 + digits[3]);
        color.blue = static_cast<unsigned char>(digits[4] * 16 + digits[5]);
    }
    return color;
}

WebManifestInput ManifestInputFromSiteInfo(const Json::Value& siteInfo) {
    WebManifestInput input;
    input.name = StringField(siteInfo, "display_name");
    input.themeColor = NormalizedColor(ThemeValue(siteInfo, "--theme-inverse-surface"));
    if (input.themeColor.empty()) {
        input.themeColor = NormalizedColor(ThemeValue(siteInfo, "--theme-primary"));
    }
    input.backgroundColor = NormalizedColor(ThemeValue(siteInfo, "--theme-background"));
    return input;
}

std::string LogoAssetNameFromSiteInfo(const Json::Value& siteInfo) {
    std::string logo = StringField(siteInfo, "logo_url");
    if (logo.compare(0, kSiteAssetPrefix.size(), kSiteAssetPrefix) != 0) {
        return std::string();
    }
    logo.erase(0, kSiteAssetPrefix.size());
    // The name is a plain filename; a query or a deeper path isn't ours.
    if (logo.empty() || logo.find_first_of("/?#") != std::string::npos) {
        return std::string();
    }
    return logo;
}

bool CanMakeIconFromImageType(std::string_view imageType) {
    return imageType == "png" || imageType == "jpeg";
}

ImageResize::RgbColor IconBackgroundFromSiteInfo(const Json::Value& siteInfo) {
    return ParseHexColor(ThemeValue(siteInfo, "--theme-background"))
        .value_or(kDefaultIconBackground);
}

Json::Value BuildWebManifest(const WebManifestInput& input) {
    Json::JsonObject manifest{
        {"name", Json::Value(input.name)},
        {"short_name", Json::Value(ManifestShortName(input.name))},
        {"start_url", Json::Value("/")},
        {"display", Json::Value("standalone")},
    };
    if (!input.themeColor.empty()) {
        manifest["theme_color"] = Json::Value(input.themeColor);
    }
    if (!input.backgroundColor.empty()) {
        manifest["background_color"] = Json::Value(input.backgroundColor);
    }
    Json::JsonArray icons;
    if (input.hasIcons) {
        for (int size : kManifestIconSizes) {
            const std::string sizes = std::to_string(size) + "x" + std::to_string(size);
            icons.push_back(Json::Value(Json::JsonObject{
                {"src", Json::Value("/api/site_icon/" + std::to_string(size))},
                {"sizes", Json::Value(sizes)},
                {"type", Json::Value("image/png")},
                {"purpose", Json::Value("any")},
            }));
        }
    }
    manifest["icons"] = Json::Value(icons);
    return Json::Value(manifest);
}

}  // namespace Branding
