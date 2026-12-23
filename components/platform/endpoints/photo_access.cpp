#include "photo_access.h"

#include "business_logic/auth/session.h"
#include "db_schema/people.h"
#include "endpoints/endpoint_auth_helper.h"

namespace Endpoints {

bool MayReadPhoto(
    EndpointAuthHelper& endpointAuthHelper,
    Transaction& transaction,
    std::string_view tableName,
    int64_t tableItemId) {
    const Auth::Session& session = endpointAuthHelper.GetSession();
    // IsLoggedIn first: a signed-out session's person id is -1, which is also
    // something a request can ask for.
    if (session.IsLoggedIn() && tableName == DbSchema::kPeopleTable &&
        tableItemId == session.GetPersonId()) {
        return true;
    }
    return endpointAuthHelper.IsTableAllowed(transaction, tableName);
}

}  // namespace Endpoints
