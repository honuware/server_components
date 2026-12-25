#include "delete_item.h"

#include "endpoint_auth_helper.h"
#include "business_logic/images/image_helper.h"
#include "sql_util/json/database_rest_helper.h"
#include "sql_util/database_access/database_metadata.h"
#include "sql_util/database_access/database_util.h"
#include "sql_util/table_helpers/photo_support_tables.h"
#include "util/error_response.h"
#include "util/secrets/site_settings_generation.h"

namespace Endpoints {

    namespace {

        void HandlePost(
            WebApp* webApp,
            const crow::request& req,
            crow::response& resp,
            std::string_view tableName,
            std::string_view columnName,
            std::string_view value) {
            try {
                EndpointAuthHelper endpointAuthHelper(*webApp, req, resp);
                endpointAuthHelper.Initialize();
                if (DeleteItem(endpointAuthHelper, tableName, columnName, value)) {
                    resp = crow::response(200);
                }
            }
            catch (const pqxx::sql_error& e) {
                // The database refused the delete (a trigger's RAISE
                // EXCEPTION, a foreign key). Its what() carries libpq's
                // CONTEXT lines, which name the function and line: show only
                // the message.
                resp = ErrorResponse::ValidationError(
                    DbUtil::PrimaryDatabaseMessage(e.what()));
            }
            catch (std::exception& e) {
                resp = ErrorResponse::ValidationError(e.what());
            }
            resp.end();
        }

        class SetupRouting : public RoutingBase {
        public:
            void AddRoute(WebApp* webApp) override {
                // POST only. This route used to have no .methods(), which Crow
                // registers as GET, and the CSRF guard skips GET.
                CROW_ROUTE(
                    webApp->GetApp(),
                    "/api/delete_item/<string>/<string>/<string>")
                    .methods(crow::HTTPMethod::Post)(
                    [=](
                        const crow::request& req,
                        crow::response& resp,
                        const std::string& tableName,
                        const std::string& columnName,
                        const std::string& value) {
                        HandlePost(webApp, req, resp, URLDecode(tableName), URLDecode(columnName), URLDecode(value));
                    });
            }
        } g_setupRouting;

    }  // namespace

    bool DeleteItem(
        EndpointAuthHelper& endpointAuthHelper,
        std::string_view tableName,
        std::string_view columnName,
        std::string_view value) {
        bool deleted = false;
        endpointAuthHelper.GetTransactionProvider()->RunInTransaction([&](Transaction& transaction) {
            // Write access first: 401 signed out, 403 without a grant. Reading
            // a table (IsTableAllowed, which includes the app's public list)
            // never confers the right to change it.
            if (!endpointAuthHelper.RequireTableWriteAccess(
                    transaction, tableName, endpointAuthHelper.Response())) {
                return;
            }
            if (!endpointAuthHelper.RequirePermissionsTableRule(
                    transaction, tableName, EndpointAuthHelper::TableWrite::Delete,
                    nullptr, endpointAuthHelper.Response())) {
                return;
            }
            if (!endpointAuthHelper.RequireSupportRule(transaction, tableName,
                    EndpointAuthHelper::TableWrite::Delete, columnName, value, nullptr,
                    endpointAuthHelper.Response())) {
                return;
            }
            // Then the table must be one the caller can reach at all, so an
            // admin still can't delete from a table that is on no list.
            if (!endpointAuthHelper.IsTableAllowed(transaction, tableName)) {
                std::stringstream ss;
                ss << "Table(" << tableName << ") is not an allowed table.";
                throw std::invalid_argument(ss.str());
            }
            // Clean up associated photo if the table supports photos.
            // First check if the photo system is set up by querying
            // information_schema (always succeeds, won't break transaction).
            std::string photoTableExists =
                transaction.RunSqlStatementReturningOneValue(
                    "SELECT EXISTS (SELECT 1 FROM information_schema.tables "
                    "WHERE table_schema = 'public' "
                    "AND table_name = 'photo_support_tables')");
            if (photoTableExists == "t") {
                TableHelpers::PhotoSupportTables photoSupportTables(
                    endpointAuthHelper.GetDatabaseHelper());
                if (photoSupportTables.IsPhotoSupportedForTable(
                        transaction, tableName)) {
                    Images::ImageHelper imageHelper(
                        endpointAuthHelper.GetDatabaseHelper());
                    imageHelper.DeletePhotoForItem(
                        transaction, tableName,
                        std::stoll(std::string(value)));
                }
            }

            DatabaseRESTHelper restHelper(endpointAuthHelper.GetDatabaseHelper());
            restHelper.DeleteTableValue(
                transaction,
                endpointAuthHelper.GetDatabaseInfo(),
                tableName,
                columnName,
                value);
            deleted = true;
            });
        if (deleted) {
            // Beta feedback 9.2: site_info may be built from this table.
            Secrets::NoteSiteSettingsChanged();
        }
        return deleted;
    }

}  // namespace Endpoints