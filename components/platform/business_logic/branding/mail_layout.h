#pragma once

#include <string>
#include <string_view>

#include "util/mail/tenant_branding.h"
#include "util/types.h"

class Transaction;

namespace Secrets {
class SecretsHelper;
}

// The look every email shares: the studio's body font first with Arial after,
// and the studio's Site Theme colours for the text, the panels, the borders
// and the header band. Each template used to write `font-family: Arial,
// sans-serif` and a fixed set of greys into its own styles, so no studio's
// theme reached its email.
//
// Written for knottyyoga's emails (Beta feedback 5.11) and moved here in 9.2,
// so the framework's own email (quick_account_welcome_mail) and every app's
// share it. Platform rather than services: it reads the Site Theme registry.
//
// A template puts `{mail_base_styles}` at the top of its <style> block (body,
// the neutral header band, the content panel, the footer and `.muted`), and
// names a theme colour as `{mail_surface_tint}`, `{mail_border}` and so on in
// its own rules. FormatMailBody fills them, with the template's data.
//
// Status colours stay in the templates — a cancellation's red header, a
// reminder's blue panel. They say what kind of email it is, not whose studio
// sent it, and the theme has no soft tints to take their place.
namespace Mail {

// What the email looks like when the studio's theme sets nothing: the greys
// the templates always used, so a studio without a theme sees no change.
struct MailLook {
    std::string fontFamily = "Arial, sans-serif";
    std::string text = "#333333";              // site_theme_text
    std::string ink = "#2d3748";               // site_theme_ink: headings, amounts
    std::string textMuted = "#718096";         // site_theme_text_muted: footer, asides
    std::string background = "#f7fafc";        // site_theme_background: the content panel
    std::string surface = "#ffffff";           // site_theme_surface: a white box
    std::string surfaceTint = "#edf2f7";       // site_theme_surface_tint: boxes in the panel
    std::string border = "#e2e8f0";            // site_theme_border
    std::string headerBackground = "#4a5568";  // site_theme_inverse_surface: the band
    std::string headerText = "#ffffff";        // site_theme_on_inverse_surface
};

// The studio's mail identity with its look. Built from a plain TenantBranding
// it has the neutral look above, which is what the template tests pass;
// production code loads both with LoadMailBranding.
struct MailBranding : TenantBranding {
    MailBranding() = default;
    // Implicit on purpose: every template test hands its generator a
    // TenantBranding and expects today's neutral email.
    MailBranding(const TenantBranding& branding);  // NOLINT(google-explicit-constructor)
    MailBranding(const TenantBranding& branding, MailLook look);

    MailLook look;
};

// The font-family value an email uses for the studio's body font: the
// studio's family (or families) first, then Arial, then the generic family.
// A name with a space is quoted. Empty gives `Arial, sans-serif`.
//   "Barlow"                 -> "Barlow, Arial, sans-serif"
//   "Open Sans"              -> "'Open Sans', Arial, sans-serif"
//   "Lora, serif"            -> "Lora, Arial, serif"
std::string MailFontStack(std::string_view family);

// The look from a loaded Site Theme (Branding::LoadSiteTheme's cssVariable ->
// value table, which holds only set, valid values). A token the studio hasn't
// set keeps the neutral value.
MailLook MailLookFromTheme(const KeyValueTable& theme);

// The ten theme tokens an email uses, read in one query.
MailLook LoadMailLook(Secrets::SecretsHelper& secrets, Transaction& transaction);

// LoadTenantBranding plus LoadMailLook. Every email that renders a template
// loads this rather than the bare branding.
MailBranding LoadMailBranding(Secrets::SecretsHelper& secrets, Transaction& transaction);

// The shared rules, with the look's values in: body, .header, .content,
// .footer and .muted.
std::string MailBaseStyles(const MailLook& look);

// Adds `mail_base_styles` and one `mail_*` parameter per colour to a
// template's parameters.
void AddMailLookParams(const MailLook& look, KeyValueTable& params);

// An HTML email body from its template: `params` and the look's values filled
// in with FormatHtml (util/html_escape.h), and the line endings mailio needs.
// Every value is escaped, so a name or note someone typed shows as typed. The
// look's styles and font are the server's own CSS and go in as they are; name
// in `rawKeys` any other piece of HTML the server built (rows, a footer).
std::string FormatMailBody(
    std::string_view bodyTemplate,
    KeyValueTable params,
    const MailLook& look,
    const StringViewArray& rawKeys = {});

}  // namespace Mail
