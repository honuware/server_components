# Mail Directory

This directory is the SMTP mail-sending service for the application. It is part
of the **services** layer (alongside `util/secrets`).

## Layer position (foundation → data → services)

`util/mail` sits in the **services** layer, which is **above** the **data**
layer (`sql_util`) and **below** the **platform**/business-logic layers. See the
"Component layer order" subsection of the root `CLAUDE.md` for the full stack and
the audited include edges.

**`util/mail` may include `sql_util/database_access` — this is conformant, not a
violation.** `MakeMailHelper(Transaction&, SecretsHelperPtr)` reads the SMTP
server / port / credentials out of the `config_secrets` table through
`SecretsHelper`, so `mail_helper.cpp` includes
`sql_util/database_access/transaction.h`. Because services sit one layer *above*
data, that is a downward dependency. Do **not** try to remove the `Transaction`
parameter to "clean up" the include — the dependency is by design and is what
lets the mailer resolve its configuration at call time.

Allowed includes from this directory:
- `util/*` (foundation + the sibling `util/secrets` service)
- `sql_util/database_access/*` (data layer — `Transaction`)
- standard library

NOT allowed (would be upward back-edges):
- `business_logic/*`
- `endpoints/*`

When the code is extracted into components, this directory becomes part of
`honuware_services` (with `util/secrets`), depending on `honuware_data`
(`sql_util`) and `honuware_foundation` (`util` core).

## File Overview

| File | Purpose |
|------|---------|
| `tenant_branding.h` | `Mail::TenantBranding` struct (studio name, sender, website) substituted into framework mail bodies so they carry no hardcoded brand |
| `mail_helper.h` | `MailAddress` / `MailMessage` value types and the `MailHelper` interface |
| `mail_helper.cpp` | Writes the message with mailio (`MailMessageText`) and sends it; `MakeMailHelper(Transaction&, SecretsHelperPtr)` reads SMTP config from `config_secrets`. Every `MakeMailHelper` answers its helper wrapped in `WithoutUndeliverableRecipients`, which never sends to an `.invalid` address |
| `smtp_session.h/cpp` | One timed connection to the mail server. It says what `mailio::smtps` says; the header has why it isn't `mailio::smtps` |
| `mail_helper_test_util.h/cpp` | `TestMailHelper` — in-memory capture of sent messages for tests |

## Names

A sender or recipient may have any name. `ToMailioAddress` in `mail_helper.cpp`
puts it on one line and, when mailio would refuse it, encodes it (RFC 2047). It
refuses an address with a line break, a space or a bracket in it, as mailio checks
only an address that is all ASCII.
`TestMailHelper` only stores messages: to test what is really sent, or that mailio
takes it, use `MailMessageText`.

## An app's own headers

`MailMessage::AddHeader(name, value)` adds a header, such as the pair that gives
a mailing its unsubscribe button:

```cpp
message.AddHeader("List-Unsubscribe", "<https://studio.example/api/unsubscribe?t=...>");
message.AddHeader("List-Unsubscribe-Post", "List-Unsubscribe=One-Click");
```

It throws `std::invalid_argument` for anything that could turn into a second
header, a recipient or body text (line breaks and every other control character),
for a name the helper writes itself (From, To, Subject, Content-anything and so
on), and for the same name twice. `mail_helper.h` has the whole list. Our own code
writes these lines, not mailio, which breaks a value at 78 characters, even inside
an address. A message with no added header is the text mailio alone writes.

## When sending fails: only `MailNotSentError` is safe to retry

`SendMail` throws `Mail::MailNotSentError` when connecting or signing in failed:
the server never saw any of the message, so sending it again can't send it twice.
**Retry on that and nothing else.** Any other exception comes from the message
itself or from handing it over. A refusal (`mailio::smtp_error`) would most likely
be refused again, and a connection that failed or went quiet
(`mailio::dialog_error`) may have failed after the server accepted the message.

Those two are also a `Mail::FailedBeforeMessage` when the server had seen none of
the message: it refused the sender, a recipient or `DATA`, or was lost by then.
The failure can't depend on what the message says, so `/api/register` can tell
the person about it. It isn't a reason to retry.

A mail server that goes quiet holds the caller for 60 seconds
(`kDefaultMailTimeout`): that long for connecting and signing in together, then
for each answer. A caller that catches `std::exception` needs no change.

Tests never reach the internet: `smtp_session_test.cpp` runs a mail server of its
own on the loopback address.

## Framework mail bodies must stay brand-free

Framework mail builders (e.g. `business_logic/auth/person_verify_mail.cpp`,
`quick_account_welcome_mail.cpp`) must not hardcode a studio name — they take a
`Mail::TenantBranding` and substitute `{studio_name}` via `FormatString`. App-side
mail builders (`payment/`, `scheduling/`) keep their own literals for now and are
only parameterized in the tenancy project's Phase 4.5. Always wrap generated
bodies with `NormalizeCrLf()` (see the root CLAUDE.md "Email Body Generation").
