#pragma once

#include <cstdint>
#include <string_view>

#include "sql_util/database_access/transaction.h"

class EndpointAuthHelper;

namespace Endpoints {

// May the signed-in caller read this item's photo through /api/get_photo or
// /api/get_scaled_photo, or ask /api/has_photo about a person's? Yes for a table
// they may read (IsTableAllowed), and yes for their own row of `people`:
// everybody sees the photo they uploaded, in the header of every page.
//
// Their own means the session's person id. Nothing in the request says who is
// asking, and the photo isn't looked up, so the refusal is the same whether or
// not somebody else has one. False for a signed-out caller's row of `people`.
//
// A photo read this way is the caller's alone: send it `private`, and the 404
// when there is none too.
bool MayReadPhoto(
    EndpointAuthHelper& endpointAuthHelper,
    Transaction& transaction,
    std::string_view tableName,
    int64_t tableItemId);

}  // namespace Endpoints
