#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace Payments {

// The payment processors a studio can take cards through. The names are what
// the `payment_processor` setting and the `saved_cards.processor` column hold,
// so they never change once released.
enum class Processor {
    Square,
    Stripe,
    // Phase 26 (VAMP parity G19).
    PayPal,
    AuthorizeNet,
};

// Whether a processor's sandbox ("test") or real ("live") keys are in use.
// What `payment_mode` and `saved_cards.processor_mode` hold.
enum class Mode {
    Test,
    Live,
};

// "square" / "stripe" / "paypal" / "authorize_net", "test" / "live".
std::string_view ProcessorName(Processor processor);
std::string_view ModeName(Mode mode);

// The reverse; empty for anything that is not exactly one of the names above
// (case matters: these are stored values, not user input).
std::optional<Processor> ParseProcessor(std::string_view name);
std::optional<Mode> ParseMode(std::string_view name);

// A processor and mode together: the pair a card is saved under and a renewal
// charges through, and the pair Test connection must pass for before a switch.
struct ProcessorMode {
    Processor processor = Processor::Square;
    Mode mode = Mode::Test;

    bool operator==(const ProcessorMode& other) const {
        return processor == other.processor && mode == other.mode;
    }
    bool operator!=(const ProcessorMode& other) const { return !(*this == other); }
};

// "stripe/live", for logs and error messages.
std::string DescribeProcessorMode(const ProcessorMode& processorMode);

}  // namespace Payments
