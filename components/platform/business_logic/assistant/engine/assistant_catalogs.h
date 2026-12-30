#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "util/json_value.h"

namespace Assistant {

// The site's pages, as far as the assistant may use them. The application
// registers one AssistantCatalogs with WebApp::SetService.

enum class ValueType {
    Id,      // a row's id: digits
    Number,  // a whole number
    Text,    // up to 200 characters
    Date,    // 2026-12-29
    Time,    // 14:00
    Flag,    // true or false
    Choice,  // one of `choices`
};

// A value a page's address, or a form's field, takes.
struct CatalogValue {
    std::string name;
    ValueType type = ValueType::Text;
    std::vector<std::string> choices;  // for Choice
};

// Whether `text` is one of these values.
bool FitsType(const CatalogValue& value, std::string_view text);

struct CatalogParameter {
    enum class Place { Path, Query, State };  // State: the router's, not the address
    CatalogValue value;
    Place place = Place::Path;  // a Path one is always required
    bool required = false;
    // For a required one, so the model knows what to look up before it opens the
    // page. Name only a tool that everyone who may open the page has.
    std::string what{};  // in words, such as "which service"
    std::string from{};  // the tool whose results have it, such as "services_find"

    bool Needed() const { return required || place == Place::Path; }
};

struct CatalogAnchor {
    std::string name;   // the element's data-assistant-anchor
    std::string label;  // what it's called on the page
};

struct CatalogRoute {
    std::string name;   // such as "service_booking"
    std::string title;  // such as "Book a service"
    std::string path;   // "/services/:id", each :name a Path parameter
    std::vector<CatalogParameter> parameters;
    std::vector<CatalogAnchor> anchors;
    // Whoever holds one of these may open it; with none, everyone signed in.
    std::vector<std::string> permissions;
};

// A form the assistant may fill in, never submit. Fields for cards, passwords,
// signatures and ages don't belong in the catalog.
struct CatalogForm {
    std::string name;
    std::string route;  // the CatalogRoute it is on
    std::vector<CatalogValue> fields;
    std::vector<std::string> permissions;
};

struct AssistantCatalogs {
    std::vector<CatalogRoute> routes;
    std::vector<CatalogForm> forms;

    // What a person with these permissions may use. A form goes with its route.
    AssistantCatalogs For(const std::set<std::string>& permissions) const;

    const CatalogRoute* FindRoute(std::string_view name) const;
    const CatalogForm* FindForm(std::string_view name) const;

    // For the browser: GET /api/assistant/routes.
    Json::Value ToJson() const;
};

// What a page can't be opened without, in words: "service_booking needs productId
// (which service, from services_find)". Empty when it needs nothing.
std::string NeedsText(const CatalogRoute& route);

// The address of `route` with these values, or std::nullopt with `problem`
// saying which one is missing, unknown or wrong, and for a missing or wrong one
// the tool that gives it. An unknown or wrong one doesn't hide that a needed one
// is missing. State values aren't in it.
std::optional<std::string> BuildPath(
    const CatalogRoute& route, const std::map<std::string, std::string>& values,
    std::string* problem);

// Whether `path` (what comes before any ? or #) is an address of `route`.
bool MatchesRoute(const CatalogRoute& route, std::string_view path);

}  // namespace Assistant
