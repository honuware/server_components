#pragma once

#include <crow.h>

class EndpointAuthHelper;

namespace Endpoints {

// POST /api/admin/site_daily_totals: the nightly job that counts every active site
// (business_logic/console/site_totals.h). It runs once for the whole server, so on
// the platform's own site only, called by its scheduler service account or an
// administrator with run_scheduled_jobs. An app schedules it after its time zone's
// midnight, and adds its own totals with WebApp::SetService<SiteTotals::Settings>.
//
// An empty body counts yesterday; {"day": "2026-12-24"} counts that day again and
// replaces its totals. Answers {"day", "sites_counted", "sites_failed"}.
//   401 signed out, 403 without the permission;
//   403  "not_platform_site": any other site;
//   400  a day that isn't one, or isn't over;
//   503  "console_unavailable": the server has no Tenancy::ControlAccess, or
//        the list of sites can't be read.
void PostAdminSiteDailyTotals(
    EndpointAuthHelper& helper, const crow::request& req, crow::response& resp);

}  // namespace Endpoints
