#pragma once

#include "business_logic/auth/leaked_password_checker_test_util.h"

class EndpointTestHelper;

namespace Endpoints::Test {

// Gives the test's site the password rules a real one starts with (15 characters,
// and the leak check on), in place of the easy ones other tests run with. Leaks are
// asked of the stand-in returned, never of the internet, and the test fails if it
// is asked while a request has a transaction open. Call once, after construction
// (and after KeepEachTransactionApart) and before the requests.
Auth::Test::StandInLeakedPasswordCheckerPtr UseRealPasswordRules(
    EndpointTestHelper& endpointHelper);

}  // namespace Endpoints::Test
