#include "paypal_webhook.h"

namespace PayPal {

bool IsPayPalCertUrl(std::string_view certUrl) {
    constexpr std::string_view kScheme = "https://";
    if (certUrl.substr(0, kScheme.size()) != kScheme) return false;
    std::string_view rest = certUrl.substr(kScheme.size());
    const size_t end = rest.find_first_of("/?#");
    std::string_view host = rest.substr(0, end);
    if (host.empty() || host.find_first_of("@:\\ ") != std::string_view::npos) return false;
    constexpr std::string_view kDomain = "paypal.com";
    if (host == kDomain) return true;
    return host.size() > kDomain.size() &&
        host.substr(host.size() - kDomain.size() - 1) == ".paypal.com";
}

std::optional<WebhookEvent> ParseWebhookEvent(std::string_view body) {
    try {
        Json::Value json = Json::Value::FromText(body);
        const Json::Value* child = nullptr;
        WebhookEvent event;
        if (!json.HasChild("id", &child) || !child->Is<std::string>()) return std::nullopt;
        event.id = child->Get<std::string>();
        if (!json.HasChild("event_type", &child) || !child->Is<std::string>()) return std::nullopt;
        event.eventType = child->Get<std::string>();
        if (event.id.empty() || event.eventType.empty()) return std::nullopt;
        if (json.HasChild("resource_type", &child) && child->Is<std::string>()) {
            event.resourceType = child->Get<std::string>();
        }
        if (json.HasChild("create_time", &child) && child->Is<std::string>()) {
            event.createTime = child->Get<std::string>();
        }
        if (json.HasChild("resource", &child)) {
            event.resource = *child;
        }
        return event;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

}  // namespace PayPal
