#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "util/aws/aws_credentials.h"
#include "util/http/http_client.h"

namespace Aws {

// What an AWS service answered instead of doing what it was asked. what() is AWS's
// own message, with no credential in it: safe to log and to show an operator.
class AwsError : public std::runtime_error {
public:
    enum class Kind {
        NotFound,       // the thing asked about isn't there
        AlreadyExists,  // the thing to make is there already
        Stale,          // it changed since it was read, or another change is running
        Refused,        // asking again gets the same answer
        Unavailable,    // throttled, down, unreachable, or no credentials just now
    };

    AwsError(Kind kind, int statusCode, std::string code, const std::string& message)
        : std::runtime_error(message), kind_(kind), statusCode_(statusCode),
          code_(std::move(code)) {}

    Kind GetKind() const { return kind_; }
    int StatusCode() const { return statusCode_; }     // 0 when there was no answer
    const std::string& Code() const { return code_; }  // "AccessDenied"
    // Whether the same request may work later.
    bool MayPass() const { return kind_ == Kind::Stale || kind_ == Kind::Unavailable; }

private:
    Kind kind_;
    int statusCode_;
    std::string code_;
};

struct ServiceAddress {
    std::string host;
    std::string service;  // the name requests are signed for: "cloudfront"
    std::string region;   // "us-east-1", for the services that have no region
};

// Sends signed requests to one AWS service whose errors are XML (CloudFront and
// Route 53). An answer that's throttled, a 5xx, or none at all is asked for again,
// up to three times, each after a longer wait. Safe to share between threads.
class AwsApi {
public:
    // What a test replaces. One left empty gets the real thing.
    struct Hooks {
        std::function<void(std::chrono::milliseconds)> sleep;
        std::function<int64_t()> systemNowUs;
        std::function<double()> random;  // from 0 to 1, spreads the waits out
    };

    AwsApi(ServiceAddress address, Http::HttpClientPtr http,
        std::shared_ptr<CredentialChain> credentials, Hooks hooks);

    // `path` is as it goes on the wire, with its query. Returns the 2xx answer;
    // throws AwsError for any other, and when there's none.
    Http::HttpResponse Call(const std::string& method, const std::string& path,
        const std::string& body = {}, const std::map<std::string, std::string>& headers = {});

private:
    Http::HttpResponse CallOnce(const std::string& method, const std::string& path,
        const std::string& body, const std::map<std::string, std::string>& headers);

    ServiceAddress address_;
    Http::HttpClientPtr http_;
    std::shared_ptr<CredentialChain> credentials_;
    Hooks hooks_;
};

// A header of an answer, whatever case the service wrote its name in; empty when
// it isn't there.
std::string HeaderOf(const Http::HttpResponse& response, std::string_view lowerCaseName);

}  // namespace Aws
