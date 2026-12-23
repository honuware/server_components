#include "business_logic/branding/mail_layout.h"

#include <set>
#include <utility>
#include <vector>

#include "business_logic/branding/site_theme_tokens.h"
#include "sql_util/database_access/transaction.h"
#include "util/html_escape.h"
#include "util/secrets/secrets_helper.h"

namespace Mail {

namespace {

// The rules every template shares. `.header` is the neutral band; a template
// whose header carries a status colour overrides its background after this.
constexpr std::string_view kBaseStyles =
R"CSS(        body { font-family: {font_family}; line-height: 1.6; color: {text}; max-width: 600px; margin: 0 auto; padding: 20px; }
        .header { background-color: {header_background}; color: {header_text}; padding: 20px; text-align: center; }
        .content { padding: 20px; background-color: {background}; }
        .footer { text-align: center; padding: 20px; color: {text_muted}; font-size: 12px; }
        .muted { color: {text_muted}; })CSS";

// The Site Theme variables an email's look is made of.
const std::set<std::string_view>& MailVariables() {
    static const std::set<std::string_view> kMailVariables = {
        "--font-body", "--theme-text", "--theme-ink", "--theme-text-muted",
        "--theme-background", "--theme-surface", "--theme-surface-tint",
        "--theme-border", "--theme-inverse-surface", "--theme-on-inverse-surface",
    };
    return kMailVariables;
}

// CSS's generic families: these end a stack and are never quoted.
const std::set<std::string>& GenericFamilies() {
    static const std::set<std::string> kGeneric = {
        "serif", "sans-serif", "monospace", "cursive", "fantasy", "system-ui",
        "ui-serif", "ui-sans-serif", "ui-monospace", "ui-rounded", "emoji",
        "math", "fangsong",
    };
    return kGeneric;
}

// Splits a font-family list on the commas between names (not inside quotes)
// and trims each name.
std::vector<std::string> SplitFamilies(std::string_view list) {
    std::vector<std::string> families;
    std::string current;
    char quote = 0;
    for (char c : list) {
        if (quote != 0) {
            current += c;
            if (c == quote) {
                quote = 0;
            }
        } else if (c == '"' || c == '\'') {
            quote = c;
            current += c;
        } else if (c == ',') {
            families.push_back(StringTrim(current));
            current.clear();
        } else {
            current += c;
        }
    }
    families.push_back(StringTrim(current));
    return families;
}

bool IsQuoted(std::string_view name) {
    return name.size() >= 2 && (name.front() == '"' || name.front() == '\'')
        && name.back() == name.front();
}

std::string Unquoted(std::string_view name) {
    return IsQuoted(name) ? std::string(name.substr(1, name.size() - 2)) : std::string(name);
}

// Takes `cssVariable`'s value into `field` when the studio set it.
void Take(const KeyValueTable& theme, std::string_view cssVariable, std::string& field) {
    auto it = theme.find(std::string(cssVariable));
    if (it != theme.end() && !it->second.empty()) {
        field = it->second;
    }
}

}  // namespace

MailBranding::MailBranding(const TenantBranding& branding)
    : TenantBranding(branding) {}

MailBranding::MailBranding(const TenantBranding& branding, MailLook mailLook)
    : TenantBranding(branding), look(std::move(mailLook)) {}

std::string MailFontStack(std::string_view family) {
    std::vector<std::string> named;
    std::set<std::string> seen;
    std::string generic;
    for (const std::string& name : SplitFamilies(family)) {
        if (name.empty()) {
            continue;
        }
        const std::string bare = StringToLower(Unquoted(name));
        if (GenericFamilies().count(bare) > 0) {
            if (generic.empty()) {
                generic = bare;
            }
            continue;
        }
        // Arial goes after the studio's own families, once.
        if (bare == "arial" || !seen.insert(bare).second) {
            continue;
        }
        const bool needsQuotes = !IsQuoted(name) && name.find(' ') != std::string::npos;
        named.push_back(needsQuotes ? "'" + name + "'" : name);
    }

    std::string stack;
    for (const std::string& name : named) {
        stack += name + ", ";
    }
    return stack + "Arial, " + (generic.empty() ? std::string("sans-serif") : generic);
}

