#include "business_logic/assistant/assistant_limit_mail.h"

#include "business_logic/assistant/assistant_amounts.h"
#include "util/date_time_util.h"
#include "util/logging.h"
#include "util/types.h"

namespace Assistant {

::Mail::MailMessage MakeExtraChargeLimitMail(const ::Mail::MailAddress& from,
    const ::Mail::MailAddress& to, const std::string& changedBy, int64_t changedUs,
    const std::string& timeZone, int64_t fromCents, int64_t toCents) {
    ::Mail::MailMessage message(from, to);
    message.SetSubject("The helpdesk's limit for extra messages is now " + Usd(toCents));
    // Put together piece by piece, not with FormatString: that would also fill in
    // a {name} somebody has.
    message.SetBodyText(NormalizeCrLf(
        "Hello,\n\n"
        + changedBy + " changed the most your studio will pay\n"
          "for extra helpdesk messages each month.\n\n"
          "From: " + Usd(fromCents) + "\n"
          "To: " + Usd(toCents) + "\n"
          "When: " + DateTimeUtil::FormatDateFromMicroseconds(changedUs, timeZone) + " at "
        + DateTimeUtil::FormatTimeFromMicroseconds(changedUs, timeZone) + "\n\n"
          "If this isn't what you want, any admin can change it on the website, in the\n"
          "studio's settings.\n"));
    return message;
}

void SendExtraChargeLimitMails(
    const ::Mail::MailHelperPtr& mail, const std::vector<::Mail::MailMessage>& messages) {
    if (!mail) {
        LogError() << "[assistant] event=no_mail about=extra_charge_limit\n";
        return;
    }
    for (const ::Mail::MailMessage& message : messages) {
        try {
            mail->SendMail(message);
        } catch (const std::exception& e) {
            LogError() << "[assistant] event=mail_failed about=extra_charge_limit error=\""
                       << e.what() << "\"\n";
        } catch (...) {
            LogError() << "[assistant] event=mail_failed about=extra_charge_limit\n";
        }
    }
}

}  // namespace Assistant
