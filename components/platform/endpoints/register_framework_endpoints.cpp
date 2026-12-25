#include "endpoints/register_framework_endpoints.h"

// Take the address of every framework endpoint function below so MSVC / the GNU
// linker cannot dead-strip its translation unit (and the self-registering
// RoutingBase it carries) from the honuware_platform static library. This mirrors
// the app's web_app.cpp registration table, but for the framework generic-CRUD,
// admin-metadata, and health endpoints only.
#include "endpoints/add_item.h"
#include "endpoints/add_item_fetch_primary_key.h"
#include "endpoints/db_schema.h"
#include "endpoints/delete_item.h"
#include "endpoints/get_filtered_table_rows.h"
#include "endpoints/get_fk_options.h"
#include "endpoints/get_row.h"
#include "endpoints/get_row_by_values.h"
#include "endpoints/get_rows_by_column.h"
#include "endpoints/get_table_rows.h"
#include "endpoints/health.h"
#include "endpoints/resolve_fk_display.h"
#include "endpoints/site_info.h"
#include "endpoints/page_route.h"
#include "endpoints/get_page_head.h"
#include "endpoints/get_payment_config.h"
#include "endpoints/post_stripe_webhook.h"
#include "endpoints/post_paypal_webhook.h"
#include "endpoints/post_authorize_net_webhook.h"
#include "endpoints/robots_and_sitemap.h"
#include "endpoints/web_manifest.h"
#include "endpoints/site_font_face.h"
#include "endpoints/site_asset.h"
#include "endpoints/manage_site_theme.h"
#include "endpoints/manage_site_fonts.h"
#include "endpoints/manage_site_theme_bundle.h"
#include "endpoints/merge_people.h"
#include "endpoints/update_item.h"
// Phase 0.2a (H8): account/user + photo endpoints extracted from the app.
#include "endpoints/account_activation.h"
#include "endpoints/verify.h"
#include "endpoints/login.h"
#include "endpoints/logout.h"
#include "endpoints/me.h"
#include "endpoints/remember.h"
#include "endpoints/get_user_info.h"
#include "endpoints/set_user_info.h"
#include "endpoints/update_user_password.h"
#include "endpoints/forgot_password.h"
#include "endpoints/external_sign_in.h"
#include "endpoints/external_logins.h"
#include "endpoints/stand_in_sign_in.h"
#include "endpoints/reset_password.h"
#include "endpoints/password_rules.h"
#include "endpoints/confirm_email_change.h"
#include "endpoints/has_photo.h"
#include "endpoints/upload_photo.h"
#include "endpoints/upload_user_photo.h"
#include "endpoints/delete_photo.h"
#include "endpoints/get_photo.h"
#include "endpoints/image_upload_settings.h"
// Phase 0.2b (H8): register + get_scaled_photo (with framework seams).
#include "endpoints/register.h"
#include "endpoints/get_scaled_photo.h"
#include "endpoints/public_photo.h"
// H13: the scheduled jobs every site runs.
#include "endpoints/admin_cleanup_expired_tokens.h"
#include "endpoints/admin_cleanup_login_attempts.h"
#include "endpoints/admin_cleanup_scaled_photos.h"
#include "endpoints/admin_assistant_retention.h"
#include "endpoints/admin_cleanup_idempotency_keys.h"
#include "endpoints/admin_notify_admin_alerts.h"
// Helpdesk Phase 3: the assistant.
#include "endpoints/assistant.h"
// Helpdesk Phase 10: the admins' Helpdesk page, and the platform team's queue.
#include "endpoints/assistant_reports.h"
#include "endpoints/platform_requests.h"
// Multi-tenant Phase 12: the console's code, support sign-ins, the nightly totals.
#include "endpoints/admin_site_daily_totals.h"
#include "endpoints/console_code.h"
#include "endpoints/support_sign_in.h"
// Helpdesk Phase 12: the assistant for signed-out visitors.
#include "endpoints/visitor_assistant.h"

