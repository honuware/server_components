#include "util/aws/aws_credentials.h"

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "util/clock.h"
#include "util/json_value.h"
#include "util/logging.h"

namespace Aws {

namespace {

constexpr int64_t kSecondUs = 1000000;
constexpr int64_t kRefreshBeforeExpiryUs = 5 * 60 * kSecondUs;
constexpr int64_t kMetadataTokenSeconds = 6 * 60 * 60;
// These addresses are on the machine or its host. When nothing is there, the
// answer must be "no credentials" within a second, not after curl's 300.
constexpr long kLocalTimeoutMilliseconds = 1000;
constexpr size_t kMaxLocalResponseBytes = 64 * 1024;

constexpr const char* kFileSource = "shared credentials file";
constexpr const char* kMetadataAddress = "http://169.254.169.254";
constexpr const char* kContainerAddress = "http://169.254.170.2";
constexpr const char* kInstanceRolePath = "/latest/meta-data/iam/security-credentials/";

std::optional<std::string> ReadWholeFile(const std::string& path) {
    std::ifstream file(path, std::ios::in | std::ios::binary);
    if (!file.is_open()) return std::nullopt;
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

std::string Trim(std::string_view text) {
    const size_t start = text.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) return "";
    return std::string(text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1));
}

// One profile of the shared credentials file, an INI file. std::nullopt when it
// has no such profile.
std::optional<Credentials> ProfileFrom(const std::string& text, const std::string& profile) {
    std::istringstream lines(text);
    std::string line;
    bool inProfile = false;
    bool found = false;
    Credentials credentials;
    while (std::getline(lines, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            inProfile = line.back() == ']' && Trim(line.substr(1, line.size() - 2)) == profile;
            found = found || inProfile;
            continue;
        }
        const size_t equals = line.find('=');
        if (!inProfile || equals == std::string::npos) continue;
        const std::string name = Trim(line.substr(0, equals));
        const std::string value = Trim(line.substr(equals + 1));
        if (name == "aws_access_key_id") credentials.accessKeyId = value;
        if (name == "aws_secret_access_key") credentials.secretAccessKey = value;
        if (name == "aws_session_token") credentials.sessionToken = value;
    }
    if (!found) return std::nullopt;
    return credentials;
}

std::string StringOf(const Json::Value& json, std::string_view key) {
    const Json::Value* child = nullptr;
    if (!json.HasChild(key, &child) || !child->Is<std::string>()) return "";
    return child->Get<std::string>();
}

// The JSON the container and instance endpoints both answer with.
Credentials ParseTemporaryCredentials(const std::string& body) {
    Json::Value json;
    try {
        json = Json::Value::FromText(body);
    } catch (const std::exception&) {
        throw std::runtime_error("its answer isn't JSON");
    }
    Credentials credentials;
    credentials.accessKeyId = StringOf(json, "AccessKeyId");
    credentials.secretAccessKey = StringOf(json, "SecretAccessKey");
    credentials.sessionToken = StringOf(json, "Token");
    credentials.expiresAtUs = Util::ParseIso8601Us(StringOf(json, "Expiration"));
    if (credentials.accessKeyId.empty() || credentials.secretAccessKey.empty()
        || credentials.sessionToken.empty() || !credentials.expiresAtUs) {
        throw std::runtime_error("its answer is missing a key, a token or an expiry time");
    }
    return credentials;
}

void RequireOk(const Http::HttpResponse& response) {
    if (response.statusCode != 200) {
        throw std::runtime_error("it answered HTTP " + std::to_string(response.statusCode));
    }
}

// The authorization token goes to this address, so only to https, this machine,
// or the two addresses ECS and EKS use, as the AWS SDKs do.
bool IsAllowedContainerUri(const std::string& uri) {
    if (uri.starts_with("https://")) return true;
    constexpr std::string_view kScheme = "http://";
    if (!uri.starts_with(kScheme)) return false;
    std::string host = uri.substr(kScheme.size());
    host = host.substr(0, host.find_first_of("/?#"));
    // "user@host" goes to the second part, whatever the first says.
    if (host.find('@') != std::string::npos) return false;
    host = host.substr(0, host.find(':'));
    return host == "localhost" || host == "127.0.0.1" || host == "169.254.170.2"
        || host == "169.254.170.23";
}

}  // namespace

CredentialChain::CredentialChain(Http::HttpClientPtr http)
    : CredentialChain(std::move(http), Hooks{}) {}

