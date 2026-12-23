#pragma once

#include <exception>
#include <stdexcept>
#include <vector>

#include "mail_helper.h"

namespace Mail {

bool operator==(const Mail::MailAddress& lhs, const Mail::MailAddress& rhs);
bool operator!=(const Mail::MailAddress& lhs, const Mail::MailAddress& rhs);
bool operator==(const Mail::MailAddressList& lhs, const Mail::MailAddressList& rhs);
bool operator!=(const Mail::MailAddressList& lhs, const Mail::MailAddressList& rhs);
bool operator==(const Mail::MailAttachment& lhs, const Mail::MailAttachment& rhs);
bool operator!=(const Mail::MailAttachment& lhs, const Mail::MailAttachment& rhs);
bool operator==(const Mail::MailMessage& lhs, const Mail::MailMessage& rhs);
bool operator!=(const Mail::MailMessage& lhs, const Mail::MailMessage& rhs);
    
namespace Test {

using MailMessageList = std::vector<MailMessage>;

class TestMailHelper : public MailHelper {
public:
    TestMailHelper() = default;
    TestMailHelper(const TestMailHelper&) = delete;
    TestMailHelper& operator=(const TestMailHelper&) = delete;
    ~TestMailHelper() override = default;

    void SendMail(const MailMessage& message) override;
    const MailMessageList& GetMessages() const;
    // From now on SendMail throws this and keeps no message. Null: it works again.
    void FailWith(std::exception_ptr failure);

private:
    MailMessageList mailMessageList_;
    std::exception_ptr failure_;
};

// Stands for what the real helper throws when the server refuses the sender or
// the address, which is mailio's error rather than a std::runtime_error.
class RefusedBeforeMessage : public std::runtime_error, public FailedBeforeMessage {
public:
    using std::runtime_error::runtime_error;
};

using TestMailHelperPtr = std::shared_ptr<TestMailHelper>;

TestMailHelperPtr MakeTestMailHelper();

}  // namespace Test {
}  // namespace Mail