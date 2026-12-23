#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "util/aws/aws_credentials.h"

namespace Aws {

// AWS Signature Version 4, in request headers: what proves to AWS that a request
// comes from the holder of `credentials`, without sending the secret key.
// https://docs.aws.amazon.com/IAM/latest/UserGuide/reference_sigv-create-signed-request.html

struct SigningInput {
    std::string method;  // "GET", "POST", ...
    // The full address the request goes to, path and query included, as it goes
    // on the wire.
    std::string url;
    // The headers to sign, in any order and case. A name given twice is signed
    // as one, its values joined in the order given. Host is taken from `url`
    // when it isn't here. Leave out anything a proxy may change on the way.
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    std::string region;   // "us-west-2"
    std::string service;  // "bedrock"
    // Microseconds since the Unix epoch. AWS refuses a request signed more than
    // a few minutes from its own time, so callers pass the REAL clock
    // (Util::SystemClockUs), never Util::NowUs(): under HONUWARE_TEST_CLOCK that
    // one can be months away.
    int64_t timeUs = 0;
};

struct SigningResult {
    // The headers to add to the request: Authorization, x-amz-date and, with
    // temporary credentials, x-amz-security-token.
    std::map<std::string, std::string> headers;
    // The steps on the way, for tests and for comparing with AWS's own error
    // messages. The canonical request holds the session token: never log it.
    std::string canonicalRequest;
    std::string stringToSign;
    std::string signature;
};

// Throws std::invalid_argument for a url with no scheme or host, and
// std::runtime_error when libsodium can't start.
SigningResult SignRequest(const SigningInput& input, const Credentials& credentials);

// Lower-case hex of the SHA-256 of `data`.
std::string Sha256Hex(std::string_view data);

}  // namespace Aws
