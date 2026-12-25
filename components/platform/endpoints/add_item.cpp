#include "add_item.h"

#include "endpoint_auth_helper.h"
#include "sql_util/json/database_rest_helper.h"
#include "sql_util/database_access/database_metadata.h"
#include "util/error_response.h"
#include "util/secrets/site_settings_generation.h"

namespace Endpoints {

    namespace {

        void HandlePost(WebApp* webApp, const crow::request& req, crow::response& resp) {
            try {
                EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
                endpointAuthHelper.Initialize();
                // Sign-in comes before anything about the body, so a
                // signed-out caller learns nothing (Beta feedback 12.2).
                if (!endpointAuthHelper.GetSession().IsLoggedIn()) {
                    resp = ErrorResponse::NotAuthenticated();
                    resp.end();
                    return;
                }
				if (req.body.empty()) {
					resp = ErrorResponse::BadRequest("No message body.");
					return;
				}
				if (AddItem(endpointAuthHelper, Json::Value::FromText(req.body))) {
					resp = crow::response(200);
				}
            }
            catch (std::exception& e) {
                resp = ErrorResponse::ValidationError(e.what());
            }
            resp.end();
        }

        class SetupRouting : public RoutingBase {
        public:
            void AddRoute(WebApp* webApp) override {
                CROW_ROUTE(webApp->GetApp(), "/api/add_item")
                    .methods(crow::HTTPMethod::POST)(
                        [=](const crow::request& req, crow::response& resp) {
                            HandlePost(webApp, req, resp);
                        });
            }
        } g_setupRouting;

    }  // namespace

    bool AddItem(EndpointAuthHelper& endpointAuthHelper, const Json::Value& message) {
        bool written = false;
        endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
			if (!message.HasChildren()) {
				throw std::invalid_argument("Invalid JSON object.");
			}
            const Json::Value* tableNameValue = nullptr;
            const Json::Value* valueValue = nullptr;
            if (!message.HasChild("table_name", &tableNameValue)) {
                throw std::invalid_argument("table_name not found.");
            }
            if (!message.HasChild("value", &valueValue)) {
                throw std::invalid_argument("value not found.");
            }
			if (!tableNameValue->Is<std::string>()) {
				throw std::invalid_argument("table_name must be a string.");
			}
			std::string tableName = tableNameValue->Get<std::string>();
            // Write access first: 401 signed out, 403 without a grant. Reading
            // a table (IsTableAllowed, which includes the app's public list)
            // never confers the right to change it.
            if (!endpointAuthHelper.RequireTableWriteAccess(
                    transaction, tableName, endpointAuthHelper.Response())) {
                return;
            }
            if (!endpointAuthHelper.RequirePermissionsTableRule(
                    transaction, tableName, EndpointAuthHelper::TableWrite::Add,
                    valueValue, endpointAuthHelper.Response())) {
                return;
            }
            if (!endpointAuthHelper.RequireSupportRule(transaction, tableName,
                    EndpointAuthHelper::TableWrite::Add, "", "", valueValue,
                    endpointAuthHelper.Response())) {
                return;
            }
            // Then the table must be one the caller can reach at all, so an
            // admin still can't write to a table that is on no list.
            if (!endpointAuthHelper.IsTableAllowed(transaction, tableName)) {
                std::stringstream ss;
                ss << "Table(" << tableName << ") is not an allowed table.";
                throw std::invalid_argument(ss.str());
            }

            DatabaseRESTHelper restHelper(endpointAuthHelper.GetDatabaseHelper());
            restHelper.AddTableValue(
				transaction, endpointAuthHelper.GetDatabaseInfo(), tableName, *valueValue);
            written = true;
            });
        if (written) {
            // Beta feedback 9.2: site_info may be built from this table.
            Secrets::NoteSiteSettingsChanged();
        }
        return written;
    }

}  // namespace Endpoints