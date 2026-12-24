#include "processor_client.h"

#include <algorithm>
#include <cmath>
#include <random>

namespace Payments {

ErrorKind ClassifyError(const std::exception& error) {
    if (dynamic_cast<const PaymentDeclinedException*>(&error) != nullptr) {
        return ErrorKind::Declined;
    }
    if (dynamic_cast<const InvalidRequestException*>(&error) != nullptr) {
        return ErrorKind::InvalidRequest;
    }
    if (dynamic_cast<const AuthenticationException*>(&error) != nullptr) {
        return ErrorKind::Authentication;
    }
    if (dynamic_cast<const RateLimitException*>(&error) != nullptr ||
        dynamic_cast<const ServerException*>(&error) != nullptr ||
        dynamic_cast<const NetworkException*>(&error) != nullptr) {
        return ErrorKind::Unavailable;
    }
    return ErrorKind::Unknown;
}

std::chrono::milliseconds BackoffDelay(int attempt, const RetryPolicy& policy) {
    double delayMs = static_cast<double>(policy.initialDelay.count()) *
        std::pow(policy.backoffMultiplier, attempt);
    delayMs = std::min(delayMs, static_cast<double>(policy.maxDelay.count()));
    if (policy.addJitter && delayMs > 0) {
        static thread_local std::mt19937 generator(std::random_device{}());
        std::uniform_real_distribution<> jitter(0.0, 0.1);
        delayMs *= (1.0 + jitter(generator));
    }
    return std::chrono::milliseconds(static_cast<int64_t>(delayMs));
}

void UnansweredAttempt::Remember() {
    if (changesSomething_) attempt_ = std::current_exception();
}

void UnansweredAttempt::Throw() const {
    if (attempt_) std::rethrow_exception(attempt_);
    throw;
}

}  // namespace Payments
