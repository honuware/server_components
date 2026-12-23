#pragma once

#include <crow.h>

#include "util/json_value.h"

class EndpointAuthHelper;

namespace Endpoints {

// POST /api/admin/assistant_retention (Helpdesk Phase 2) — deletes the
// assistant's conversations the studio no longer keeps, and what only they
// used. Gated on run_scheduled_jobs; the body is ignored. Responds
// {"conversations_deleted": n, "snapshots_deleted": n, "person_usage_deleted": n}.
Json::Value PostAdminAssistantRetention(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

}  // namespace Endpoints
