#pragma once

#include <cstdint>
#include <string>

#include "util/mail/mail_helper.h"

namespace Assistant {

// The email each of a studio's admins gets when one of them changes the most the
// studio will pay for extra helpdesk messages (Helpdesk Phase 11): who did, when,
// and from what to what. Plain text, so nothing in a name is taken for markup.
::Mail::MailMessage MakeExtraChargeLimitMail(const ::Mail::MailAddress& from,
    const ::Mail::MailAddress& to, const std::string& changedBy, int64_t changedUs,
    const std::string& timeZone, int64_t fromCents, int64_t toCents);

}  // namespace Assistant
