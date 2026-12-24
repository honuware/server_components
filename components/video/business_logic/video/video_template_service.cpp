#include "business_logic/video/video_template_service.h"

#include <algorithm>
#include <array>
#include <set>
#include <string_view>
#include <utility>

#include "business_logic/video/template_design.h"
#include "business_logic/video/text_rules.h"
#include "db_schema/video_templates.h"
#include "sql_util/table_helpers/video_templates.h"
#include "util/types.h"

namespace Video {

namespace {

constexpr std::array kKinds = {
    DbSchema::kVideoTemplateKindIntro, DbSchema::kVideoTemplateKindOutro,
    DbSchema::kVideoTemplateKindLowerThird, DbSchema::kVideoTemplateKindCallout,
    DbSchema::kVideoTemplateKindSectionTitle };

SaveTemplateResult Invalid(std::string field, std::string message) {
    SaveTemplateResult result;
    result.outcome = SaveTemplateResult::Outcome::Invalid;
    result.field = std::move(field);
    result.message = std::move(message);
    return result;
}

// Not TableHelpers::SiteAssets::GetAssetByName, which reads the whole file.
bool AssetExists(Transaction& transaction, const std::string& name) {
    return !transaction.RunSqlStatementReturningKeyValueTableArray(
        "SELECT site_asset_id FROM site_assets WHERE name = $1", name).empty();
}

VideoTemplate FromRow(const KeyValueTable& row) {
    VideoTemplate item;
    item.id = std::stoll(row.at(std::string(DbSchema::kVideoTemplatesId)));
    item.name = row.at(std::string(DbSchema::kVideoTemplatesName));
    item.kind = row.at(std::string(DbSchema::kVideoTemplatesKind));
    item.design = Json::Value::FromText(row.at(std::string(DbSchema::kVideoTemplatesDesign)));
    item.isDefault = row.at(std::string(DbSchema::kVideoTemplatesIsDefault)) == "t";
    const Json::Value assets =
        Json::Value::FromText(row.at(std::string(DbSchema::kVideoTemplatesAssets)));
    for (const Json::Value& asset : assets.GetArray()) {
        item.assets.push_back(asset.Get<std::string>());
    }
    item.createdAtUs = std::stoll(row.at(std::string(DbSchema::kVideoTemplatesCreatedAt)));
    item.updatedAtUs = std::stoll(row.at(std::string(DbSchema::kVideoTemplatesUpdatedAt)));
    return item;
}

}  // namespace

VideoTemplateService::VideoTemplateService(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper) {}

SaveTemplateResult VideoTemplateService::Save(Transaction& transaction, const VideoTemplate& input) {
    TableHelpers::VideoTemplates table(databaseHelper_);
    // Everything below is then true until the save is done, the default above all:
    // of two saves at the same moment, the second sees what the first one made.
    table.LockForWriting(transaction);
    if (input.id != 0 && table.GetTemplate(transaction, input.id).empty()) {
        SaveTemplateResult result;
        result.outcome = SaveTemplateResult::Outcome::NotFound;
        return result;
    }
    const std::string name = Trimmed(input.name);
    if (name.empty()) {
        return Invalid("name", "Give the template a name.");
    }
    if (CheckText(name, kMaxNameLength, LineBreaks::Refused) != TextProblem::None) {
        return Invalid("name", "Use up to 100 ordinary characters for the name.");
    }
    if (std::find(kKinds.begin(), kKinds.end(), input.kind) == kKinds.end()) {
        return Invalid("kind", "The kind is intro, outro, lower_third, callout or section_title.");
    }
    const TemplateDesignCheck check = CheckTemplateDesign(input.design);
    if (!check.problem.empty()) {
        return Invalid("design", check.problem);
    }
    std::set<std::string> assets = check.assets;
    assets.insert(input.assets.begin(), input.assets.end());
    if (assets.size() > kMaxAssets) {
        return Invalid("assets", "That's too many assets: 50 at most.");
    }
    Json::JsonArray assetNames;
    for (const std::string& asset : assets) {
        // Checked before the query: Postgres takes only UTF-8.
        if (CheckText(asset, 255, LineBreaks::Refused) != TextProblem::None
            || !AssetExists(transaction, asset)) {
            return Invalid("assets", "The template uses a file the site doesn't have.");
        }
        assetNames.push_back(Json::Value(asset));
    }

    if (input.isDefault) {
        table.ClearDefault(transaction, input.kind);
    }
    const KeyValueTable row = {
        { std::string(DbSchema::kVideoTemplatesName), name },
        { std::string(DbSchema::kVideoTemplatesKind), input.kind },
        { std::string(DbSchema::kVideoTemplatesDesign), input.design.ToString() },
        { std::string(DbSchema::kVideoTemplatesIsDefault), input.isDefault ? "true" : "false" },
        { std::string(DbSchema::kVideoTemplatesAssets), Json::Value(assetNames).ToString() },
    };
    SaveTemplateResult result;
    result.id = input.id;
    if (input.id == 0) {
        result.id = table.AddTemplate(transaction, row);
    } else {
        table.UpdateTemplate(transaction, input.id, row);
    }
    return result;
}

bool VideoTemplateService::Delete(Transaction& transaction, int64_t templateId) {
    return TableHelpers::VideoTemplates(databaseHelper_).DeleteTemplate(transaction, templateId);
}

std::vector<VideoTemplate> VideoTemplateService::List(Transaction& transaction) const {
    std::vector<VideoTemplate> templates;
    for (const KeyValueTable& row :
         TableHelpers::VideoTemplates(databaseHelper_).ListAll(transaction)) {
        templates.push_back(FromRow(row));
    }
    return templates;
}

}  // namespace Video