CredentialChain::CredentialChain(Http::HttpClientPtr http, Hooks hooks)
    : http_(std::move(http)), hooks_(std::move(hooks)) {
    if (!hooks_.environment) hooks_.environment = Util::ProcessEnvironment();
    if (!hooks_.readFile) hooks_.readFile = ReadWholeFile;
    if (!hooks_.nowUs) hooks_.nowUs = Util::SystemClockUs;
}

CredentialsResult CredentialChain::Get() {
    std::lock_guard<std::mutex> lock(mutex_);
    const int64_t now = hooks_.nowUs();
    const bool haveCurrent = cached_.credentials.has_value();
    if (haveCurrent && cached_.source == kFileSource) {
        ReadFileAgain();
        return cached_;
    }
    const std::optional<int64_t> currentExpiry =
        haveCurrent ? cached_.credentials->expiresAtUs : std::nullopt;
    if (haveCurrent && (!currentExpiry || now < *currentExpiry - kRefreshBeforeExpiryUs)) {
        return cached_;
    }

    CredentialsResult found = Find();
    if (found.credentials) {
        const std::optional<int64_t>& expiry = found.credentials->expiresAtUs;
        LogInfo() << "[aws_credentials] event=found source=\"" << found.source
                  << "\" expires_at="
                  << (expiry ? std::to_string(*expiry / kSecondUs) : std::string("never"))
                  << "\n";
        cached_ = found;
        return cached_;
    }
    if (haveCurrent && now < *currentExpiry) {
        LogWarning() << "[aws_credentials] event=refresh_failed keeping_current=true "
                     << found.error << "\n";
        return cached_;
    }
    LogWarning() << "[aws_credentials] event=not_found " << found.error << "\n";
    cached_ = {};
    return found;
}

// Only the file: while it's being rewritten, another source may hold keys for
// something else.
void CredentialChain::ReadFileAgain() {
    try {
        const Credentials read = FromFile();
        if (read == *cached_.credentials) return;
        cached_.credentials = read;
        LogInfo() << "[aws_credentials] event=changed source=\"" << kFileSource << "\"\n";
    } catch (const std::exception& error) {
        LogWarning() << "[aws_credentials] event=refresh_failed keeping_current=true "
                     << kFileSource << ": " << error.what() << "\n";
    }
}

CredentialsResult CredentialChain::Find() {
    using Read = std::function<Credentials()>;
    const std::pair<const char*, Read> sources[] = {
        {"environment variables", [this] { return FromEnvironment(); }},
        {kFileSource, [this] { return FromFile(); }},
        {"container credentials", [this] { return FromContainer(); }},
        {"EC2 instance metadata", [this] { return FromInstance(); }},
    };
    CredentialsResult result;
    std::string reasons;
    for (const auto& [source, read] : sources) {
        try {
            result.credentials = read();
            result.source = source;
            return result;
        } catch (const std::exception& error) {
            if (!reasons.empty()) reasons += "; ";
            reasons += std::string(source) + ": " + error.what();
        }
    }
    result.error = "no AWS credentials found (" + reasons + ")";
    return result;
}

Credentials CredentialChain::FromEnvironment() const {
    Credentials credentials;
    credentials.accessKeyId = hooks_.environment("AWS_ACCESS_KEY_ID").value_or("");
    credentials.secretAccessKey = hooks_.environment("AWS_SECRET_ACCESS_KEY").value_or("");
    credentials.sessionToken = hooks_.environment("AWS_SESSION_TOKEN").value_or("");
    if (credentials.accessKeyId.empty() || credentials.secretAccessKey.empty()) {
        throw std::runtime_error("AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY aren't both set");
    }
    return credentials;
}

Credentials CredentialChain::FromFile() const {
    std::string path;
    if (auto named = hooks_.environment("AWS_SHARED_CREDENTIALS_FILE")) {
        path = *named;
    } else {
        std::optional<std::string> home = hooks_.environment("HOME");
        if (!home) home = hooks_.environment("USERPROFILE");
        if (!home) throw std::runtime_error("no home folder to look in");
        path = *home + "/.aws/credentials";
    }
    const std::optional<std::string> text = hooks_.readFile(path);
    if (!text) throw std::runtime_error("can't read " + path);
    const std::string profile = hooks_.environment("AWS_PROFILE").value_or("default");
    const std::optional<Credentials> credentials = ProfileFrom(*text, profile);
    if (!credentials) {
        throw std::runtime_error(path + " has no profile '" + profile + "'");
    }
    if (credentials->accessKeyId.empty() || credentials->secretAccessKey.empty()) {
        throw std::runtime_error("profile '" + profile + "' in " + path + " has no key pair");
    }
    return *credentials;
}

