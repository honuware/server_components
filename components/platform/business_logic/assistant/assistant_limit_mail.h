#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "util/mail/mail_helper.h"

namespace Assistant {

// The email each of a studio's admins gets when one of them changes the most the
// studio will pay for extra helpdesk messages (Helpdesk Phase 11): who did, when,
// and from what to what. Plain text, so nothing in a name is taken for markup.
::Mail::MailMessage MakeExtraChargeLimitMail(const ::Mail::MailAddress& from,
    const ::Mail::MailAddress& to, const std::string& changedBy, int64_t changedUs,
    const std::string& timeZone, int64_t fromCents, int64_t toCents);

// Sends them one after another, waiting for each, so run it on another thread.
// It never throws: one that fails is logged, and doesn't keep the change from the
// other admins. With no mail service it logs that and sends nothing.
void SendExtraChargeLimitMails(
    const ::Mail::MailHelperPtr& mail, const std::vector<::Mail::MailMessage>& messages);

}  // namespace Assistant
