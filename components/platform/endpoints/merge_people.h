#pragma once

#include <crow.h>

#include "business_logic/person_merge/person_merge_rules.h"
#include "util/json_value.h"

class EndpointAuthHelper;

namespace Endpoints {

// What an application registers to say how its own tables are merged:
// webApp.SetService<Endpoints::PersonMergeRulesService>(service). The
// framework's own rules (PersonMergeRules::Framework) always apply, and the
// application's are added to them. With none registered, every other table that
// points at a person has its rows moved, which is right for a table with
// nothing special about it.
struct PersonMergeRulesService {
    PersonMerge::PersonMergeRules rules;
};

// The framework's rules plus the application's, for this app.
PersonMerge::PersonMergeRules BuildPersonMergeRules(EndpointAuthHelper& endpointAuthHelper);

// VAMP parity Phase 12: merging a duplicate account into the one being kept.
// Admin only. Both take {"kept_person_id": n, "duplicate_person_id": n}.
//
//   POST /api/manage/merge_people/preview   what a merge would do, changing nothing
//   POST /api/manage/merge_people           does it, in one transaction
//
// Both answer 200 with
//   { "kept": {id, email, first_name, last_name}, "duplicate": {...},
//     "tables": [{table, column, action, moved, deleted, dropped_as_duplicate,
//                 flags_cleared}],
//     "moved": n, "deleted": n, "dropped_as_duplicate": n }
// and the merge adds "merge_id". A table with none of the duplicate's rows is
// left out of "tables". The same account twice, one that is missing or was
// already merged away, or keeping a person without a sign-in over an account that
// has one, answers 400 / 404 with nothing changed.
Json::Value PostMergePeoplePreview(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

Json::Value PostMergePeople(
    EndpointAuthHelper& endpointAuthHelper,
    const crow::request& req,
    crow::response& resp);

}  // namespace Endpoints
