#pragma once

#include <string_view>

namespace Secrets {

// NOTE: WHEN ADDING A VALUE, PLEASE UPDATE FillInSecretsStringView in secret_values.cpp

// Mail server configuration keys
inline constexpr std::string_view kMailAppPassword = "mail_app_password";
inline constexpr std::string_view kMailServerName = "mail_server_name";
inline constexpr std::string_view kMailServerPort = "mail_server_port";
inline constexpr std::string_view kMailServerMethod = "mail_server_method";
// The SMTP AUTH username, when it is not the sender address. Gmail logs in
// with the mailbox address, so this stays empty there and the mail helper
// falls back to the From address; Amazon SES issues an IAM-derived username
// (an AKIA... string) that is nothing like an email address, so an SES
// deployment sets this. See Mail::ResolveSmtpUsername.
inline constexpr std::string_view kMailSmtpUsername = "mail_smtp_username";
// Phase 3.2: these are secret KEY NAMES (like every other key here); the
// brand-specific default VALUES ("Knotty Yoga and Spa" / the gmail address) are
// registered app-side in business_logic/app_secret_values.cpp. Consumers MUST
// look them up via SecretsHelper (see Mail::LoadSenderAddress) — never use the
// constant as the value.
inline constexpr std::string_view kMailSenderName = "mail_sender_name";
inline constexpr std::string_view kMailSenderAddress = "mail_sender_address";
inline constexpr std::string_view kMailActivationEmailSubject = "activation_email_subject";

// Website links
inline constexpr std::string_view kWebsiteAddress = "website_address";
inline constexpr std::string_view kWebsiteAddressLogin = "website_address_login";
inline constexpr std::string_view kWebsiteApiLinkPrefix = "api_link_prefix";
inline constexpr std::string_view kWebsiteActivationLink = "activation_link";
inline constexpr std::string_view kWebsiteLoginLink = "login_link";
// Finishing website Phase 11: the SPA route the password-reset mail points at,
// appended to kWebsiteAddressLogin as kWebsiteActivationLink is.
inline constexpr std::string_view kWebsitePasswordResetLink = "password_reset_link";
// Security finding S3: the SPA route the email-change confirmation mail points
// at, appended to kWebsiteAddressLogin the same way.
inline constexpr std::string_view kWebsiteEmailChangeLink = "email_change_link";

// VAMP Phase 22: sign in with Google and Microsoft.
//
// `external_sign_in` is a studio's choice, in ITS OWN database: "off" (the
// default), "google", "microsoft" or "both".
inline constexpr std::string_view kExternalSignIn = "external_sign_in";
// The rest live in the PLATFORM site's database, not a studio's: every studio
// signs in through one shared address (Google allows a project only ten
// domains), so the client IDs and secrets belong to the platform. All are
// empty by default, as a real credential must be; a sign-in with one empty
// is refused with a message that names it.
//
// The shared address, with scheme and no trailing slash, for example
// "https://signin.example.com". Its return path is appended to it.
inline constexpr std::string_view kExternalSignInAddress = "external_sign_in_address";
inline constexpr std::string_view kExternalSignInGoogleClientId = "external_sign_in_google_client_id";
inline constexpr std::string_view kExternalSignInGoogleClientSecret = "external_sign_in_google_client_secret";
inline constexpr std::string_view kExternalSignInMicrosoftClientId = "external_sign_in_microsoft_client_id";
inline constexpr std::string_view kExternalSignInMicrosoftClientSecret = "external_sign_in_microsoft_client_secret";
// The key that signs the short-lived state cookie on the shared address. Made
// at random the first time it is needed, so it has no default.
inline constexpr std::string_view kExternalSignInCookieKey = "external_sign_in_cookie_key";

// Tenancy plan Phase 7.1: per-tenant public branding. The SPA reads these via
// GET /api/site_info to brand a shared bundle at runtime. Brand-free KEY name;
// default VALUE is empty (the SPA falls back to its bundled logo asset), and each
// tenant sets its own via the secrets admin. Not per-brand, so it lives here
// (framework) rather than app_secret_keys.h.
inline constexpr std::string_view kSiteLogoUrl = "site_logo_url";

// Tenant Theming and Branding Phase 1: the public CONTENT SLOTS a tenant fills
// in so one built SPA bundle renders that studio's own copy. Every key here is
// served by GET /api/site_info's `content` object (see
// business_logic/branding/site_content_slots.h, which is the registry that
// decides which keys are public and how each is validated).
//
// KEY names are brand-free framework surface; the brand-content default VALUES
// are registered app-side (business_logic/app_secret_values.cpp), exactly as
// kMailSenderName does — config_secrets.name is UNIQUE, so a key gets its
// default from the framework OR the app, never both. The two URL slots below
// are the exception: their neutral default is genuinely framework-owned (empty
// == "use the SPA's bundled asset", the contract kSiteLogoUrl established), so
// they are defaulted in secret_values.cpp.
inline constexpr std::string_view kSiteLogoAlt = "site_logo_alt";
inline constexpr std::string_view kSiteBrowserTitle = "site_browser_title";
inline constexpr std::string_view kSiteFaviconUrl = "site_favicon_url";
inline constexpr std::string_view kSiteHeroHeadline = "site_hero_headline";
inline constexpr std::string_view kSiteHeroSubline = "site_hero_subline";
inline constexpr std::string_view kSiteHeroImageUrl = "site_hero_image_url";
inline constexpr std::string_view kSiteTaglineLines = "site_tagline_lines";
// The footer tagline as ARTWORK. When set, the footer renders this image and
// `site_tagline_lines` becomes its alt text; when empty, the lines are drawn as
// styled text. Two slots rather than one because the words are still needed for
// screen readers and for a tenant with no artwork.
inline constexpr std::string_view kSiteTaglineImageUrl = "site_tagline_image_url";
inline constexpr std::string_view kSiteAddressLines = "site_address_lines";
inline constexpr std::string_view kSiteContactEmail = "site_contact_email";
// The heading above the About page's body. Empty means "keep the SPA's own
// sentence", which interpolates the tenant name — so a site that never touches
// this reads exactly as it did before the slot existed. Framework-defaulted to
// "" for that reason, like the favicon and hero image.
inline constexpr std::string_view kSiteAboutHeading = "site_about_heading";
inline constexpr std::string_view kSiteAboutMarkdown = "site_about_markdown";
inline constexpr std::string_view kSiteStartIntro = "site_start_intro";
inline constexpr std::string_view kSiteMembershipBlurb = "site_membership_blurb";
// Freeform "label|url" lines, one social destination per line (OQ-T4).
inline constexpr std::string_view kSiteSocialLinks = "site_social_links";

// Tenant Theming Phase 4: the DESIGN TOKENS (`site_theme_*`) are deliberately
// NOT declared one-constant-per-key here. There are ~60 of them, nothing outside
// the theming code ever names one individually, and the mapping that matters is
// key -> CSS custom property — which only a table can express. The registry in
// business_logic/branding/site_theme_tokens.cpp is their single source of truth.
// They also have no default VALUES on either side: the SPA's stylesheet holds
// the defaults, so "no config_secrets row" is the normal state for a token.

// Auth related keys
inline constexpr std::string_view kAuthVerifyEmailTimeLimitInMicros = "auth_verify_email_time_limit_in_micros";

// Email verifaction related keys
inline constexpr std::string_view kEmailVerificationExpirationWindowInMicros = "email_verification_expiration_window_in_micros";
inline constexpr std::string_view kEmailVerificationAttemptLimit = "email_verification_attempt_limit";

// Authentication relates settings
inline constexpr std::string_view kAuthSessionMaxDuractioninMicros = "auth_session_max_duration_in_micros";
inline constexpr std::string_view kAuthDeviceTokenMaxDurationInMicros = "auth_device_token_max_duration_in_micros";
inline constexpr std::string_view kAuthSessionLastSeenUpdateDurationInMicros = "auth_session_last_seen_update_duration_in_micros";

// Argon2id password-hash cost parameters (Phase 2.5 of the security
// review). Production defaults are MODERATE — 3 ops, 256 MB. Tests
// override these to INTERACTIVE in SecretsHelperTestImpl so the suite
// stays fast.
inline constexpr std::string_view kAuthArgon2OpsLimit = "auth_argon2_ops_limit";
inline constexpr std::string_view kAuthArgon2MemLimitKb = "auth_argon2_mem_limit_kb";

// The rules for a password somebody chooses, a studio's own choice. Read them
// through Auth::LoadPasswordRules (business_logic/auth/password_policy.h), which
// says what each may hold and falls back to the default for anything else.
//
// The fewest characters: 1 to 128.
inline constexpr std::string_view kAuthPasswordMinLength = "auth_password_min_length";
// Refuse passwords known from leaks elsewhere, by asking Pwned Passwords: "true"
// or "false".
inline constexpr std::string_view kAuthPasswordCheckLeaked = "auth_password_check_leaked";
// Ask for an upper-case letter, a number and a symbol: "true" or "false".
inline constexpr std::string_view kAuthPasswordRequireMix = "auth_password_require_mix";

// Phase 5 of the security review: rate-limit / brute-force defense.
// All counts are "failures within the window"; successes don't count.
// Login bucket — per-email and per-IP independently. Also the limits on a
// signed-in person's wrong current passwords, counted apart. Hitting either
// threshold returns the same generic 429 to the client.
inline constexpr std::string_view kAuthLoginMaxFailuresPerEmailPerWindow = "auth_login_max_failures_per_email";
inline constexpr std::string_view kAuthLoginMaxFailuresPerIpPerWindow = "auth_login_max_failures_per_ip";
inline constexpr std::string_view kAuthLoginFailureWindowInMicros = "auth_login_failure_window_in_micros";
// Account lockout — sticky on `people.locked_until` for the duration.
// Triggered by a single UPDATE in the same transaction as a failed
// password-verify, so two parallel attempts at the threshold can
// over-count by at most one (acceptable).
inline constexpr std::string_view kAuthAccountLockoutAfterFailures = "auth_account_lockout_after_failures";
inline constexpr std::string_view kAuthAccountLockoutDurationInMicros = "auth_account_lockout_duration_in_micros";
// Verify (email-confirmation) bucket — per-IP only; we don't have an
// authenticated email here.
inline constexpr std::string_view kAuthVerifyMaxFailuresPerIpPerWindow = "auth_verify_max_failures_per_ip";
inline constexpr std::string_view kAuthVerifyFailureWindowInMicros = "auth_verify_failure_window_in_micros";
// Remember-me (device-token reauth) bucket — per-IP only.
inline constexpr std::string_view kAuthRememberMaxFailuresPerIpPerWindow = "auth_remember_max_failures_per_ip";
inline constexpr std::string_view kAuthRememberFailureWindowInMicros = "auth_remember_failure_window_in_micros";
// Retention for the login_attempts table — purged by the periodic
// cleanup job.
inline constexpr std::string_view kAuthLoginAttemptsRetentionInMicros = "auth_login_attempts_retention_in_micros";

// Finishing website Phase 11: forgot password.
// How long a reset link works, in minutes. The reset mail quotes it.
inline constexpr std::string_view kAuthPasswordResetTtlMinutes = "auth_password_reset_ttl_minutes";
// "Send me a link" requests. Unlike the buckets above these count EVERY
// request, not just failures: the cap exists so the button can't be used to
// flood someone's inbox, and a request "succeeds" whether or not the address
// has an account.
inline constexpr std::string_view kAuthPasswordResetMaxRequestsPerEmailPerWindow = "auth_password_reset_max_requests_per_email";
inline constexpr std::string_view kAuthPasswordResetMaxRequestsPerIpPerWindow = "auth_password_reset_max_requests_per_ip";
inline constexpr std::string_view kAuthPasswordResetRequestWindowInMicros = "auth_password_reset_request_window_in_micros";
// Using a link: failures per IP only, like verify — the caller has no
// confirmed email.
inline constexpr std::string_view kAuthPasswordResetMaxFailuresPerIpPerWindow = "auth_password_reset_max_failures_per_ip";
inline constexpr std::string_view kAuthPasswordResetFailureWindowInMicros = "auth_password_reset_failure_window_in_micros";

// PayPal webhooks: events from one address that PayPal did not vouch for. Each
// one costs calls to PayPal, so past the cap the server stops asking.
inline constexpr std::string_view kPayPalWebhookMaxFailuresPerIpPerWindow = "paypal_webhook_max_failures_per_ip";
inline constexpr std::string_view kPayPalWebhookFailureWindowInMicros = "paypal_webhook_failure_window_in_micros";

// Registering (/api/register): requests per address and per IP in a window.
// Every request counts, as for "send me a link": each one that works mails an
// activation link to whatever address was typed.
inline constexpr std::string_view kAuthRegisterMaxRequestsPerEmailPerWindow = "auth_register_max_requests_per_email";
inline constexpr std::string_view kAuthRegisterMaxRequestsPerIpPerWindow = "auth_register_max_requests_per_ip";
inline constexpr std::string_view kAuthRegisterRequestWindowInMicros = "auth_register_request_window_in_micros";

// Changing an email address (/api/set_user_info): confirmation mails per new
// address and per account in a window. Only requests that mail count.
inline constexpr std::string_view kAuthEmailChangeMaxMailsPerAddressPerWindow = "auth_email_change_max_mails_per_address";
inline constexpr std::string_view kAuthEmailChangeMaxMailsPerAccountPerWindow = "auth_email_change_max_mails_per_account";
inline constexpr std::string_view kAuthEmailChangeMailWindowInMicros = "auth_email_change_mail_window_in_micros";

// Phase 9.2 of the security review: digest delivery for admin_alerts.
// The scheduler hits /api/admin/notify_admin_alerts every N minutes;
// the endpoint reads admin_alerts inserted since `last_notified_us`,
// emails them to `recipient`, and stamps last_notified_us forward so
// the same alert is never mailed twice. Empty `recipient` makes the
// endpoint a no-op (production hasn't configured a recipient yet).
inline constexpr std::string_view kAdminAlertsRecipient = "admin_alerts_recipient";
inline constexpr std::string_view kAdminAlertsLastNotifiedUs = "admin_alerts_last_notified_us";
inline constexpr std::string_view kAdminAlertsDigestSubject = "admin_alerts_digest_subject";

// Server configuration settings
inline constexpr std::string_view kServerProductionMode = "production_mode_on";

// Payment confirmation email
inline constexpr std::string_view kMailPaymentConfirmationSubject = "payment_confirmation_email_subject";

// Admin FK picker configuration
inline constexpr std::string_view kFkPickerPreloadThreshold = "fk_picker_preload_threshold";

// Image configuration
inline constexpr std::string_view kImageMaxSourceWidth = "image_max_source_width";
inline constexpr std::string_view kImageMaxSourceHeight = "image_max_source_height";
// The most pixels (width x height) an uploaded image may have. One with more is
// refused from its header, before anything decodes it; one with fewer that is
// over the width or height above is shrunk to fit. Each one allows the decoder
// 4 bytes, so a progressive JPEG, which takes more, is refused at fewer pixels.
inline constexpr std::string_view kImageMaxSourcePixels = "image_max_source_pixels";
inline constexpr std::string_view kImageMaxUploadBytes = "image_max_upload_bytes";
inline constexpr std::string_view kImageMaxPublicScaledWidth = "image_max_public_scaled_width";
inline constexpr std::string_view kImageMaxPublicScaledHeight = "image_max_public_scaled_height";
inline constexpr std::string_view kScaledPhotoReaperIntervalUs = "scaled_photo_reaper_interval_us";
inline constexpr std::string_view kScaledPhotoMaxAgeUs = "scaled_photo_max_age_us";

// Helpdesk Phase 2: the studio's settings for the assistant. Read them through
// Assistant::LoadAssistantSettings (business_logic/assistant/assistant_settings.h),
// which checks each and says what each may hold; which model it talks to is the
// deployment's choice, in the environment (Claude::ClaudeConfig).
//
// Who may use it: a switch per group, "true" or "false".
inline constexpr std::string_view kAssistantEnabledForAdmins = "assistant_enabled_for_admins";
inline constexpr std::string_view kAssistantEnabledForStaff = "assistant_enabled_for_staff";
inline constexpr std::string_view kAssistantEnabledForMembers = "assistant_enabled_for_members";
inline constexpr std::string_view kAssistantEnabledForVisitors = "assistant_enabled_for_visitors";
// The most the studio's model calls may cost in a month, in US cents.
inline constexpr std::string_view kAssistantMonthlyBudgetCents = "assistant_monthly_budget_cents";
// Messages one person may send in a studio day.
inline constexpr std::string_view kAssistantDailyMessagesVisitor = "assistant_daily_messages_visitor";
inline constexpr std::string_view kAssistantDailyMessagesMember = "assistant_daily_messages_member";
inline constexpr std::string_view kAssistantDailyMessagesStaff = "assistant_daily_messages_staff";
inline constexpr std::string_view kAssistantDailyMessagesAdmin = "assistant_daily_messages_admin";
// Messages one person may send in a studio month. Empty: no limit.
inline constexpr std::string_view kAssistantMonthlyMessagesVisitor = "assistant_monthly_messages_visitor";
inline constexpr std::string_view kAssistantMonthlyMessagesMember = "assistant_monthly_messages_member";
inline constexpr std::string_view kAssistantMonthlyMessagesStaff = "assistant_monthly_messages_staff";
inline constexpr std::string_view kAssistantMonthlyMessagesAdmin = "assistant_monthly_messages_admin";
// Messages the whole group may send in a studio month. Empty: no limit.
inline constexpr std::string_view kAssistantGroupMonthlyMessagesVisitor = "assistant_group_monthly_messages_visitor";
inline constexpr std::string_view kAssistantGroupMonthlyMessagesMember = "assistant_group_monthly_messages_member";
inline constexpr std::string_view kAssistantGroupMonthlyMessagesStaff = "assistant_group_monthly_messages_staff";
inline constexpr std::string_view kAssistantGroupMonthlyMessagesAdmin = "assistant_group_monthly_messages_admin";
// Days a conversation is kept after its last message.
inline constexpr std::string_view kAssistantRetentionDays = "assistant_retention_days";
// What the panel calls it.
inline constexpr std::string_view kAssistantDisplayName = "assistant_display_name";
// What the studio wants it to know: parking, what to bring, who to ask.
inline constexpr std::string_view kAssistantStudioNotes = "assistant_studio_notes";
// How the studio does things, for staff and admins only. The notes above may be
// repeated to anyone; never put this in a member's or a visitor's prompt.
inline constexpr std::string_view kAssistantHouseRules = "assistant_house_rules";
// Whether admins may read a conversation someone gave a thumbs-down.
inline constexpr std::string_view kAssistantShareFlagged = "assistant_share_flagged";
//
// Helpdesk Phase 11: what the platform sets for a studio, never the studio.
// The studio's Anthropic user profile, sent with each of its requests. Empty:
// none, which only a deployment's one studio may do.
inline constexpr std::string_view kAssistantUserProfileId = "assistant_user_profile_id";
// Whether an answer is checked against what the tools returned before the person
// reads it, which costs a short model call more: "true" or "false".
inline constexpr std::string_view kAssistantSecondLook = "assistant_second_look";
// Whether a short model call first picks which of a person's tools a message needs,
// and only those areas are loaded: "true" or "false". Off here; the application may
// have another default.
inline constexpr std::string_view kAssistantPickTools = "assistant_pick_tools";
// Messages a month the studio's plan includes. 0: no allowance, only the budget.
inline constexpr std::string_view kAssistantIncludedMessages = "assistant_included_messages";
// What 1,000 messages beyond those cost the studio, in US cents.
inline constexpr std::string_view kAssistantExtraMessagePriceCentsPerThousand =
    "assistant_extra_message_price_cents_per_thousand";
// The most a studio will be charged for them in a month, in US cents. Its admins
// set it, only through Assistant::AssistantLimits::ChangeExtraChargeLimit.
inline constexpr std::string_view kAssistantExtraChargeLimitCents = "assistant_extra_charge_limit_cents";
// Not a setting: each month's extra messages and what they cost, which
// Assistant::ExtraUsage keeps.
inline constexpr std::string_view kAssistantExtraUsage = "assistant_extra_usage";
// The key that signs signed-out visitors' cookies and scrambles their network
// addresses. Made at random the first time it is needed, so it has no default,
// and it isn't a setting.
inline constexpr std::string_view kAssistantVisitorKey = "assistant_visitor_key";

// NOTE: yoga-studio DOMAIN keys (Square, subscription, scheduling, class
// check-in, provider/time-off/shift, facility buffers, non-member margin) moved
// to business_logic/app_secret_keys.h (Phase 1.3) so this framework header stays
// domain-free for the honuware extraction. They remain in namespace Secrets, so
// callers include that header alongside this one.

}  // namespace Secrets