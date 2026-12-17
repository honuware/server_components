#include "endpoints/csv_response.h"

namespace Endpoints {

namespace {

constexpr std::string_view kExtension = ".csv";

bool IsFileNameCharacter(char character) {
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') ||
           character == ' ' || character == '.' || character == '_' ||
           character == '-';
}

bool EndsWithExtension(std::string_view name) {
    if (name.size() < kExtension.size()) {
        return false;
    }
    const std::string_view end = name.substr(name.size() - kExtension.size());
    for (size_t i = 0; i < kExtension.size(); ++i) {
        const char character = end[i];
        const char lower = (character >= 'A' && character <= 'Z')
                               ? static_cast<char>(character - 'A' + 'a')
                               : character;
        if (lower != kExtension[i]) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::string CsvDownloadFileName(std::string_view fileName) {
    std::string name;
    for (const char character : fileName) {
        const char kept = IsFileNameCharacter(character) ? character : '-';
        if (kept == '-' && !name.empty() && name.back() == '-') {
            continue;
        }
        name.push_back(kept);
    }
    // Trailing punctuation goes first, so ".csv" is still found behind it.
    name.erase(name.find_last_not_of(" .-") + 1);
    if (EndsWithExtension(name)) {
        name.resize(name.size() - kExtension.size());
    }
    // A leading dot would hide the file, and dots or spaces alone name nothing.
    const size_t start = name.find_first_not_of(" .-");
    if (start == std::string::npos) {
        name = "export";
    } else {
        name = name.substr(start, name.find_last_not_of(" .-") - start + 1);
    }
    return name + std::string(kExtension);
}

void WriteCsvResponse(crow::response& resp,
                      const Util::CsvWriter& csv,
                      std::string_view fileName) {
    resp.code = 200;
    resp.set_header("Content-Type", "text/csv; charset=utf-8");
    resp.set_header("Content-Disposition",
                    "attachment; filename=\"" +
                        CsvDownloadFileName(fileName) + "\"");
    resp.set_header("Cache-Control", "no-store");
    resp.body = csv.ToString();
}

}  // namespace Endpoints