namespace Endpoints {

// Anchor every framework endpoint's translation unit into the final link.
//
// Each endpoint .cpp registers its route through a file-scope, self-registering
// RoutingBase object. Those objects live in the honuware_platform STATIC library,
// and a static archive only yields an object file when the linker needs it to
// resolve an undefined symbol. Without a genuine reference into each TU, the
// object is never extracted, its route is never registered, and every request to
// that endpoint silently 404s.
//
// THE ADDRESSES MUST BE TAKEN INSIDE THIS FUNCTION, AND THE VOLATILE STORE IS
// LOAD-BEARING. This previously took each address into an unused
// anonymous-namespace variable at file scope:
//
//     namespace { auto g_AddItem = &Endpoints::AddItem; }   // NOT enough
//
// which works at -O0 but NOT at -O2: those variables are unused and have internal
// linkage, so the optimiser deletes them outright, the relocation disappears with
// them, the linker never extracts the object, and every framework route 404s in a
// RELEASE build. Debug keeps the variables, which is why Windows/Debug never saw
// it. Verified with the old form on gcc 14 -O2: `nm` showed
// RegisterFrameworkEndpoints() present but Endpoints::AddItem entirely ABSENT
// from the binary, while add_item.cpp.o sat in libhonuware_platform.a defining it
// — and 63 endpoint tests failed with 404.
//
// A store through a volatile object is an observable side effect the compiler may
// not elide, so each address-of below survives optimisation as a real relocation.
// Casting between function pointer types is well-defined; these are only ever
// stored, never called through.
void RegisterFrameworkEndpoints() {
    using AnchorFunc = void (*)();
    static AnchorFunc volatile anchor = nullptr;

    anchor = reinterpret_cast<AnchorFunc>(&AddItem);
    anchor = reinterpret_cast<AnchorFunc>(&AddItemFetchPrimaryKey);
    anchor = reinterpret_cast<AnchorFunc>(&GetDbSchema);
    anchor = reinterpret_cast<AnchorFunc>(&DeleteItem);
    anchor = reinterpret_cast<AnchorFunc>(&GetFilteredTableRows);
    anchor = reinterpret_cast<AnchorFunc>(&GetFkOptions);
    anchor = reinterpret_cast<AnchorFunc>(&ResolveFkDisplay);
    anchor = reinterpret_cast<AnchorFunc>(&GetRowsByColumn);
    anchor = reinterpret_cast<AnchorFunc>(&GetRow);
    anchor = reinterpret_cast<AnchorFunc>(&GetRowByValues);
    anchor = reinterpret_cast<AnchorFunc>(&GetTableRows);
    // GetHealth is overloaded; this function lives in the same TU (health.cpp).
    anchor = reinterpret_cast<AnchorFunc>(&CollectHealthProbeTargets);
    anchor = reinterpret_cast<AnchorFunc>(&GetSiteInfo);
    // Beta feedback 9.4 — the page route (Crow's catch-all).
    anchor = reinterpret_cast<AnchorFunc>(&PagePathFromUrl);
    // Beta feedback 13.1 — the page's tags for the browser, robots.txt and
    // sitemap.xml.
    anchor = reinterpret_cast<AnchorFunc>(&GetPageHead);
    // Phase 13: the browser's half of payments comes from the server, and
    // Stripe's webhook comes in.
    anchor = reinterpret_cast<AnchorFunc>(&GetPaymentConfig);
    anchor = reinterpret_cast<AnchorFunc>(&PostStripeWebhook);
    // Phase 26: PayPal's and Authorize.Net's webhooks come in.
    anchor = reinterpret_cast<AnchorFunc>(&PostPayPalWebhook);
    anchor = reinterpret_cast<AnchorFunc>(&PostAuthorizeNetWebhook);
    anchor = reinterpret_cast<AnchorFunc>(&GetRobotsTxt);
    anchor = reinterpret_cast<AnchorFunc>(&GetWebManifest);
    anchor = reinterpret_cast<AnchorFunc>(&GetSiteFontFace);
    anchor = reinterpret_cast<AnchorFunc>(&GetManageSiteTheme);
    anchor = reinterpret_cast<AnchorFunc>(&PutManageSiteTheme);
    anchor = reinterpret_cast<AnchorFunc>(&GetManageSiteFonts);
    anchor = reinterpret_cast<AnchorFunc>(&PutManageSiteFonts);
    anchor = reinterpret_cast<AnchorFunc>(&PostManageSiteFontFace);
    anchor = reinterpret_cast<AnchorFunc>(&DeleteManageSiteFontFace);
    // Phase 9 — theme bundles, plus the route their images are served from.
    anchor = reinterpret_cast<AnchorFunc>(&GetSiteAsset);
    anchor = reinterpret_cast<AnchorFunc>(&GetManageSiteThemeBundle);
    anchor = reinterpret_cast<AnchorFunc>(&PostManageSiteThemeBundleValidate);
    anchor = reinterpret_cast<AnchorFunc>(&PostManageSiteThemeBundle);
    // VAMP parity Phase 12 — merging a duplicate account into the one kept.
    anchor = reinterpret_cast<AnchorFunc>(&PostMergePeoplePreview);
    anchor = reinterpret_cast<AnchorFunc>(&PostMergePeople);
    anchor = reinterpret_cast<AnchorFunc>(&UpdateItem);

    // Phase 0.2a (H8): account/user + photo endpoints extracted from the app.
    anchor = reinterpret_cast<AnchorFunc>(&AccountActivation);
    anchor = reinterpret_cast<AnchorFunc>(&Verify);
    anchor = reinterpret_cast<AnchorFunc>(&Login);
    anchor = reinterpret_cast<AnchorFunc>(&Logout);
    anchor = reinterpret_cast<AnchorFunc>(&Me);
    anchor = reinterpret_cast<AnchorFunc>(&Remember);
    anchor = reinterpret_cast<AnchorFunc>(&GetUserInfo);
    anchor = reinterpret_cast<AnchorFunc>(&SetUserInfo);
    anchor = reinterpret_cast<AnchorFunc>(&UpdateUserPassword);
    // Finishing website Phase 11.4: forgot password.
    anchor = reinterpret_cast<AnchorFunc>(&ForgotPassword);
    anchor = reinterpret_cast<AnchorFunc>(&ResetPassword);
    anchor = reinterpret_cast<AnchorFunc>(&GetPasswordRules);
    anchor = reinterpret_cast<AnchorFunc>(&ConfirmEmailChange);
    // VAMP Phase 22: sign in with Google and Microsoft.
    anchor = reinterpret_cast<AnchorFunc>(&GetExternalSignInProviders);
    anchor = reinterpret_cast<AnchorFunc>(&GetExternalLogins);
    anchor = reinterpret_cast<AnchorFunc>(&GetStandInKeys);
    anchor = reinterpret_cast<AnchorFunc>(&GetHasPhoto);
    anchor = reinterpret_cast<AnchorFunc>(&PostUploadPhoto);
    anchor = reinterpret_cast<AnchorFunc>(&PostUploadUserPhoto);
    anchor = reinterpret_cast<AnchorFunc>(&DeletePhoto);
    anchor = reinterpret_cast<AnchorFunc>(&GetPhoto);
    // CommunityFinder CM3 Phase 2 §13.1: the image upload limit.
    anchor = reinterpret_cast<AnchorFunc>(&GetImageUploadLimit);
    anchor = reinterpret_cast<AnchorFunc>(&GetImageUploadSettings);
    anchor = reinterpret_cast<AnchorFunc>(&PutImageUploadSettings);

    // Phase 0.2b (H8): register + get_scaled_photo.
    anchor = reinterpret_cast<AnchorFunc>(&Register);
    anchor = reinterpret_cast<AnchorFunc>(&GetScaledPhoto);
    // Beta feedback 9.8 — public pictures with a stamp in the address.
    anchor = reinterpret_cast<AnchorFunc>(&GetPublicPhoto);

    // H13: the scheduled jobs every site runs.
    anchor = reinterpret_cast<AnchorFunc>(&PostAdminCleanupExpiredTokens);
    anchor = reinterpret_cast<AnchorFunc>(&PostAdminCleanupLoginAttempts);
    anchor = reinterpret_cast<AnchorFunc>(&PostAdminCleanupScaledPhotos);
    anchor = reinterpret_cast<AnchorFunc>(&PostAdminCleanupIdempotencyKeys);
    anchor = reinterpret_cast<AnchorFunc>(&PostAdminNotifyAdminAlerts);
    anchor = reinterpret_cast<AnchorFunc>(&PostAdminAssistantRetention);

    // Helpdesk Phase 3: every /api/assistant route is in assistant.cpp.
    anchor = reinterpret_cast<AnchorFunc>(&GetAssistantStatus);
    anchor = reinterpret_cast<AnchorFunc>(&PostAssistantMessage);
    // Helpdesk Phase 10.
    anchor = reinterpret_cast<AnchorFunc>(&GetAssistantUsage);
    anchor = reinterpret_cast<AnchorFunc>(&GetPlatformRequests);
    // Helpdesk Phase 12.
    anchor = reinterpret_cast<AnchorFunc>(&GetVisitorAssistantStatus);
    // Multi-tenant Phase 12.
    anchor = reinterpret_cast<AnchorFunc>(&GetConsoleStatus);
    anchor = reinterpret_cast<AnchorFunc>(&PostSupportSignIn);
    anchor = reinterpret_cast<AnchorFunc>(&PostAdminSiteDailyTotals);
}

}  // namespace Endpoints
