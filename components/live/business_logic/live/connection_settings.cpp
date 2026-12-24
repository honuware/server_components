#include "business_logic/live/connection_settings.h"

#include <utility>

#include "business_logic/live/live_settings.h"
#include "business_logic/live/relay_credentials.h"
#include "util/clock.h"

namespace Live {

std::vector<IceServer> IceServersFor(
    Transaction& transaction, Secrets::SecretsHelperPtr secrets, std::string_view who) {
    const LiveSettings settings(transaction, std::move(secrets));
    std::vector<IceServer> servers;
    const std::string stun = settings.StunUrl();
    if (!stun.empty()) {
        servers.push_back({ stun, "", "" });
    }
    const std::string relay = settings.RelayUrl();
    const std::string sharedSecret = settings.RelaySharedSecret();
    // Without the secret there's no password the relay would take.
    if (!relay.empty() && !sharedSecret.empty()) {
        const RelayCredentials made = MakeRelayCredentials(
            sharedSecret, who, Util::NowUs(), settings.RelayCredentialSeconds());
        servers.push_back({ relay, made.username, made.credential });
    }
    return servers;
}

}  // namespace Live
