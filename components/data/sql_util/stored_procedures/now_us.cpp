#include "now_us.h"

namespace StoredProcedures {

namespace {

// The wall clock (clock_timestamp(), not the transaction's start), plus the
// test clock's offset when the connection carries one (util/clock.h, 6b.2).
// The setting is unset on an ordinary connection (current_setting gives
// NULL), and an empty string once a SET LOCAL of it has ended; both mean 0.
constexpr std::string_view kProcedure = R"SQL(
CREATE OR REPLACE FUNCTION now_us()
RETURNS bigint
LANGUAGE sql
AS $$
  SELECT (extract(epoch FROM clock_timestamp()) * 1000000)::bigint
       + COALESCE(NULLIF(current_setting('honuware.clock_offset_us', true), ''), '0')::bigint
$$;
)SQL";

} // namespace

void CreateNowUs(Transaction& transaction) {
    transaction.RunSqlStatement(kProcedure);
}

std::string GenerateNowUsSql() {
    return std::string(kProcedure);
}

} // namespace StoredProcedures

