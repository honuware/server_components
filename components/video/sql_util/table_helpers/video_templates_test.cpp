#include "sql_util/table_helpers/video_templates.h"

#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "test/src/util/database_test_helper.h"

namespace TableHelpers {
namespace {

using ::testing::ElementsAre;

KeyValueTable Row(const std::string& name, const std::string& kind, bool isDefault = false) {
    return { { "name", name }, { "kind", kind }, { "design", R"({"version":1})" },
             { "is_default", isDefault ? "true" : "false" } };
}

TEST(VideoTemplatesTableTest, AddGetUpdateDelete) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TemplatesCrud", [&](Transaction& transaction) {
        VideoTemplates templates(testDb.GetDatabaseHelper());
        const int64_t id = templates.AddTemplate(transaction, Row("now_us()", "intro"));
        KeyValueTable row = templates.GetTemplate(transaction, id);
        EXPECT_EQ(row.at("name"), "now_us()");
        EXPECT_EQ(row.at("is_default"), "f");
        EXPECT_EQ(row.at("assets"), "[]");
        EXPECT_GT(std::stoll(row.at("created_at")), 0);

        EXPECT_TRUE(templates.UpdateTemplate(transaction, id, { { "name", "Calm" } }));
        row = templates.GetTemplate(transaction, id);
        EXPECT_EQ(row.at("name"), "Calm");
        EXPECT_EQ(row.at("kind"), "intro");

        EXPECT_FALSE(templates.UpdateTemplate(transaction, id + 1000, { { "name", "No" } }));
        EXPECT_TRUE(templates.DeleteTemplate(transaction, id));
        EXPECT_FALSE(templates.DeleteTemplate(transaction, id));
        EXPECT_TRUE(templates.GetTemplate(transaction, id).empty());
    });
}

TEST(VideoTemplatesTableTest, ListsByKindAndName) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TemplatesList", [&](Transaction& transaction) {
        VideoTemplates templates(testDb.GetDatabaseHelper());
        templates.AddTemplate(transaction, Row("B", "outro"));
        templates.AddTemplate(transaction, Row("Z", "intro"));
        templates.AddTemplate(transaction, Row("A", "outro"));
        std::vector<std::string> names;
        for (const KeyValueTable& row : templates.ListAll(transaction)) {
            names.push_back(row.at("name"));
        }
        EXPECT_THAT(names, ElementsAre("Z", "A", "B"));
    });
}

TEST(VideoTemplatesTableTest, ClearDefaultLeavesOtherKinds) {
    TestDatabaseUtil testDb;
    testDb.RunInTransaction("TemplatesClear", [&](Transaction& transaction) {
        VideoTemplates templates(testDb.GetDatabaseHelper());
        templates.LockForWriting(transaction);
        const int64_t intro = templates.AddTemplate(transaction, Row("I", "intro", true));
        const int64_t outro = templates.AddTemplate(transaction, Row("O", "outro", true));
        templates.ClearDefault(transaction, "intro");
        EXPECT_EQ(templates.GetTemplate(transaction, intro).at("is_default"), "f");
        EXPECT_EQ(templates.GetTemplate(transaction, outro).at("is_default"), "t");
    });
}

}  // namespace
}  // namespace TableHelpers
