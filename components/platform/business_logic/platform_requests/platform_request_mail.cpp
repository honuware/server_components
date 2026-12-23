#include "business_logic/platform_requests/platform_request_mail.h"

#include <stdexcept>
#include <string>
#include <string_view>

#include "db_schema/platform_requests.h"

namespace PlatformRequests {

namespace {

// Mail lines have a length limit, and people type whole paragraphs on one.
constexpr size_t kLineBytes = 76;

const std::string& Column(const KeyValueTable& request, std::string_view name) {
    return request.at(std::string(name));
}

// Each line of `text` with `prefix` in front, broken at spaces to fit
// kLineBytes. A longer word stays whole.
std::string Wrapped(std::string_view text, std::string_view prefix) {
    std::string wrapped;
    while (true) {
        const size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        do {
            size_t cut = line.size();
            if (prefix.size() + line.size() > kLineBytes) {
                cut = line.rfind(' ', kLineBytes - prefix.size());
                if (cut == std::string_view::npos || cut == 0) cut = line.find(' ', 1);
                if (cut == std::string_view::npos) cut = line.size();
            }
            wrapped += std::string(prefix) + std::string(line.substr(0, cut)) + "\n";
            line.remove_prefix(cut);
            if (!line.empty() && line.front() == ' ') line.remove_prefix(1);
        } while (!line.empty());
        if (end == std::string_view::npos) return wrapped;
        text.remove_prefix(end + 1);
    }
}

}  // namespace

::Mail::MailMessage MakeAnswerMail(const ::Mail::MailAddress& from, const KeyValueTable& request) {
    const std::string& status = Column(request, DbSchema::kPlatformRequestsStatus);
    std::string subject;
    std::string asked = "You asked the platform team for this feature:";
    std::string outcome;
    if (status == DbSchema::kPlatformRequestsStatusAnswered) {
        subject = "The platform team's reply to your question";
        asked = "You asked the platform team:";
        outcome = "Their reply:\n\n" + Wrapped(Column(request, DbSchema::kPlatformRequestsAnswer), "");
    } else if (status == DbSchema::kPlatformRequestsStatusApproved) {
        subject = "Your feature request is approved";
        outcome = "They've approved it, so it's on the list of things to build.\n";
    } else if (status == DbSchema::kPlatformRequestsStatusDeclined) {
        subject = "Your feature request was declined";
        outcome = "They've decided not to build it. Their reason:\n\n"
            + Wrapped(Column(request, DbSchema::kPlatformRequestsAnswer), "");
    } else {
        throw std::invalid_argument("MakeAnswerMail: no email for a request that is " + status);
    }

    // Put together piece by piece, not with FormatString: that would also fill
    // in a {name} somebody typed.
    ::Mail::MailMessage message(from,
        ::Mail::MailAddress{Column(request, DbSchema::kPlatformRequestsSenderName),
            Column(request, DbSchema::kPlatformRequestsSenderEmail)});
    message.SetSubject(subject);
    message.SetBodyText(NormalizeCrLf(
        "Hello " + Column(request, DbSchema::kPlatformRequestsSenderName) + ",\n\n" + asked + "\n\n"
        + Wrapped(Column(request, DbSchema::kPlatformRequestsWords), "> ") + "\n" + outcome
        + "\nYour studio's admins can see all of its requests on the website, under\n"
          "Manage, then Helpdesk.\n"));
    return message;
}

}  // namespace PlatformRequests
