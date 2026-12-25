#include "merge_people.h"

#include <optional>
#include <string>

#include "business_logic/auth/session.h"
#include "business_logic/person_merge/person_merge_helper.h"
#include "endpoints/endpoint_auth_helper.h"
#include "util/error_response.h"
#include "util/json_value.h"

namespace Endpoints {
namespace {

void Handle(
    WebApp* webApp,
    const crow::request& req,
    crow::response& resp,
    Json::Value (*endpoint)(EndpointAuthHelper&, const crow::request&, crow::response&)) {
    try {
        EndpointAuthHelper helper(*webApp, req, resp);
        helper.Initialize();
        Json::Value result = endpoint(helper, req, resp);
        if (resp.code == 200) {
            resp.set_header("Content-Type", "application/json");
            resp.write(result.ToString());
        }
    } catch (std::exception& e) {
        resp = ErrorResponse::InternalError(e.what());
    }
    resp.end();
}

class SetupRouting : public RoutingBase {
public:
    void AddRoute(WebApp* webApp) override {
        CROW_ROUTE(webApp->GetApp(), "/api/manage/merge_people/preview")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, &PostMergePeoplePreview);
                });
        CROW_ROUTE(webApp->GetApp(), "/api/manage/merge_people")
            .methods(crow::HTTPMethod::Post)(
                [=](const crow::request& req, crow::response& resp) {
                    Handle(webApp, req, resp, &PostMergePeople);
                });
    }
} g_setupRouting;

Json::Value PersonJson(
    int64_t id, const std::string& email, const std::string& firstName, const std::string& lastName) {
    return Json::Value(Json::JsonObject{
        {"id", Json::Value(id)},
        {"email", Json::Value(email)},
        {"first_name", Json::Value(firstName)},
        {"last_name", Json::Value(lastName)},
    });
}

Json::Value ResultJson(
    const PersonMerge::MergeResult& merge, int64_t keptPersonId, int64_t duplicatePersonId) {
    Json::JsonArray tables;
    for (const PersonMerge::TableChange& change : merge.tables) {
        tables.push_back(Json::Value(Json::JsonObject{
            {"table", Json::Value(change.tableName)},
            {"column", Json::Value(change.columnName)},
            {"action", Json::Value(std::string(
                change.action == PersonMerge::RowAction::Delete ? "delete" : "move"))},
            {"moved", Json::Value(change.moved)},
            {"deleted", Json::Value(change.deleted)},
            {"dropped_as_duplicate", Json::Value(change.droppedAsDuplicate)},
            {"flags_cleared", Json::Value(change.flagsCleared)},
        }));
    }
    Json::JsonObject object{
        {"kept", PersonJson(keptPersonId, merge.keptEmail, merge.keptFirstName, merge.keptLastName)},
        {"duplicate", PersonJson(
            duplicatePersonId, merge.duplicateEmail, merge.duplicateFirstName, merge.duplicateLastName)},
        {"tables", Json::Value(tables)},
        {"moved", Json::Value(merge.TotalMoved())},
        {"deleted", Json::Value(merge.TotalDeleted())},
        {"dropped_as_duplicate", Json::Value(merge.TotalDroppedAsDuplicate())},
    };
    if (merge.mergeId > 0) {
        object["merge_id"] = Json::Value(merge.mergeId);
    }
    return Json::Value(std::move(object));
}

// An id the page sends as a number, or as text.
bool ReadPersonId(const Json::Value& body, const char* name, int64_t& out) {
    const Json::Value* field = nullptr;
    if (!body.HasChild(name, &field)) {
        return false;
    }
    if (field->Is<int64_t>()) {
        out = field->Get<int64_t>();
        return out > 0;
    }
    if (field->Is<std::string>()) {
        const std::string text = field->Get<std::string>();
        if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos ||
            text.size() > 18) {
            return false;
        }
        out = std::stoll(text);
        return out > 0;
    }
    return false;
}

