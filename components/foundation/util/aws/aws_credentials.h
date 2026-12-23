#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "util/env.h"
#include "util/http/http_client.h"

namespace Aws {

// Never log one of these, or any field but its expiry.
struct Credentials {
    std::string accessKeyId;
    std::string secretAccessKey;
    std::string sessionToken;  // empty for a long-lived key
    // Microseconds since the Unix epoch; std::nullopt for a long-lived key.
    // Also std::nullopt for a session token from the environment or the file,
    // which don't say when it expires.
    std::optional<int64_t> expiresAtUs;

    bool operator==(const Credentials&) const = default;
};

struct CredentialsResult {
    std::optional<Credentials> credentials;
    // Which source gave them: "environment variables", "shared credentials file",
    // "container credentials" or "EC2 instance metadata".
    std::string source;
    // When there are none: "no AWS credentials found", and why each source had
    // none. Safe to log.
    std::string error;
};

// Finds this machine's AWS credentials. The first source that has them wins:
//   1. AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY (and AWS_SESSION_TOKEN);
//   2. the shared credentials file (AWS_SHARED_CREDENTIALS_FILE, or
//      .aws/credentials in the home folder), for the profile AWS_PROFILE names,
//      or "default";
//   3. ECS container credentials (AWS_CONTAINER_CREDENTIALS_RELATIVE_URI, or
//      AWS_CONTAINER_CREDENTIALS_FULL_URI);
//   4. EC2 instance metadata, IMDSv2 only (AWS_EC2_METADATA_DISABLED=true skips
//      it).
//
// They're kept until five minutes before they expire. The credentials file doesn't
// say when that is, so keys from it are read again at each Get(): once someone puts
// new ones there, the next request is signed with them. Safe to share between
// threads: one looks them up while the others wait for its answer. A refresh that
// fails keeps the old ones while they still work.
class CredentialChain {
public:
    // What a test replaces. One left empty gets the real thing.
    struct Hooks {
        Util::EnvironmentReader environment;
        // The file's text; std::nullopt when it can't be read.
        std::function<std::optional<std::string>(const std::string& path)> readFile;
        // The real clock: AWS's expiry times are real ones (Util::SystemClockUs).
        std::function<int64_t()> nowUs;
    };

    explicit CredentialChain(Http::HttpClientPtr http);
    CredentialChain(Http::HttpClientPtr http, Hooks hooks);
    CredentialChain(const CredentialChain&) = delete;
    CredentialChain& operator=(const CredentialChain&) = delete;

    // Never throws.
    CredentialsResult Get();

private:
    // Each returns the credentials, or throws std::runtime_error saying why it
    // has none, with nothing secret in the message.
    Credentials FromEnvironment() const;
    Credentials FromFile() const;
    Credentials FromContainer();
    Credentials FromInstance();

    CredentialsResult Find();
    // Takes the file's keys if they changed; keeps the current ones if it can't be
    // read. Never throws.
    void ReadFileAgain();
    // The metadata service's answer to GET `path`, with a token it accepts.
    Http::HttpResponse GetMetadata(const std::string& path);
    void RefreshMetadataToken();
    Http::HttpResponse ExecuteLocal(Http::HttpRequest request);

    Http::HttpClientPtr http_;
    Hooks hooks_;

    std::mutex mutex_;  // held for a whole lookup; guards everything below
    CredentialsResult cached_;
    std::string metadataToken_;
    int64_t metadataTokenExpiresAtUs_ = 0;
};

}  // namespace Aws
