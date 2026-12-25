#pragma once

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "util/aws/aws_api.h"
#include "util/http/http_client_test_util.h"

namespace Aws::Testing {

inline constexpr const char* kSecretKey = "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY";

// What a client's test needs in place of the network, the clock and the machine's
// own credentials.
struct Wire {
    Http::Test::TestHttpClientPtr http = Http::Test::MakeTestHttpClient();
    std::vector<std::chrono::milliseconds> waits;

    std::shared_ptr<CredentialChain> Credentials() const {
        CredentialChain::Hooks hooks;
        hooks.environment = [](const std::string& name) -> std::optional<std::string> {
            if (name == "AWS_ACCESS_KEY_ID") return "AKIDEXAMPLE";
            if (name == "AWS_SECRET_ACCESS_KEY") return kSecretKey;
            return std::nullopt;
        };
        return std::make_shared<CredentialChain>(http, hooks);
    }

    AwsApi::Hooks Hooks() {
        AwsApi::Hooks hooks;
        hooks.sleep = [this](std::chrono::milliseconds wait) { waits.push_back(wait); };
        hooks.systemNowUs = [] { return int64_t{1798156800000000}; };
        hooks.random = [] { return 0.0; };
        return hooks;
    }

    void Answer(int status, const std::string& body, const std::string& etag = {}) {
        Http::HttpResponse response;
        response.statusCode = status;
        response.body = body;
        if (!etag.empty()) response.headers["ETag"] = etag;
        http->QueueResponse(response);
    }
    void AnswerError(int status, const std::string& code, const std::string& message) {
        Answer(status, "<?xml version=\"1.0\"?><ErrorResponse><Error><Type>Sender</Type><Code>" +
            code + "</Code><Message>" + message +
            "</Message></Error><RequestId>1</RequestId></ErrorResponse>");
    }
    const Http::HttpRequest& Request(size_t index = 0) const {
        return http->GetRequests().at(index);
    }
};

}  // namespace Aws::Testing
