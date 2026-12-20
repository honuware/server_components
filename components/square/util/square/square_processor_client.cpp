#include "square_processor_client.h"

#include "square_errors.h"

namespace Square {

namespace {

// Runs `call`, turning Square's exceptions into Payments' ones.
template <typename Call>
auto Translate(Call&& call) -> decltype(call()) {
    try {
        return call();
    } catch (const PaymentDeclinedException& e) {
        throw Payments::PaymentDeclinedException(e.GetCode(), e.GetDetail());
    } catch (const InvalidRequestException& e) {
        throw Payments::InvalidRequestException(e.GetCode(), e.GetDetail(), e.GetField());
    } catch (const AuthenticationException& e) {
        throw Payments::AuthenticationException(e.GetCode(), e.GetDetail());
    } catch (const RateLimitException& e) {
        throw Payments::RateLimitException(e.GetDetail());
    } catch (const SquareServerException& e) {
        throw Payments::ServerException(e.GetCode(), e.GetDetail());
    } catch (const NetworkException& e) {
        throw Payments::NetworkException(e.what());
    }
}

RetryPolicy ToSquarePolicy(const Payments::RetryPolicy& policy) {
    RetryPolicy converted;
    converted.maxRetries = policy.maxRetries;
    converted.initialDelay = policy.initialDelay;
    converted.maxDelay = policy.maxDelay;
    converted.backoffMultiplier = policy.backoffMultiplier;
    converted.addJitter = policy.addJitter;
    return converted;
}

class SquareProcessorClient : public Payments::ProcessorClient {
public:
    SquareProcessorClient(SquareClientPtr squareClient, std::string expectedLocationId)
        : square_(std::move(squareClient))
        , expectedLocationId_(std::move(expectedLocationId)) {}

    Payments::Processor GetProcessor() const override { return Payments::Processor::Square; }

    Payments::PaymentResult CreatePayment(
        const std::string& sourceId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& note,
        const std::string& customerId,
        const Payments::RetryPolicy& retryPolicy,
        bool /*offSession*/) override {
        // Square needs no "customer is away" flag: a saved card is charged the
        // same way whether or not the customer is there.
        PaymentResult result = Translate([&] {
            return square_->CreatePayment(
                sourceId, amountCents, currency, idempotencyKey, note, customerId,
                ToSquarePolicy(retryPolicy));
        });
        return {result.paymentId, result.status, result.amountCents, result.currency, result.rawJson};
    }

    Payments::CustomerResult CreateCustomer(
        const std::string& idempotencyKey,
        const std::string& email,
        const std::string& firstName,
        const std::string& lastName) override {
        CustomerResult result = Translate([&] {
            return square_->CreateCustomer(idempotencyKey, email, firstName, lastName);
        });
        return {result.customerId, result.rawJson};
    }

    Payments::CustomerResult GetCustomer(const std::string& customerId) override {
        CustomerResult result = Translate([&] { return square_->GetCustomer(customerId); });
        return {result.customerId, result.rawJson};
    }

    Payments::CardSetup BeginCardSave(const std::string&, const std::string&) override {
        // Square's card form tokenizes in the browser and needs nothing first.
        return {};
    }

    Payments::CardResult CreateCard(
        const std::string& idempotencyKey,
        const std::string& sourceId,
        const std::string& customerId) override {
        CreateCardResult result = Translate([&] {
            return square_->CreateCard(idempotencyKey, sourceId, customerId);
        });
        return {result.cardId, result.brand, result.last4, result.expMonth, result.expYear,
                result.rawJson};
    }

    std::vector<Payments::CardInfo> ListCards(const std::string& customerId) override {
        std::vector<CardInfo> cards = Translate([&] { return square_->ListCards(customerId); });
        std::vector<Payments::CardInfo> converted;
        converted.reserve(cards.size());
        for (const CardInfo& card : cards) {
            converted.push_back(
                {card.cardId, card.brand, card.last4, card.expMonth, card.expYear, card.enabled});
        }
        return converted;
    }

    void DisableCard(const std::string& cardId) override {
        Translate([&] {
            square_->DisableCard(cardId);
            return 0;
        });
    }

    Payments::RefundResult RefundPayment(
        const std::string& paymentId,
        int64_t amountCents,
        const std::string& currency,
        const std::string& idempotencyKey,
        const std::string& reason,
        const Payments::RetryPolicy& retryPolicy) override {
        RefundResult result = Translate([&] {
            return square_->RefundPayment(
                paymentId, amountCents, currency, idempotencyKey, reason,
                ToSquarePolicy(retryPolicy));
        });
        return {result.refundId, result.status, result.amountCents, result.currency, result.rawJson};
    }

    Payments::ConnectionResult TestConnection() override {
        Payments::ConnectionResult result;
        try {
            std::vector<LocationInfo> locations = Translate([&] { return square_->ListLocations(); });
            if (locations.empty()) {
                result.error = "Square answered, but this account has no locations.";
                return result;
            }
            result.accountName = locations.front().name;
            if (!expectedLocationId_.empty()) {
                bool found = false;
                for (const LocationInfo& location : locations) {
                    if (location.locationId == expectedLocationId_) {
                        found = true;
                        result.accountName = location.name;
                    }
                }
                if (!found) {
                    result.accountName.clear();
                    result.error = "This Square account has no location with ID " +
                        expectedLocationId_ + ".";
                    return result;
                }
            }
            result.ok = true;
        } catch (const Payments::ProcessorException& e) {
            result.error = e.GetDetail();
        } catch (const Payments::NetworkException& e) {
            result.error = std::string("Could not reach Square: ") + e.what();
        }
        return result;
    }

private:
    SquareClientPtr square_;
    std::string expectedLocationId_;
};

}  // namespace

Payments::ProcessorClientPtr MakeSquareProcessorClient(
    SquareClientPtr squareClient,
    std::string expectedLocationId) {
    return std::make_shared<SquareProcessorClient>(
        std::move(squareClient), std::move(expectedLocationId));
}

}  // namespace Square
