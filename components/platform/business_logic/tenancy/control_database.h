#pragma once

#include <memory>
#include <string>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction_provider.h"
#include "util/secrets/secrets_at_rest.h"

namespace Tenancy {

// The control database holds the `tenants` registry that maps site keys to
// tenant databases. Its name defaults to "honuware_control" and is overridable
// via the HONUWARE_CONTROL_DB_NAME env var (legacy KNOTTYYOGA_CONTROL_DB_NAME
// accepted as a fallback during the naming transition).
std::string ControlDatabaseName();

// A production DatabaseHelper connected to the control database.
//
// It connects to exactly ControlDatabaseName(): HONUWARE_DB_NAME moves only the
// deployment's primary database.
DatabaseHelper MakeControlDatabaseHelper();

// Creates the control database if it does not already exist, creates its tables
// (idempotent — CREATE TABLE IF NOT EXISTS) and applies BuildControlMigrations()
// (control_migrations.h), which is what changes one made earlier. NEVER drops an existing
// control database (it holds live tenant rows). Framework-callable; the app's
// database_helper CLI invokes it (tenancy plan Phase 5.1), and --create-tenant
// calls it before inserting a tenant row.
void EnsureControlDatabase();

// How the routes that keep something in the control database reach it: the
// console's codes, support sign-ins and the nightly totals. The app registers one
// at start-up, in control mode:
//   webApp.SetService(std::make_shared<Tenancy::ControlAccess>(...));
// Without it those routes answer 503 "console_unavailable" on the platform's site,
// and do nothing on any other.
struct ControlAccess {
    DatabaseHelper databaseHelper;
    TransactionProviderPtr transactionProvider;
    // The deployment's own key, which encrypts what must not be read from a copy
    // of the database.
    Secrets::SecretsAtRestPtr secretsAtRest;
};
using ControlAccessPtr = std::shared_ptr<ControlAccess>;

}  // namespace Tenancy