// Shared by both endpoints: admin, then the two ids, then a preview or a merge.
Json::Value Run(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp,
    bool apply) {
    auto transactionProvider = endpointAuthHelper.GetTransactionProvider();
    if (!transactionProvider) {
        resp = ErrorResponse::InternalError("Database unavailable");
        return {};
    }

    Json::Value result;
    transactionProvider->RunInTransaction([&](Transaction& transaction) {
        Auth::Session& session = endpointAuthHelper.GetSession();
        if (!session.IsLoggedIn()) {
            resp = ErrorResponse::NotAuthenticated("Login required");
            return;
        }
        if (!session.IsAdmin(transaction)) {
            resp = ErrorResponse::NotAuthorized("Admin required");
            return;
        }
        // A merge moves one person's roles, and their ways of signing in, to
        // another.
        if (!endpointAuthHelper.RequireNotSupport(transaction, resp)) {
            return;
        }

        // An empty or unreadable body is the caller's mistake, not a server error.
        Json::Value body;
        try {
            body = Json::Value::FromText(req.body);
        } catch (const std::exception&) {
            body = Json::Value();
        }
        int64_t keptPersonId = 0;
        int64_t duplicatePersonId = 0;
        if (!ReadPersonId(body, "kept_person_id", keptPersonId) ||
            !ReadPersonId(body, "duplicate_person_id", duplicatePersonId)) {
            resp = ErrorResponse::ValidationError(
                "Send kept_person_id and duplicate_person_id, the ids of the two accounts.");
            return;
        }

        PersonMerge::PersonMergeRules rules = BuildPersonMergeRules(endpointAuthHelper);
        // Merging away the account you are signed in as deletes your own session
        // and moves your roles to the other account, leaving you locked out.
        if (rules.RefusesTheSignedInAccountAsDuplicate() &&
            duplicatePersonId == session.GetPersonId()) {
            resp = ErrorResponse::ValidationError(
                "You can't merge away the account you are signed in as. "
                "Sign in as another admin to do it.");
            return;
        }

        PersonMerge::PersonMergeHelper helper(
            endpointAuthHelper.GetDatabaseHelper(), std::move(rules));
        PersonMerge::MergeResult merge = apply
            ? helper.Merge(transaction, keptPersonId, duplicatePersonId, session.GetPersonId())
            : helper.Preview(transaction, keptPersonId, duplicatePersonId);

        switch (merge.problem) {
            case PersonMerge::MergeProblem::None:
                result = ResultJson(merge, keptPersonId, duplicatePersonId);
                resp.code = 200;
                return;
            case PersonMerge::MergeProblem::KeptPersonNotFound:
            case PersonMerge::MergeProblem::DuplicatePersonNotFound:
                resp = ErrorResponse::NotFound(merge.message);
                return;
            case PersonMerge::MergeProblem::TableNeedsARule:
                resp = ErrorResponse::InternalError(merge.message);
                return;
            case PersonMerge::MergeProblem::SameAccount:
            case PersonMerge::MergeProblem::SystemAccount:
            case PersonMerge::MergeProblem::KeptAccountCannotSignIn:
            case PersonMerge::MergeProblem::KeptPersonAlreadyMerged:
            case PersonMerge::MergeProblem::DuplicatePersonAlreadyMerged:
                resp = ErrorResponse::ValidationError(merge.message);
                return;
        }
    });
    return result;
}

}  // namespace

PersonMerge::PersonMergeRules BuildPersonMergeRules(EndpointAuthHelper& endpointAuthHelper) {
    PersonMerge::PersonMergeRules rules = PersonMerge::PersonMergeRules::Framework();
    if (auto service = endpointAuthHelper.GetService<PersonMergeRulesService>()) {
        rules.Add(service->rules);
    }
    return rules;
}

Json::Value PostMergePeoplePreview(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp) {
    return Run(endpointAuthHelper, req, resp, /*apply=*/false);
}

Json::Value PostMergePeople(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp) {
    return Run(endpointAuthHelper, req, resp, /*apply=*/true);
}

}  // namespace Endpoints
