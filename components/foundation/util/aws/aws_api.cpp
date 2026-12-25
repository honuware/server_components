#include "aws_api.h"

#include <random>
#include <set>
#include <thread>

#include <pugixml.hpp>

#include "util/aws/aws_signature.h"
#include "util/clock.h"
#include "util/logging.h"
#include "util/types.h"

namespace Aws {
namespace {

using std::chrono::milliseconds;

constexpr int kAttempts = 4;
constexpr milliseconds kFirstWait{500};  // doubled for each one after it
constexpr long kConnectTimeoutMilliseconds = 5000;
constexpr long kTimeoutMilliseconds = 20000;
constexpr size_t kMaxResponseBytes = 8 * 1024 * 1024;
constexpr size_t kMaxErrorLength = 500;

double RandomFraction() {
    thread_local std::mt19937 generator{std::random_device{}()};
    return std::uniform_real_distribution<double>(0.0, 1.0)(generator);
}

std::string WithoutSecrets(std::string text, const Credentials& credentials) {
    for (const std::string& secret : {credentials.secretAccessKey, credentials.sessionToken,
             credentials.accessKeyId}) {
        if (secret.empty()) continue;
        for (size_t at = 0; (at = text.find(secret, at)) != std::string::npos;) {
            text.replace(at, secret.size(), "[removed]");
        }
    }
    return text;
}

struct ServiceError {
    std::string code;
    std::string message;
};

// <ErrorResponse><Error><Code/><Message/></Error></ErrorResponse> from both, or
// <InvalidChangeBatch><Messages><Message/>...</Messages></InvalidChangeBatch> from
// Route 53.
ServiceError ReadError(const std::string& body) {
    pugi::xml_document document;
    ServiceError error;
    if (!document.load_buffer(body.data(), body.size())) {
        return error;
    }
    const pugi::xml_node root = document.document_element();
    if (const pugi::xml_node inner = root.child("Error")) {
        error.code = inner.child_value("Code");
        error.message = inner.child_value("Message");
        return error;
    }
    error.code = root.name();
    error.message = root.child_value("Message");
    for (const pugi::xml_node& message : root.child("Messages").children("Message")) {
        error.message += (error.message.empty() ? "" : " ") + std::string(message.child_value());
    }
    return error;
}

AwsError::Kind KindOf(int status, const std::string& code) {
    // By code first: Route 53 throttles with a 400.
    static const std::set<std::string> unavailable = {"Throttling", "ThrottlingException",
        "TooManyRequestsException", "RequestLimitExceeded", "ServiceUnavailable",
        "InternalFailure", "InternalError"};
    static const std::set<std::string> stale = {
        "PreconditionFailed", "InvalidIfMatchVersion", "PriorRequestNotComplete"};
    static const std::set<std::string> exists = {
        "EntityAlreadyExists", "HostedZoneAlreadyExists"};
    if (unavailable.count(code) || status == 429 || status >= 500) {
        return AwsError::Kind::Unavailable;
    }
    if (stale.count(code) || status == 412) return AwsError::Kind::Stale;
    if (exists.count(code)) return AwsError::Kind::AlreadyExists;
    if (status == 404) return AwsError::Kind::NotFound;
    return AwsError::Kind::Refused;
}

// Nothing the service sends can add a line to the log, or much to one.
std::string ForLog(std::string_view text) {
    std::string safe;
    for (char c : text.substr(0, 100)) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_';
        safe += plain ? c : '?';
    }
    return safe;
}

}  // namespace

std::string HeaderOf(const Http::HttpResponse& response, std::string_view lowerCaseName) {
    for (const auto& [name, value] : response.headers) {
        if (StringToLower(name) == lowerCaseName) {
            return value;
        }
    }
    return "";
}

AwsApi::AwsApi(ServiceAddress address, Http::HttpClientPtr http,
    std::shared_ptr<CredentialChain> credentials, Hooks hooks)
    : address_(std::move(address)), http_(std::move(http)),
      credentials_(std::move(credentials)), hooks_(std::move(hooks)) {
    if (!hooks_.sleep) hooks_.sleep = [](milliseconds wait) { std::this_thread::sleep_for(wait); };
    if (!hooks_.systemNowUs) hooks_.systemNowUs = Util::SystemClockUs;
    if (!hooks_.random) hooks_.random = RandomFraction;
}

Http::HttpResponse AwsApi::Call(const std::string& method, const std::string& path,
    const std::string& body, const std::map<std::string, std::string>& headers) {
    milliseconds wait = kFirstWait;
    for (int attempt = 1;; ++attempt) {
        try {
            return CallOnce(method, path, body, headers);
        } catch (const AwsError& error) {
            LogWarning() << "[aws] event=call_failed service=" << address_.service
                         << " method=" << method << " attempt=" << attempt
                         << " status=" << error.StatusCode()
                         << " code=" << ForLog(error.Code()) << "\n";
            if (error.GetKind() != AwsError::Kind::Unavailable || attempt == kAttempts) {
                throw;
            }
        }
        hooks_.sleep(wait + milliseconds(static_cast<int64_t>(
            static_cast<double>(wait.count()) * hooks_.random() / 2)));
        wait *= 2;
    }
}

Http::HttpResponse AwsApi::CallOnce(const std::string& method, const std::string& path,
    const std::string& body, const std::map<std::string, std::string>& headers) {
    const CredentialsResult found = credentials_->Get();
    if (!found.credentials) {
        throw AwsError(AwsError::Kind::Unavailable, 0, "NoCredentials", found.error);
    }
    Http::HttpRequest request;
    request.method = method;
    request.url = "https://" + address_.host + path;
    request.body = body;
    request.headers = headers;
    if (!body.empty()) {
        request.headers["content-type"] = "application/xml";
    }
    request.connectTimeoutMilliseconds = kConnectTimeoutMilliseconds;
    request.timeoutMilliseconds = kTimeoutMilliseconds;
    request.maxResponseBytes = kMaxResponseBytes;
    request.webOnly = true;

    SigningInput input;
    input.method = method;
    input.url = request.url;
    input.headers = {request.headers.begin(), request.headers.end()};
    input.body = body;
    input.region = address_.region;
    input.service = address_.service;
    input.timeUs = hooks_.systemNowUs();
    for (const auto& [name, value] : SignRequest(input, *found.credentials).headers) {
        request.headers[name] = value;
    }

    Http::HttpResponse response;
    try {
        response = http_->Execute(request);
    } catch (const std::exception& error) {
        throw AwsError(AwsError::Kind::Unavailable, 0, "ConnectionFailed",
            "Couldn't reach " + address_.host + ": " +
                WithoutSecrets(error.what(), *found.credentials));
    }
    if (response.statusCode >= 200 && response.statusCode < 300) {
        return response;
    }
    ServiceError error = ReadError(response.body);
    if (error.message.empty()) {
        error.message = address_.host + " answered " + std::to_string(response.statusCode) +
            (error.code.empty() ? "" : " " + error.code);
    }
    // AWS answers a bad signature with the whole canonical request, session token
    // included.
    throw AwsError(KindOf(response.statusCode, error.code), response.statusCode, error.code,
        WithoutSecrets(error.message, *found.credentials).substr(0, kMaxErrorLength));
}

}  // namespace Aws
