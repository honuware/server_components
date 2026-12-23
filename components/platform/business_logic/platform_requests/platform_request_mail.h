#pragma once

#include "util/mail/mail_helper.h"
#include "util/types.h"

namespace PlatformRequests {

// The email that tells a request's sender what became of it: the reply to their
// question, or that their feature request is approved, or declined and why.
// `request` is its platform_requests row, already answered; `from` is the
// platform site's sender address. Plain text, so nothing in anyone's words is
// taken for markup.
::Mail::MailMessage MakeAnswerMail(const ::Mail::MailAddress& from, const KeyValueTable& request);

}  // namespace PlatformRequests
