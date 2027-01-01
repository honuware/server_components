#include "secret_values.h"

#include "secret_keys.h"

namespace Secrets {
namespace Values {

// NOTE: WHEN ADDING A VALUE, PLEASE UPDATE FillInSecretsStringView
//
// Phase 1.3 componentization: brand-specific default values (studio name,
// gmail sender address, Knotty-Yoga email subjects, www.knottyyoga.com website
// address) AND yoga-studio domain-key defaults (Square, subscription,
// scheduling, class check-in, provider, facility, margin) moved app-side to
// business_logic/app_secret_values.cpp. This file registers only framework,
// non-brand defaults so util/secrets stays extraction-ready.

// Mail server configuration values (deployment infra, not brand)
//
// Phase 9.2 — the app password default is deliberately EMPTY, and must stay
// that way. Defaults in this file are loaded into the database on first run
// AND into the test secrets helper automatically (see CLAUDE.md), so putting
// the real credential here made every test everywhere work with no
// configuration at all. That convenience is exactly the trap: this is the one
// file a live secret must never enter, and it is also the most convenient
// place to put one. This repo is public.
//
// The live value is supplied per deployment through HONUWARE_MAIL_APP_PASSWORD,
// which the consuming application's create_database.cpp reads at seed time and
// UPDATEs over the row this default seeds. Empty means an unconfigured build
// cannot send mail — the intended failure, and far better than silently
// authenticating as the shared account. MakeMailHelper fails loud on it rather
// than handing an empty password to the SMTP server.
inline constexpr std::string_view kMailAppPasswordValue = "";
inline constexpr std::string_view kMailServerNameValue = "smtp.gmail.com";
// Use 465 for login(SSL), 587 for tls
inline constexpr std::string_view kMailServerPortValue = "465";
inline constexpr std::string_view kMailServerMethodValue = "login";
// Empty means "log in as the sender address", which is what Gmail wants and
// what every deployment did before this key existed — so an existing database
// with no row for it behaves exactly as before (LookupSecret returns "" for a
// missing row). Amazon SES is the reason it exists: its SMTP username is an
// IAM-derived AKIA... string, not an address. It is an identifier rather than
// a credential, but it is deployment-specific, so no real value belongs here.
inline constexpr std::string_view kMailSmtpUsernameValue = "";

// Website links (non-brand routing bits; the brand website ADDRESS lives
// app-side)
inline constexpr std::string_view kWebsiteApiLinkPrefixValue = "api/";
// Tenancy Phase 7.1: empty by default — the SPA falls back to its bundled logo
// asset until a tenant sets a logo URL via the secrets admin.
inline constexpr std::string_view kSiteLogoUrlValue = "";
// Tenant Theming Phase 1: the two content slots whose neutral default really is
// framework-owned — empty means "the SPA keeps its bundled asset". Every OTHER
// site_* content slot holds brand COPY, so its default is registered app-side
// (app_secret_values.cpp); config_secrets.name is UNIQUE, so exactly one side
// may default a given key.
inline constexpr std::string_view kSiteFaviconUrlValue = "";
inline constexpr std::string_view kSiteHeroImageUrlValue = "";
// Polish Phase 8.3 — same contract as the two above: empty means "no artwork,
// draw the tagline as text". A tenant that HAS artwork gets the value written
// by its own seed (knottyyoga points it at the tagline.png it seeds into
// site_assets), not by a second default here — config_secrets.name is UNIQUE,
// so exactly one side may default a key.
inline constexpr std::string_view kSiteTaglineImageUrlValue = "";
// Polish Phase 9.3 — the only COPY slot the framework defaults, and it earns
// the exception the same way the asset URLs do: empty is not "no heading", it
// is "the SPA writes the heading itself" (it interpolates the tenant's own
// name, which no fixed string here could). A studio that types a heading
// overrides it; one that never opens the editor sees no change.
inline constexpr std::string_view kSiteAboutHeadingValue = "";
// Phase 3.3 of the security review: the activation link is the SPA
// route the verification mail points at. The SPA reads the email and
// secret from the query string, immediately POSTs to /api/verify, and
// history.replaceState's the URL bar so the secret doesn't linger in
// browser history.
inline constexpr std::string_view kWebsiteActivationLinkValue = "verify";
inline constexpr std::string_view kWebsiteLoginLinkValue = "login/";
// Finishing website Phase 11: @honuware/ui's ResetPasswordComponent route
// (AUTH_ROUTES.resetPasswordPath). Like verify, the SPA reads the email and
// secret from the query string and POSTs them; the API never sees a GET.
inline constexpr std::string_view kWebsitePasswordResetLinkValue = "reset-password";
// Security finding S3: the route the email-change confirmation link opens. The
// SPA reads the current address, the new one and the secret from the query
// string and POSTs them to /api/confirm_email_change.
inline constexpr std::string_view kWebsiteEmailChangeLinkValue = "confirm-email-change";

// Auth related values
// This value is a week in microseconds
inline constexpr std::string_view kAuthVerifyEmailTimeLimitInMicrosValue = "604800000000";

// Email verifaction related values
// Phase 3.3 of the security review: expiration window dropped from one
// week to one hour. The verification mail is sent immediately after
// registration; a one-hour window covers the realistic
// "open-the-email-and-click" interval without leaving stale tokens
// alive. Operators who need a longer window can override via the
// secrets table.
// One hour in microseconds: 60 * 60 * 1,000,000 = 3,600,000,000
inline constexpr std::string_view kEmailVerificationExpirationWindowInMicrosValue = "3600000000";
inline constexpr std::string_view kEmailVerificationAttemptLimitValue = "5";

// Authentication relates settings
// This is 12 hours in microseconds 12*60*60*1,000,000 = 43200000000
inline constexpr std::string_view kAuthSessionMaxDuractioninMicrosValue = "43200000000";
// This is 30 days in microseconds 30*24*60*60*1,000,000 = 2592000000000
inline constexpr std::string_view kAuthDeviceTokenMaxDurationInMicrosValue = "2592000000000";
// This is 19 minutes in microseconds 19*60*1,000,000 = 1140000000
inline constexpr std::string_view kAuthSessionLastSeenUpdateDurationInMicrosValue = "1140000000";

// Argon2id password-hash cost — production defaults to MODERATE
// (3 ops, 256 MB). The values match libsodium's
// crypto_pwhash_OPSLIMIT_MODERATE / crypto_pwhash_MEMLIMIT_MODERATE
// constants. Phase 2.5 of the security review. The test secrets helper
// overrides these to INTERACTIVE values for speed.
inline constexpr std::string_view kAuthArgon2OpsLimitValue = "3";
inline constexpr std::string_view kAuthArgon2MemLimitKbValue = "262144";

// What the US standard (NIST SP 800-63B) asks for when a password is the only
// step: length and a leak check, not a mix of characters. The test secrets helper
// overrides the first two.
inline constexpr std::string_view kAuthPasswordMinLengthValue = "15";
inline constexpr std::string_view kAuthPasswordCheckLeakedValue = "true";
inline constexpr std::string_view kAuthPasswordRequireMixValue = "false";

// Phase 5 of the security review: brute-force defense thresholds.
// 15 minutes in microseconds: 15 * 60 * 1,000,000 = 900,000,000.
inline constexpr std::string_view kAuthLoginMaxFailuresPerEmailPerWindowValue = "10";
inline constexpr std::string_view kAuthLoginMaxFailuresPerIpPerWindowValue = "50";
inline constexpr std::string_view kAuthLoginFailureWindowInMicrosValue = "900000000";
// Account locks for 30 minutes after the threshold trips.
// 30 minutes in microseconds: 30 * 60 * 1,000,000 = 1,800,000,000.
inline constexpr std::string_view kAuthAccountLockoutAfterFailuresValue = "10";
inline constexpr std::string_view kAuthAccountLockoutDurationInMicrosValue = "1800000000";
// Verify is per-IP only — looser than login because legitimate
// users sometimes have flaky email links and re-try.
inline constexpr std::string_view kAuthVerifyMaxFailuresPerIpPerWindowValue = "30";
inline constexpr std::string_view kAuthVerifyFailureWindowInMicrosValue = "900000000";
// Remember-me is per-IP only — bumped vs login because legitimate
// SPAs can fire the remember endpoint a lot during a single session.
inline constexpr std::string_view kAuthRememberMaxFailuresPerIpPerWindowValue = "50";
inline constexpr std::string_view kAuthRememberFailureWindowInMicrosValue = "900000000";
// Retention default: 30 days. 30 * 24 * 60 * 60 * 1,000,000 = 2,592,000,000,000.
inline constexpr std::string_view kAuthLoginAttemptsRetentionInMicrosValue = "2592000000000";

// Finishing website Phase 11: forgot password. A link works for an hour.
// Requests: 5 per address and 20 per IP in any hour (one hour in
// microseconds: 60 * 60 * 1,000,000 = 3,600,000,000). Using a link: 30 wrong
// tries per IP in 15 minutes, the same as verify.
inline constexpr std::string_view kAuthPasswordResetTtlMinutesValue = "60";
// VAMP Phase 22: sign-in with Google and Microsoft is off until a studio turns
// it on. The credentials and the shared address have no default: a real client
// secret never goes in this public repository (see CLAUDE.md here).
inline constexpr std::string_view kExternalSignInValue = "off";
inline constexpr std::string_view kExternalSignInEmptyValue = "";
inline constexpr std::string_view kAuthPasswordResetMaxRequestsPerEmailPerWindowValue = "5";
inline constexpr std::string_view kAuthPasswordResetMaxRequestsPerIpPerWindowValue = "20";
inline constexpr std::string_view kAuthPasswordResetRequestWindowInMicrosValue = "3600000000";
inline constexpr std::string_view kAuthPasswordResetMaxFailuresPerIpPerWindowValue = "30";
inline constexpr std::string_view kAuthPasswordResetFailureWindowInMicrosValue = "900000000";
// Events from one address PayPal did not vouch for: 20 in 15 minutes.
inline constexpr std::string_view kPayPalWebhookMaxFailuresPerIpPerWindowValue = "20";
inline constexpr std::string_view kPayPalWebhookFailureWindowInMicrosValue = "900000000";
// Registering: the same caps as asking for a reset link, 5 per address and 20
// per IP in any hour. A studio signing up a full class on its own wifi can
// raise the second.
inline constexpr std::string_view kAuthRegisterMaxRequestsPerEmailPerWindowValue = "5";
inline constexpr std::string_view kAuthRegisterMaxRequestsPerIpPerWindowValue = "20";
inline constexpr std::string_view kAuthRegisterRequestWindowInMicrosValue = "3600000000";
// Changing an email address: 5 confirmation mails to one new address, and 5
// asked for by one account, in any hour.
inline constexpr std::string_view kAuthEmailChangeMaxMailsPerAddressPerWindowValue = "5";
inline constexpr std::string_view kAuthEmailChangeMaxMailsPerAccountPerWindowValue = "5";
inline constexpr std::string_view kAuthEmailChangeMailWindowInMicrosValue = "3600000000";

// Phase 9.2 of the security review: digest delivery for admin_alerts.
// Recipient is empty by default — operators MUST set this in
// config_secrets to opt in. An empty recipient turns the digest job
// into a no-op (the endpoint short-circuits before constructing a
// mail message) so a freshly-deployed system doesn't fail-loop
// trying to send to an empty address. (The brand digest SUBJECT lives
// app-side.)
inline constexpr std::string_view kAdminAlertsRecipientValue = "";
// Initialized to 0 so the first run picks up the entire history.
// Operators who want to skip the backfill can edit the secret to
// `now_us()` once before enabling the job.
inline constexpr std::string_view kAdminAlertsLastNotifiedUsValue = "0";

// Server configuration settings
inline constexpr std::string_view kServerProductionModeValue = "false";

// Admin FK picker configuration
inline constexpr std::string_view kFkPickerPreloadThresholdValue = "50";

// Image configuration
inline constexpr std::string_view kImageMaxSourceWidthValue = "4096";
inline constexpr std::string_view kImageMaxSourceHeightValue = "4096";
// Room for a 64-megapixel phone photo (9248 x 6936). Decoding takes at most 4
// bytes for each pixel of the limit, so 260 MB for one upload, and the copy
// shrunk to the width and height above up to 67 MB more. A progressive JPEG
// takes more a pixel, so it is refused from 26 megapixels (37 with the usual
// chroma subsampling).
inline constexpr std::string_view kImageMaxSourcePixelsValue = "65000000";
inline constexpr std::string_view kImageMaxUploadBytesValue = "10485760";  // 10MB
inline constexpr std::string_view kImageMaxPublicScaledWidthValue = "800";
inline constexpr std::string_view kImageMaxPublicScaledHeightValue = "800";
// 24 hours in microseconds: 24*60*60*1,000,000 = 86400000000
inline constexpr std::string_view kScaledPhotoReaperIntervalUsValue = "86400000000";
// 30 days in microseconds: 30*24*60*60*1,000,000 = 2592000000000
inline constexpr std::string_view kScaledPhotoMaxAgeUsValue = "2592000000000";

// Helpdesk Phase 2. Off for everyone until the studio turns it on. An empty
// monthly limit means there is none; a daily limit is always a number.
inline constexpr std::string_view kAssistantOffValue = "false";
inline constexpr std::string_view kAssistantNoLimitValue = "";
inline constexpr std::string_view kAssistantMonthlyBudgetCentsValue = "2500";  // 25 USD
inline constexpr std::string_view kAssistantDailyMessagesVisitorValue = "10";
inline constexpr std::string_view kAssistantDailyMessagesMemberValue = "30";
inline constexpr std::string_view kAssistantDailyMessagesStaffValue = "100";
inline constexpr std::string_view kAssistantDailyMessagesAdminValue = "200";
inline constexpr std::string_view kAssistantMonthlyMessagesVisitorValue = "30";
inline constexpr std::string_view kAssistantMonthlyMessagesMemberValue = "100";
inline constexpr std::string_view kAssistantGroupMonthlyMessagesVisitorValue = "300";
inline constexpr std::string_view kAssistantRetentionDaysValue = "30";
inline constexpr std::string_view kAssistantDisplayNameValue = "Help";
inline constexpr std::string_view kAssistantStudioNotesValue = "";
inline constexpr std::string_view kAssistantHouseRulesValue = "";
inline constexpr std::string_view kAssistantShareFlaggedValue = "true";
inline constexpr std::string_view kAssistantNoProfileValue = "";
inline constexpr std::string_view kAssistantNoAllowanceValue = "0";
inline constexpr std::string_view kAssistantExtraMessagePriceValue = "400";  // 4 USD per 1,000
inline constexpr std::string_view kAssistantNoExtraChargeValue = "0";

void FillInAssistantSecrets(std::function<void(std::string_view, std::string_view)> addSecret) {
    addSecret(kAssistantEnabledForAdmins, kAssistantOffValue);
    addSecret(kAssistantEnabledForStaff, kAssistantOffValue);
    addSecret(kAssistantEnabledForMembers, kAssistantOffValue);
    addSecret(kAssistantEnabledForVisitors, kAssistantOffValue);
    addSecret(kAssistantMonthlyBudgetCents, kAssistantMonthlyBudgetCentsValue);
    addSecret(kAssistantDailyMessagesVisitor, kAssistantDailyMessagesVisitorValue);
    addSecret(kAssistantDailyMessagesMember, kAssistantDailyMessagesMemberValue);
    addSecret(kAssistantDailyMessagesStaff, kAssistantDailyMessagesStaffValue);
    addSecret(kAssistantDailyMessagesAdmin, kAssistantDailyMessagesAdminValue);
    addSecret(kAssistantMonthlyMessagesVisitor, kAssistantMonthlyMessagesVisitorValue);
    addSecret(kAssistantMonthlyMessagesMember, kAssistantMonthlyMessagesMemberValue);
    addSecret(kAssistantMonthlyMessagesStaff, kAssistantNoLimitValue);
    addSecret(kAssistantMonthlyMessagesAdmin, kAssistantNoLimitValue);
    addSecret(kAssistantGroupMonthlyMessagesVisitor, kAssistantGroupMonthlyMessagesVisitorValue);
    addSecret(kAssistantGroupMonthlyMessagesMember, kAssistantNoLimitValue);
    addSecret(kAssistantGroupMonthlyMessagesStaff, kAssistantNoLimitValue);
    addSecret(kAssistantGroupMonthlyMessagesAdmin, kAssistantNoLimitValue);
    addSecret(kAssistantRetentionDays, kAssistantRetentionDaysValue);
    addSecret(kAssistantDisplayName, kAssistantDisplayNameValue);
    addSecret(kAssistantStudioNotes, kAssistantStudioNotesValue);
    addSecret(kAssistantHouseRules, kAssistantHouseRulesValue);
    addSecret(kAssistantShareFlagged, kAssistantShareFlaggedValue);
    addSecret(kAssistantUserProfileId, kAssistantNoProfileValue);
    addSecret(kAssistantSecondLook, kAssistantOffValue);
    addSecret(kAssistantPickTools, kAssistantOffValue);
    addSecret(kAssistantIncludedMessages, kAssistantNoAllowanceValue);
    addSecret(kAssistantExtraMessagePriceCentsPerThousand, kAssistantExtraMessagePriceValue);
    addSecret(kAssistantExtraChargeLimitCents, kAssistantNoExtraChargeValue);
}

// PLEASE KEEP THESE IN SYNC WITH secrets/secret_keys.h
void FillInSecretsStringView(std::function<void(std::string_view, std::string_view)> addSecret) {
    addSecret(kMailAppPassword, kMailAppPasswordValue);
    addSecret(kMailServerName, kMailServerNameValue);
    addSecret(kMailServerPort, kMailServerPortValue);
    addSecret(kMailServerMethod, kMailServerMethodValue);
    addSecret(kMailSmtpUsername, kMailSmtpUsernameValue);
    addSecret(kWebsiteLoginLink, kWebsiteLoginLinkValue);
    addSecret(kWebsiteApiLinkPrefix, kWebsiteApiLinkPrefixValue);
    addSecret(kWebsiteActivationLink, kWebsiteActivationLinkValue);
    addSecret(kWebsitePasswordResetLink, kWebsitePasswordResetLinkValue);
    addSecret(kWebsiteEmailChangeLink, kWebsiteEmailChangeLinkValue);
    addSecret(kSiteLogoUrl, kSiteLogoUrlValue);
    addSecret(kSiteFaviconUrl, kSiteFaviconUrlValue);
    addSecret(kSiteHeroImageUrl, kSiteHeroImageUrlValue);
    addSecret(kSiteTaglineImageUrl, kSiteTaglineImageUrlValue);
    addSecret(kSiteAboutHeading, kSiteAboutHeadingValue);
    addSecret(kAuthVerifyEmailTimeLimitInMicros, kAuthVerifyEmailTimeLimitInMicrosValue);
    addSecret(kEmailVerificationExpirationWindowInMicros, kEmailVerificationExpirationWindowInMicrosValue);
    addSecret(kEmailVerificationAttemptLimit, kEmailVerificationAttemptLimitValue);
    addSecret(kAuthSessionMaxDuractioninMicros, kAuthSessionMaxDuractioninMicrosValue);
    addSecret(kAuthDeviceTokenMaxDurationInMicros, kAuthDeviceTokenMaxDurationInMicrosValue);
    addSecret(kAuthSessionLastSeenUpdateDurationInMicros, kAuthSessionLastSeenUpdateDurationInMicrosValue);
    addSecret(kAuthArgon2OpsLimit, kAuthArgon2OpsLimitValue);
    addSecret(kAuthArgon2MemLimitKb, kAuthArgon2MemLimitKbValue);
    addSecret(kAuthPasswordMinLength, kAuthPasswordMinLengthValue);
    addSecret(kAuthPasswordCheckLeaked, kAuthPasswordCheckLeakedValue);
    addSecret(kAuthPasswordRequireMix, kAuthPasswordRequireMixValue);
    addSecret(kAuthLoginMaxFailuresPerEmailPerWindow, kAuthLoginMaxFailuresPerEmailPerWindowValue);
    addSecret(kAuthLoginMaxFailuresPerIpPerWindow, kAuthLoginMaxFailuresPerIpPerWindowValue);
    addSecret(kAuthLoginFailureWindowInMicros, kAuthLoginFailureWindowInMicrosValue);
    addSecret(kAuthAccountLockoutAfterFailures, kAuthAccountLockoutAfterFailuresValue);
    addSecret(kAuthAccountLockoutDurationInMicros, kAuthAccountLockoutDurationInMicrosValue);
    addSecret(kAuthVerifyMaxFailuresPerIpPerWindow, kAuthVerifyMaxFailuresPerIpPerWindowValue);
    addSecret(kAuthVerifyFailureWindowInMicros, kAuthVerifyFailureWindowInMicrosValue);
    addSecret(kAuthRememberMaxFailuresPerIpPerWindow, kAuthRememberMaxFailuresPerIpPerWindowValue);
    addSecret(kAuthRememberFailureWindowInMicros, kAuthRememberFailureWindowInMicrosValue);
    addSecret(kAuthLoginAttemptsRetentionInMicros, kAuthLoginAttemptsRetentionInMicrosValue);
    addSecret(kAuthPasswordResetTtlMinutes, kAuthPasswordResetTtlMinutesValue);
    addSecret(kExternalSignIn, kExternalSignInValue);
    addSecret(kExternalSignInAddress, kExternalSignInEmptyValue);
    addSecret(kExternalSignInGoogleClientId, kExternalSignInEmptyValue);
    addSecret(kExternalSignInGoogleClientSecret, kExternalSignInEmptyValue);
    addSecret(kExternalSignInMicrosoftClientId, kExternalSignInEmptyValue);
    addSecret(kExternalSignInMicrosoftClientSecret, kExternalSignInEmptyValue);
    addSecret(kAuthPasswordResetMaxRequestsPerEmailPerWindow, kAuthPasswordResetMaxRequestsPerEmailPerWindowValue);
    addSecret(kAuthPasswordResetMaxRequestsPerIpPerWindow, kAuthPasswordResetMaxRequestsPerIpPerWindowValue);
    addSecret(kAuthPasswordResetRequestWindowInMicros, kAuthPasswordResetRequestWindowInMicrosValue);
    addSecret(kAuthPasswordResetMaxFailuresPerIpPerWindow, kAuthPasswordResetMaxFailuresPerIpPerWindowValue);
    addSecret(kAuthPasswordResetFailureWindowInMicros, kAuthPasswordResetFailureWindowInMicrosValue);
    addSecret(kPayPalWebhookMaxFailuresPerIpPerWindow, kPayPalWebhookMaxFailuresPerIpPerWindowValue);
    addSecret(kPayPalWebhookFailureWindowInMicros, kPayPalWebhookFailureWindowInMicrosValue);
    addSecret(kAuthRegisterMaxRequestsPerEmailPerWindow, kAuthRegisterMaxRequestsPerEmailPerWindowValue);
    addSecret(kAuthRegisterMaxRequestsPerIpPerWindow, kAuthRegisterMaxRequestsPerIpPerWindowValue);
    addSecret(kAuthRegisterRequestWindowInMicros, kAuthRegisterRequestWindowInMicrosValue);
    addSecret(kAuthEmailChangeMaxMailsPerAddressPerWindow, kAuthEmailChangeMaxMailsPerAddressPerWindowValue);
    addSecret(kAuthEmailChangeMaxMailsPerAccountPerWindow, kAuthEmailChangeMaxMailsPerAccountPerWindowValue);
    addSecret(kAuthEmailChangeMailWindowInMicros, kAuthEmailChangeMailWindowInMicrosValue);
    addSecret(kAdminAlertsRecipient, kAdminAlertsRecipientValue);
    addSecret(kAdminAlertsLastNotifiedUs, kAdminAlertsLastNotifiedUsValue);
    addSecret(kServerProductionMode, kServerProductionModeValue);
    addSecret(kFkPickerPreloadThreshold, kFkPickerPreloadThresholdValue);
    addSecret(kImageMaxSourceWidth, kImageMaxSourceWidthValue);
    addSecret(kImageMaxSourceHeight, kImageMaxSourceHeightValue);
    addSecret(kImageMaxSourcePixels, kImageMaxSourcePixelsValue);
    addSecret(kImageMaxUploadBytes, kImageMaxUploadBytesValue);
    addSecret(kImageMaxPublicScaledWidth, kImageMaxPublicScaledWidthValue);
    addSecret(kImageMaxPublicScaledHeight, kImageMaxPublicScaledHeightValue);
    addSecret(kScaledPhotoReaperIntervalUs, kScaledPhotoReaperIntervalUsValue);
    addSecret(kScaledPhotoMaxAgeUs, kScaledPhotoMaxAgeUsValue);
    FillInAssistantSecrets(addSecret);
}

void FillInSecretsString(std::function<void(const std::string&, const std::string&)> addSecret) {
    FillInSecretsStringView(
        [&](std::string_view key, std::string_view value) {
            addSecret(std::string(key), std::string(value));
        });
}

}
}  // namespace Secrets
