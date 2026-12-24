#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

// What a site can set about live sessions, in config_secrets. Without a row the
// default holds, and so it does when a value can't be read.
namespace Live {

// How many guests may be invited or on stage at once: 2, and never more than 4,
// because the host's computer sends its picture to each guest separately.
inline constexpr std::string_view kStageLimitSetting = "live_stage_limit";
inline constexpr int64_t kDefaultStageLimit = 2;
inline constexpr int64_t kMaxStageLimit = 4;

// What somebody agrees to before they can ask to join, in the site's own words.
inline constexpr std::string_view kConsentTextSetting = "live_consent_text";
inline constexpr std::string_view kDefaultConsentText =
    "If you join, your picture and your voice are shown live to everyone watching. "
    "The session is recorded, and the recording may be published.";

// "false", "off", "no" or "0" stops asking guests to confirm they are 18 or older.
inline constexpr std::string_view kConfirmAdultSetting = "live_guests_confirm_adult";

// The server that tells a browser its own public address: "stun:host:port", or
// "off". It sees that somebody is connecting, never what they send.
inline constexpr std::string_view kStunUrlSetting = "live_stun_url";
inline constexpr std::string_view kDefaultStunUrl = "stun:stun.l.google.com:19302";

// A relay (a coturn server, say) for guests whose network blocks direct
// connections: "turn:host:port" or "turns:host:port", and the secret it shares
// with this server. Off until both are set. The secret never leaves the server:
// a guest gets a name and password made from it, which expire
// (relay_credentials.h).
inline constexpr std::string_view kRelayUrlSetting = "live_relay_url";
inline constexpr std::string_view kRelaySharedSecretSetting = "live_relay_shared_secret";
inline constexpr std::string_view kRelayCredentialSecondsSetting = "live_relay_credential_seconds";
inline constexpr int64_t kDefaultRelayCredentialSeconds = 6 * 60 * 60;
inline constexpr int64_t kMinRelayCredentialSeconds = 10 * 60;
inline constexpr int64_t kMaxRelayCredentialSeconds = 24 * 60 * 60;

class LiveSettings {
public:
    LiveSettings(Transaction& transaction, Secrets::SecretsHelperPtr secrets);

    int64_t StageLimit() const;
    std::string ConsentText() const;
    // Changes whenever the text does, so what somebody agreed to can't be mistaken
    // for a later wording.
    std::string ConsentVersion() const;
    bool AsksGuestsToConfirmAdult() const;
    // "" when it's off, or isn't a STUN address.
    std::string StunUrl() const;
    // "" when there's no relay, or it isn't a TURN address.
    std::string RelayUrl() const;
    std::string RelaySharedSecret() const;
    int64_t RelayCredentialSeconds() const;

private:
    std::string Text(std::string_view name) const;
    // Kept inside the two limits.
    int64_t Number(std::string_view name, int64_t fallback, int64_t least, int64_t most) const;

    Transaction& transaction_;
    Secrets::SecretsHelperPtr secrets_;
};

}  // namespace Live