Http::HttpResponse CredentialChain::ExecuteLocal(Http::HttpRequest request) {
    request.timeoutMilliseconds = kLocalTimeoutMilliseconds;
    request.connectTimeoutMilliseconds = kLocalTimeoutMilliseconds;
    request.maxResponseBytes = kMaxLocalResponseBytes;
    // webOnly stays off: these addresses are link-local, which it refuses.
    return http_->Execute(request);
}

Credentials CredentialChain::FromContainer() {
    Http::HttpRequest request;
    request.method = "GET";
    if (auto relative = hooks_.environment("AWS_CONTAINER_CREDENTIALS_RELATIVE_URI")) {
        // Without the slash, "@elsewhere/" would send the request there.
        if (!relative->starts_with('/')) {
            throw std::runtime_error(
                "AWS_CONTAINER_CREDENTIALS_RELATIVE_URI doesn't start with /");
        }
        request.url = kContainerAddress + *relative;
    } else if (auto full = hooks_.environment("AWS_CONTAINER_CREDENTIALS_FULL_URI")) {
        if (!IsAllowedContainerUri(*full)) {
            throw std::runtime_error(
                "AWS_CONTAINER_CREDENTIALS_FULL_URI is neither https nor a local address");
        }
        request.url = *full;
    } else {
        throw std::runtime_error("not in a container that gives any");
    }
    if (auto tokenFile = hooks_.environment("AWS_CONTAINER_AUTHORIZATION_TOKEN_FILE")) {
        const std::optional<std::string> token = hooks_.readFile(*tokenFile);
        if (!token) {
            throw std::runtime_error("can't read AWS_CONTAINER_AUTHORIZATION_TOKEN_FILE");
        }
        request.headers["Authorization"] = Trim(*token);
    } else if (auto token = hooks_.environment("AWS_CONTAINER_AUTHORIZATION_TOKEN")) {
        request.headers["Authorization"] = Trim(*token);
    }
    const Http::HttpResponse response = ExecuteLocal(request);
    RequireOk(response);
    return ParseTemporaryCredentials(response.body);
}

void CredentialChain::RefreshMetadataToken() {
    metadataToken_.clear();
    Http::HttpRequest request;
    request.method = "PUT";
    request.url = std::string(kMetadataAddress) + "/latest/api/token";
    request.headers["X-aws-ec2-metadata-token-ttl-seconds"] =
        std::to_string(kMetadataTokenSeconds);
    const int64_t askedAtUs = hooks_.nowUs();
    const Http::HttpResponse response = ExecuteLocal(request);
    RequireOk(response);
    metadataToken_ = Trim(response.body);
    metadataTokenExpiresAtUs_ = askedAtUs + kMetadataTokenSeconds * kSecondUs;
}

Http::HttpResponse CredentialChain::GetMetadata(const std::string& path) {
    const bool hadToken =
        !metadataToken_.empty() && hooks_.nowUs() < metadataTokenExpiresAtUs_;
    if (!hadToken) RefreshMetadataToken();
    Http::HttpRequest request;
    request.method = "GET";
    request.url = kMetadataAddress + path;
    request.headers["X-aws-ec2-metadata-token"] = metadataToken_;
    Http::HttpResponse response = ExecuteLocal(request);
    if (response.statusCode == 401 && hadToken) {
        // The service gave the token up early (the instance was stopped, say).
        RefreshMetadataToken();
        request.headers["X-aws-ec2-metadata-token"] = metadataToken_;
        response = ExecuteLocal(request);
    }
    return response;
}

Credentials CredentialChain::FromInstance() {
    if (hooks_.environment("AWS_EC2_METADATA_DISABLED").value_or("") == "true") {
        throw std::runtime_error("turned off by AWS_EC2_METADATA_DISABLED");
    }
    const Http::HttpResponse roles = GetMetadata(kInstanceRolePath);
    const std::string role = Trim(roles.body.substr(0, roles.body.find('\n')));
    if (roles.statusCode == 404 || (roles.statusCode == 200 && role.empty())) {
        throw std::runtime_error("this instance has no role");
    }
    RequireOk(roles);
    const Http::HttpResponse response = GetMetadata(kInstanceRolePath + role);
    RequireOk(response);
    return ParseTemporaryCredentials(response.body);
}

}  // namespace Aws
