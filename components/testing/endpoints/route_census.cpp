#include "route_census.h"

#include <array>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>

#include "endpoints/web_app.h"
#include "util/logging.h"
#include "util/thread_pool.h"

namespace RouteCensus {
namespace {

// Collects the messages Crow logs at Debug while the routing tree prints.
class CaptureHandler : public crow::ILogHandler {
public:
    void log(const std::string& message, crow::LogLevel level) override {
        if (level != crow::LogLevel::Debug) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        lines_.push_back(message);
    }
    std::vector<std::string> Lines() {
        std::lock_guard<std::mutex> lock(mutex_);
        return lines_;
    }

private:
    std::mutex mutex_;
    std::vector<std::string> lines_;
};

constexpr std::array<std::pair<std::string_view, crow::HTTPMethod>, 7> kMethods = {{
    { "GET", crow::HTTPMethod::Get },
    { "POST", crow::HTTPMethod::Post },
    { "PUT", crow::HTTPMethod::Put },
    { "DELETE", crow::HTTPMethod::Delete },
    { "PATCH", crow::HTTPMethod::Patch },
    { "HEAD", crow::HTTPMethod::Head },
    { "OPTIONS", crow::HTTPMethod::Options },
}};

std::optional<crow::HTTPMethod> MethodFromName(std::string_view name) {
    for (const auto& [methodName, method] : kMethods) {
        if (methodName == name) {
            return method;
        }
    }
    return std::nullopt;
}

// Crow's node marker: 3 spaces per level, then "└➝ ", then the key.
constexpr std::string_view kNodeMarker = "\xE2\x94\x94\xE2\x9E\x9D ";
// The root line: "└➙ ROOT".
constexpr std::string_view kRootMarker = "\xE2\x94\x94\xE2\x9E\x99 ROOT";

}  // namespace

std::string MethodName(crow::HTTPMethod method) {
    for (const auto& [methodName, value] : kMethods) {
        if (value == method) {
            return std::string(methodName);
        }
    }
    return crow::method_name(method);
}

std::vector<Candidate> ParseRoutingTree(const std::vector<std::string>& lines) {
    std::vector<Candidate> candidates;
    std::optional<crow::HTTPMethod> method;
    // keys[level - 1] is the key of the current node at that level.
    std::vector<std::string> keys;
    for (const std::string& line : lines) {
        if (line.find(kRootMarker) != std::string::npos) {
            keys.clear();
            continue;
        }
        const size_t marker = line.find(kNodeMarker);
        if (marker == std::string::npos) {
            // A method line ("GET"), or anything else Crow logged at Debug.
            method = MethodFromName(line);
            keys.clear();
            continue;
        }
        if (!method.has_value()) {
            continue;
        }
        const size_t level = marker / 3;
        if (level == 0) {
            continue;
        }
        keys.resize(level - 1);
        keys.push_back(line.substr(marker + kNodeMarker.size()));
        std::string rule;
        for (const std::string& key : keys) {
            rule += key;
        }
        candidates.push_back(Candidate{ *method, rule });
    }
    return candidates;
}

std::vector<Candidate> ListCandidates(WebApp& webApp) {
    CaptureHandler capture;
    const crow::LogLevel level = crow::logger::get_current_log_level();
    crow::logger::setHandler(&capture);
    crow::logger::setLogLevel(crow::LogLevel::Debug);
    webApp.GetApp().debug_print();
    crow::logger::setLogLevel(level);
    // Puts back the handler that routes Crow's lines into our log.
    InitializeLogging();
    return ParseRoutingTree(capture.Lines());
}

std::string ConcreteUrl(const std::string& rule) {
    static const std::array<std::pair<std::string_view, std::string_view>, 5> kTags = {{
        { "<int>", "1" },
        { "<uint>", "1" },
        { "<double>", "1" },
        { "<string>", "census" },
        { "<path>", "census" },
    }};
    std::string url = rule;
    for (const auto& [tag, value] : kTags) {
        size_t position = 0;
        while ((position = url.find(tag, position)) != std::string::npos) {
            url.replace(position, tag.size(), value);
            position += value.size();
        }
    }
    return url;
}

Probe ProbeRoute(WebApp& webApp, const Candidate& candidate) {
    crow::request req;
    req.method = candidate.method;
    req.url = ConcreteUrl(candidate.rule);
    if (candidate.method == crow::HTTPMethod::Post
        || candidate.method == crow::HTTPMethod::Put
        || candidate.method == crow::HTTPMethod::Patch) {
        req.body = "{}";
        req.add_header("Content-Type", "application/json");
    }
    crow::response resp;
    webApp.GetApp().handle_full(req, resp);
    // An endpoint that queued work re-enters the test's connection.
    ThreadPool::GetInstance().Shutdown();
    return Probe{ resp.code, resp.body };
}

bool IsRoute(const Probe& probe) {
    return !((probe.code == 404 || probe.code == 405) && probe.body.empty());
}

std::vector<PublicRoute>& PublicRoutes() {
    static std::vector<PublicRoute> routes;
    return routes;
}

PublicRouteRegistrar::PublicRouteRegistrar(std::vector<PublicRoute> routes) {
    for (PublicRoute& route : routes) {
        PublicRoutes().push_back(std::move(route));
    }
}

const PublicRoute* FindPublicRoute(const Candidate& candidate) {
    const std::string method = MethodName(candidate.method);
    for (const PublicRoute& route : PublicRoutes()) {
        if (route.method == method && route.rule == candidate.rule) {
            return &route;
        }
    }
    return nullptr;
}

}  // namespace RouteCensus
