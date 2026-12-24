#include "business_logic/live/live_settings.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <stdexcept>

#include "business_logic/auth/auth_helper.h"
#include "business_logic/video/text_rules.h"

namespace Live {

namespace {

bool StartsWithOneOf(const std::string& text, std::string_view one, std::string_view other) {
    return text.rfind(one, 0) == 0 || text.rfind(other, 0) == 0;
}

}  // namespace

LiveSettings::LiveSettings(Transaction& transaction, Secrets::SecretsHelperPtr secrets)
    : transaction_(transaction), secrets_(std::move(secrets)) {}

std::string LiveSettings::Text(std::string_view name) const {
    return secrets_ ? Video::Trimmed(secrets_->LookupSecret(transaction_, name)) : std::string();
}

int64_t LiveSettings::Number(
    std::string_view name, int64_t fallback, int64_t least, int64_t most) const {
    try {
        return std::clamp<int64_t>(std::stoll(Text(name)), least, most);
    } catch (const std::logic_error&) {
        return fallback;
    }
}

int64_t LiveSettings::StageLimit() const {
    return Number(kStageLimitSetting, kDefaultStageLimit, 1, kMaxStageLimit);
}

std::string LiveSettings::ConsentText() const {
    const std::string text = Text(kConsentTextSetting);
    return text.empty() ? std::string(kDefaultConsentText) : text;
}

std::string LiveSettings::ConsentVersion() const {
    const std::string text = ConsentText();
    const std::byte* bytes = reinterpret_cast<const std::byte*>(text.data());
    return Auth::AuthHelper().HashBinary(Blob(bytes, bytes + text.size())).substr(0, 16);
}

bool LiveSettings::AsksGuestsToConfirmAdult() const {
    std::string text = Text(kConfirmAdultSetting);
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text != "false" && text != "off" && text != "no" && text != "0";
}

std::string LiveSettings::StunUrl() const {
    const std::string text = Text(kStunUrlSetting);
    if (text.empty()) {
        return std::string(kDefaultStunUrl);
    }
    return StartsWithOneOf(text, "stun:", "stuns:") ? text : std::string();
}

std::string LiveSettings::RelayUrl() const {
    const std::string text = Text(kRelayUrlSetting);
    return StartsWithOneOf(text, "turn:", "turns:") ? text : std::string();
}

std::string LiveSettings::RelaySharedSecret() const {
    return Text(kRelaySharedSecretSetting);
}

int64_t LiveSettings::RelayCredentialSeconds() const {
    return Number(kRelayCredentialSecondsSetting, kDefaultRelayCredentialSeconds,
        kMinRelayCredentialSeconds, kMaxRelayCredentialSeconds);
}

}  // namespace Live
