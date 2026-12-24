#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "sql_util/database_access/database_helper.h"
#include "sql_util/database_access/transaction.h"
#include "util/json_value.h"

namespace Video {

struct VideoTemplate {
    int64_t id = 0;  // 0: a new one
    std::string name;
    std::string kind;    // DbSchema::kVideoTemplateKind...
    Json::Value design;  // template_design.h
    bool isDefault = false;
    // The site assets it uses, by name. A save adds the ones the design names.
    std::vector<std::string> assets;
    // Read only.
    int64_t createdAtUs = 0;
    int64_t updatedAtUs = 0;
};

struct SaveTemplateResult {
    enum class Outcome { Saved, NotFound, Invalid };

    Outcome outcome = Outcome::Saved;
    int64_t id = 0;
    // For Invalid: the field at fault and what to tell the person.
    std::string field;
    std::string message;
};

// Keeps the designs a site draws around its videos, and checks them. It draws
// nothing.
class VideoTemplateService {
public:
    static constexpr size_t kMaxNameLength = 100;  // characters
    static constexpr size_t kMaxAssets = 50;

    explicit VideoTemplateService(DatabaseHelper databaseHelper);

    // Adds the template, or replaces the one with its ID. A template saved as its
    // kind's default takes the mark from the one that had it. Nothing is written
    // unless the outcome is Saved.
    SaveTemplateResult Save(Transaction& transaction, const VideoTemplate& input);
    // False when there's no such template.
    bool Delete(Transaction& transaction, int64_t templateId);
    // By kind and then name.
    std::vector<VideoTemplate> List(Transaction& transaction) const;

private:
    DatabaseHelper databaseHelper_;
};

}  // namespace Video
