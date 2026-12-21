#include "processor_kind.h"

namespace Payments {

std::string_view ProcessorName(Processor processor) {
    switch (processor) {
        case Processor::Square: return "square";
        case Processor::Stripe: return "stripe";
        case Processor::PayPal: return "paypal";
        case Processor::AuthorizeNet: return "authorize_net";
    }
    return "";
}

std::string_view ModeName(Mode mode) {
    switch (mode) {
        case Mode::Test: return "test";
        case Mode::Live: return "live";
    }
    return "";
}

std::optional<Processor> ParseProcessor(std::string_view name) {
    if (name == "square") return Processor::Square;
    if (name == "stripe") return Processor::Stripe;
    if (name == "paypal") return Processor::PayPal;
    if (name == "authorize_net") return Processor::AuthorizeNet;
    return std::nullopt;
}

std::optional<Mode> ParseMode(std::string_view name) {
    if (name == "test") return Mode::Test;
    if (name == "live") return Mode::Live;
    return std::nullopt;
}

std::string DescribeProcessorMode(const ProcessorMode& processorMode) {
    return std::string(ProcessorName(processorMode.processor)) + "/" +
        std::string(ModeName(processorMode.mode));
}

}  // namespace Payments
