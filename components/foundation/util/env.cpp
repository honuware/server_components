#include "util/env.h"

#include <cstdlib>

namespace Util {

const char* GetEnvWithFallback(const char* primary, const char* fallback) {
    const char* value = std::getenv(primary);
    if (value != nullptr) {
        return value;
    }
    return std::getenv(fallback);
}

EnvironmentReader ProcessEnvironment() {
    return [](const std::string& name) -> std::optional<std::string> {
        const char* value = std::getenv(name.c_str());
        if (value == nullptr || value[0] == '\0') {
            return std::nullopt;
        }
        return std::string(value);
    };
}

}  // namespace Util
