#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "sql_util/database_access/transaction.h"
#include "util/secrets/secrets_helper.h"

namespace Live {

// One entry of the `iceServers` a browser's RTCPeerConnection takes.
struct IceServer {
    std::string url;
    std::string username;    // "" for a STUN server
    std::string credential;  // likewise
};

// The servers that help a guest and the host find each other: the STUN server, and
// the relay when the site has one, with a name and password made for `who` that
// expire. Only for somebody who may use the mailbox.
std::vector<IceServer> IceServersFor(
    Transaction& transaction, Secrets::SecretsHelperPtr secrets, std::string_view who);

}  // namespace Live