MailLook MailLookFromTheme(const KeyValueTable& theme) {
    MailLook look;
    auto font = theme.find("--font-body");
    if (font != theme.end() && !font->second.empty()) {
        look.fontFamily = MailFontStack(font->second);
    }
    Take(theme, "--theme-text", look.text);
    Take(theme, "--theme-ink", look.ink);
    Take(theme, "--theme-text-muted", look.textMuted);
    Take(theme, "--theme-background", look.background);
    Take(theme, "--theme-surface", look.surface);
    Take(theme, "--theme-surface-tint", look.surfaceTint);
    Take(theme, "--theme-border", look.border);
    Take(theme, "--theme-inverse-surface", look.headerBackground);
    Take(theme, "--theme-on-inverse-surface", look.headerText);
    return look;
}

MailLook LoadMailLook(Secrets::SecretsHelper& secrets, Transaction& transaction) {
    // Only the tokens an email uses, not the whole Site Theme (about ninety).
    // The keys and types still come from the registry, and each value is
    // checked the way LoadSiteTheme checks it (a hex colour; a font-family
    // list that can't close the declaration), so whatever reaches the <style>
    // block is safe there.
    std::vector<std::string_view> keys;
    for (const Branding::ThemeToken& token : Branding::SiteThemeTokens()) {
        if (MailVariables().count(token.cssVariable) > 0) {
            keys.push_back(token.key);
        }
    }
    KeyValueTable stored = secrets.LookupSecrets(transaction, keys);
    KeyValueTable theme;
    for (const Branding::ThemeToken& token : Branding::SiteThemeTokens()) {
        auto it = stored.find(std::string(token.key));
        if (it != stored.end() && Branding::IsValidThemeTokenValue(token.type, it->second)) {
            theme[std::string(token.cssVariable)] = it->second;
        }
    }
    return MailLookFromTheme(theme);
}

MailBranding LoadMailBranding(Secrets::SecretsHelper& secrets, Transaction& transaction) {
    return MailBranding(
        LoadTenantBranding(secrets, transaction),
        LoadMailLook(secrets, transaction));
}

std::string MailBaseStyles(const MailLook& look) {
    KeyValueTable params;
    params["font_family"] = look.fontFamily;
    params["text"] = look.text;
    params["text_muted"] = look.textMuted;
    params["background"] = look.background;
    params["header_background"] = look.headerBackground;
    params["header_text"] = look.headerText;
    return FormatString(kBaseStyles, params);
}

void AddMailLookParams(const MailLook& look, KeyValueTable& params) {
    params["mail_base_styles"] = MailBaseStyles(look);
    params["mail_font_family"] = look.fontFamily;
    params["mail_text"] = look.text;
    params["mail_ink"] = look.ink;
    params["mail_text_muted"] = look.textMuted;
    params["mail_background"] = look.background;
    params["mail_surface"] = look.surface;
    params["mail_surface_tint"] = look.surfaceTint;
    params["mail_border"] = look.border;
    params["mail_header_background"] = look.headerBackground;
    params["mail_header_text"] = look.headerText;
}

std::string FormatMailBody(
    std::string_view bodyTemplate,
    KeyValueTable params,
    const MailLook& look,
    const StringViewArray& rawKeys /* = {} */) {
    AddMailLookParams(look, params);
    // A quoted font name ('Open Sans') must keep its quotes: a <style> block
    // is CSS, where &#39; means nothing.
    StringViewArray allRawKeys = { "mail_base_styles", "mail_font_family" };
    allRawKeys.insert(allRawKeys.end(), rawKeys.begin(), rawKeys.end());
    return NormalizeCrLf(FormatHtml(bodyTemplate, params, allRawKeys));
}

}  // namespace Mail
