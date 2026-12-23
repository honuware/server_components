#include "business_logic/images/image_upload_limit.h"

#include <charconv>
#include <stdexcept>
#include <system_error>

#include "util/secrets/secret_keys.h"

namespace Images {
namespace {

// `stored` as a number, or `defaultValue` when it isn't a positive whole one.
int64_t PositiveNumberOr(const std::string& stored, int64_t defaultValue) {
    int64_t number = 0;
    const char* end = stored.data() + stored.size();
    const auto [stop, error] = std::from_chars(stored.data(), end, number);
    if (error != std::errc() || stop != end || number <= 0) {
        return defaultValue;
    }
    return number;
}

}  // namespace

int64_t LoadImageUploadLimit(
    Transaction& transaction, const Secrets::SecretsHelperPtr& secrets) {
    return PositiveNumberOr(
        secrets->LookupSecret(transaction, Secrets::kImageMaxUploadBytes),
        kImageUploadLimitDefaultBytes);
}

int64_t LoadImagePixelLimit(
    Transaction& transaction, const Secrets::SecretsHelperPtr& secrets) {
    if (!secrets) {
        return kImagePixelLimitDefault;
    }
    return PositiveNumberOr(
        secrets->LookupSecret(transaction, Secrets::kImageMaxSourcePixels),
        kImagePixelLimitDefault);
}

std::string ValidateImageUploadLimit(int64_t bytes) {
    if (bytes < kImageUploadLimitMinimumBytes || bytes > kImageUploadLimitMaximumBytes) {
        return "The upload limit must be from " +
               std::to_string(kImageUploadLimitMinimumBytes / kBytesPerMegabyte) + " to " +
               std::to_string(kImageUploadLimitMaximumBytes / kBytesPerMegabyte) + " MB.";
    }
    return "";
}

void SaveImageUploadLimit(
    Transaction& transaction, const Secrets::SecretsHelperPtr& secrets, int64_t bytes) {
    const std::string problem = ValidateImageUploadLimit(bytes);
    if (!problem.empty()) {
        throw std::invalid_argument(problem);
    }
    secrets->AddSecret(transaction, Secrets::kImageMaxUploadBytes, std::to_string(bytes));
}

}  // namespace Images
