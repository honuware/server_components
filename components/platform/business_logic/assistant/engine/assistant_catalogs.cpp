#include "business_logic/assistant/engine/assistant_catalogs.h"

#include <algorithm>
#include <exception>
#include <sstream>

#include "business_logic/assistant/engine/assistant_tool.h"
#include "business_logic/assistant/engine/assistant_text.h"
#include "util/types.h"

namespace Assistant {

namespace {

constexpr size_t kLongestText = 200;

bool AllDigits(std::string_view text) {
    return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
}

int Number(std::string_view digits) {
    return std::stoi(std::string(digits));
}

bool IsDate(std::string_view text) {
    if (text.size() != 10 || text[4] != '-' || text[7] != '-' || !AllDigits(text.substr(0, 4))
        || !AllDigits(text.substr(5, 2)) || !AllDigits(text.substr(8, 2))) {
        return false;
    }
    const int year = Number(text.substr(0, 4));
    const int month = Number(text.substr(5, 2));
    const int day = Number(text.substr(8, 2));
    if (month < 1 || month > 12 || day < 1) return false;
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    const int days = month == 2 ? (leap ? 29 : 28)
        : (month == 4 || month == 6 || month == 9 || month == 11) ? 30 : 31;
    return day <= days;
}

bool IsTime(std::string_view text) {
    return text.size() == 5 && text[2] == ':' && AllDigits(text.substr(0, 2))
        && AllDigits(text.substr(3, 2)) && Number(text.substr(0, 2)) < 24
        && Number(text.substr(3, 2)) < 60;
}

const char* TypeName(ValueType type) {
    switch (type) {
    case ValueType::Id: return "id";
    case ValueType::Number: return "number";
    case ValueType::Text: return "text";
    case ValueType::Date: return "date";
    case ValueType::Time: return "time";
    case ValueType::Flag: return "flag";
    case ValueType::Choice: return "choice";
    }
    return "text";
}

Json::JsonObject ValueJson(const CatalogValue& value) {
    Json::JsonObject json{{"name", value.name}, {"type", TypeName(value.type)}};
    if (value.type == ValueType::Choice) json["choices"] = Json::Value(value.choices);
    return json;
}

std::string UrlEncode(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string encoded;
    for (const unsigned char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
            || c == '-' || c == '_' || c == '.' || c == '~') {
            encoded += static_cast<char>(c);
        } else {
            encoded += '%';
            encoded += kHex[c >> 4];
            encoded += kHex[c & 15];
        }
    }
    return encoded;
}

// An address's segment as it was before UrlEncode, or std::nullopt when it isn't
// properly encoded.
std::optional<std::string> Decoded(const std::string& segment) {
    try {
        return URLDecode(segment);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::vector<std::string> Segments(std::string_view path) {
    std::vector<std::string> segments;
    std::istringstream stream{std::string(path)};
    for (std::string segment; std::getline(stream, segment, '/');) {
        if (!segment.empty()) segments.push_back(segment);
    }
    return segments;
}

const CatalogParameter* FindParameter(const CatalogRoute& route, std::string_view name) {
    for (const CatalogParameter& parameter : route.parameters) {
        if (parameter.value.name == name) return &parameter;
    }
    return nullptr;
}

// Where the model gets a value it left out or got wrong, as a sentence to follow
// the problem.
std::string WhereFrom(const CatalogParameter& parameter) {
    std::string text;
    if (!parameter.what.empty()) text += ": " + parameter.what;
    if (!parameter.from.empty()) {
        text += ". Call " + parameter.from + " to get it, then open the page again";
    } else if (parameter.value.type == ValueType::Id) {
        text += ". Look it up with a tool, then open the page again";
    }
    return text + ".";
}

}  // namespace

bool FitsType(const CatalogValue& value, std::string_view text) {
    switch (value.type) {
    case ValueType::Id: return AllDigits(text) && text.size() <= 18;
    case ValueType::Number:
        if (!text.empty() && text.front() == '-') text.remove_prefix(1);
        return AllDigits(text) && text.size() <= 18;
    case ValueType::Text: return CharacterCount(text) <= kLongestText;
    case ValueType::Date: return IsDate(text);
    case ValueType::Time: return IsTime(text);
    case ValueType::Flag: return text == "true" || text == "false";
    case ValueType::Choice:
        return std::find(value.choices.begin(), value.choices.end(), text) != value.choices.end();
    }
    return false;
}

AssistantCatalogs AssistantCatalogs::For(const std::set<std::string>& permissions) const {
    AssistantCatalogs mine;
    for (const CatalogRoute& route : routes) {
        if (HoldsAny(permissions, route.permissions)) mine.routes.push_back(route);
    }
    for (const CatalogForm& form : forms) {
        if (HoldsAny(permissions, form.permissions) && mine.FindRoute(form.route)) {
            mine.forms.push_back(form);
        }
    }
    return mine;
}

const CatalogRoute* AssistantCatalogs::FindRoute(std::string_view name) const {
    const auto found = std::find_if(
        routes.begin(), routes.end(), [&](const CatalogRoute& route) { return route.name == name; });
    return found == routes.end() ? nullptr : &*found;
}

const CatalogForm* AssistantCatalogs::FindForm(std::string_view name) const {
    const auto found = std::find_if(
        forms.begin(), forms.end(), [&](const CatalogForm& form) { return form.name == name; });
    return found == forms.end() ? nullptr : &*found;
}

Json::Value AssistantCatalogs::ToJson() const {
    Json::JsonArray routesJson;
    for (const CatalogRoute& route : routes) {
        Json::JsonArray parameters;
        for (const CatalogParameter& parameter : route.parameters) {
            Json::JsonObject json = ValueJson(parameter.value);
            json["in"] = parameter.place == CatalogParameter::Place::Path ? "path"
                : parameter.place == CatalogParameter::Place::Query       ? "query"
                                                                          : "state";
            json["required"] = parameter.Needed();
            parameters.push_back(Json::Value(std::move(json)));
        }
        Json::JsonArray anchors;
        for (const CatalogAnchor& anchor : route.anchors) {
            anchors.push_back(Json::Value(
                Json::JsonObject{{"name", anchor.name}, {"label", anchor.label}}));
        }
        routesJson.push_back(Json::Value(Json::JsonObject{
            {"name", route.name}, {"title", route.title}, {"path", route.path},
            {"parameters", Json::Value(std::move(parameters))},
            {"anchors", Json::Value(std::move(anchors))}}));
    }
    Json::JsonArray formsJson;
    for (const CatalogForm& form : forms) {
        Json::JsonArray fields;
        for (const CatalogValue& field : form.fields) fields.push_back(Json::Value(ValueJson(field)));
        formsJson.push_back(Json::Value(Json::JsonObject{
            {"name", form.name}, {"route", form.route}, {"fields", Json::Value(std::move(fields))}}));
    }
    return Json::Value(Json::JsonObject{
        {"routes", Json::Value(std::move(routesJson))}, {"forms", Json::Value(std::move(formsJson))}});
}

std::string NeedsText(const CatalogRoute& route) {
    std::string text;
    for (const CatalogParameter& parameter : route.parameters) {
        if (!parameter.Needed()) continue;
        text += (text.empty() ? route.name + " needs " : " and ") + parameter.value.name;
        std::string about = parameter.what;
        if (!parameter.from.empty()) about += (about.empty() ? "from " : ", from ") + parameter.from;
        if (!about.empty()) text += " (" + about + ")";
    }
    return text;
}

std::optional<std::string> BuildPath(
    const CatalogRoute& route, const std::map<std::string, std::string>& values,
    std::string* problem) {
    const auto fail = [&](const std::string& what) {
        if (problem) *problem = what;
        return std::nullopt;
    };
    // The first value the page needs and wasn't given, as a sentence, or empty.
    const auto missing = [&]() -> std::string {
        for (const CatalogParameter& parameter : route.parameters) {
            const auto value = values.find(parameter.value.name);
            if (parameter.Needed() && (value == values.end() || value->second.empty())) {
                return route.name + " needs " + parameter.value.name + WhereFrom(parameter);
            }
        }
        return "";
    };
    for (const auto& [name, text] : values) {
        const CatalogParameter* parameter = FindParameter(route, name);
        std::string wrong;
        if (parameter == nullptr) {
            wrong = route.name + " doesn't take " + name;
        } else if (!FitsType(parameter->value, text)) {
            wrong = name + " isn't a " + TypeName(parameter->value.type) + " " + route.name + " takes";
            if (parameter->Needed()) return fail(wrong + WhereFrom(*parameter));
        }
        if (wrong.empty()) continue;
        // An id under a wrong name is an id left out, so both are said.
        const std::string needs = missing();
        return fail(needs.empty() ? wrong : wrong + ". " + needs);
    }
    std::string path;
    for (const std::string& segment : Segments(route.path)) {
        path += '/';
        if (segment.front() != ':') {
            path += segment;
            continue;
        }
        const auto value = values.find(segment.substr(1));
        if (value == values.end() || value->second.empty()) {
            const CatalogParameter* parameter = FindParameter(route, segment.substr(1));
            return fail(route.name + " needs " + segment.substr(1)
                + (parameter != nullptr ? WhereFrom(*parameter) : ""));
        }
        // The browser would read these as steps up the address.
        if (value->second == "." || value->second == "..") {
            return fail(segment.substr(1) + " can't be that");
        }
        path += UrlEncode(value->second);
    }
    if (path.empty()) path = "/";
    char separator = '?';
    for (const CatalogParameter& parameter : route.parameters) {
        const auto value = values.find(parameter.value.name);
        if (value == values.end()) {
            if (parameter.required) {
                return fail(route.name + " needs " + parameter.value.name + WhereFrom(parameter));
            }
            continue;
        }
        if (parameter.place != CatalogParameter::Place::Query) continue;
        path += separator + UrlEncode(parameter.value.name) + "=" + UrlEncode(value->second);
        separator = '&';
    }
    return path;
}

bool MatchesRoute(const CatalogRoute& route, std::string_view path) {
    if (path.empty() || path.front() != '/') return false;
    const std::vector<std::string> expected = Segments(route.path);
    const std::vector<std::string> actual = Segments(path.substr(0, path.find_first_of("?#")));
    if (expected.size() != actual.size()) return false;
    for (size_t i = 0; i < expected.size(); ++i) {
        if (expected[i].front() != ':') {
            if (expected[i] != actual[i]) return false;
            continue;
        }
        const CatalogParameter* parameter =
            FindParameter(route, std::string_view(expected[i]).substr(1));
        // The browser gives the address as BuildPath wrote it, encoded.
        const std::optional<std::string> value = Decoded(actual[i]);
        if (parameter == nullptr || !value || !FitsType(parameter->value, *value)) return false;
    }
    return true;
}

}  // namespace Assistant
