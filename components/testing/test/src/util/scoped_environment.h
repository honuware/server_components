#pragma once

#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Sets environment variables for one test and puts back what was there when it
// ends, so neither a leaked value nor the machine's own reaches another test.
// std::nullopt unsets a variable.
class ScopedEnvironment {
public:
    using Values = std::vector<std::pair<std::string, std::optional<std::string>>>;

    explicit ScopedEnvironment(const Values& values) {
        for (const auto& [name, value] : values) {
            const char* before = std::getenv(name.c_str());
            saved_.emplace_back(
                name, before == nullptr ? std::nullopt : std::optional<std::string>(before));
            Set(name, value);
        }
    }
    ~ScopedEnvironment() {
        for (auto entry = saved_.rbegin(); entry != saved_.rend(); ++entry) {
            Set(entry->first, entry->second);
        }
    }
    ScopedEnvironment(const ScopedEnvironment&) = delete;
    ScopedEnvironment& operator=(const ScopedEnvironment&) = delete;

    static void Set(const std::string& name, const std::optional<std::string>& value) {
#ifdef _WIN32
        // An empty value removes the variable.
        _putenv_s(name.c_str(), value.value_or("").c_str());
#else
        if (value) {
            setenv(name.c_str(), value->c_str(), /*overwrite=*/1);
        } else {
            unsetenv(name.c_str());
        }
#endif
    }

private:
    Values saved_;
};
