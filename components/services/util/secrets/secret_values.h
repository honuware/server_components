#pragma once

#include <functional>
#include <string_view>
#include <string>

namespace Secrets {
namespace Values {

void FillInSecretsStringView(std::function<void(std::string_view, std::string_view)> addSecret);

// The assistant's settings alone (Helpdesk Phase 2); FillInSecretsStringView
// includes them. The migration that brings the assistant to an existing
// database seeds these.
void FillInAssistantSecrets(std::function<void(std::string_view, std::string_view)> addSecret);

void FillInSecretsString(std::function<void(const std::string&, const std::string&)> addSecret);

}
}  // namespace Secrets