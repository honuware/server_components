#include "endpoints/csv_response.h"

#include <gtest/gtest.h>

namespace Endpoints {
namespace {

TEST(CsvResponseTest, AnswersWithTheFileAsADownload) {
    Util::CsvWriter csv;
    csv.AddRow({"name", "note"});
    csv.AddRow({"Ada", "=1+1"});

    crow::response resp;
    WriteCsvResponse(resp, csv, "people.csv");

    EXPECT_EQ(resp.code, 200);
    EXPECT_EQ(resp.get_header_value("Content-Type"), "text/csv; charset=utf-8");
    EXPECT_EQ(resp.get_header_value("Content-Disposition"),
              "attachment; filename=\"people.csv\"");
    EXPECT_EQ(resp.get_header_value("Cache-Control"), "no-store");
    EXPECT_EQ(resp.body, "\xEF\xBB\xBFname,note\r\nAda,'=1+1\r\n");
}

TEST(CsvResponseTest, ReplacesWhatWasAlreadyInTheResponse) {
    Util::CsvWriter csv;
    csv.AddRow({"name"});

    crow::response resp(500, "left over");
    resp.set_header("Content-Type", "application/json");
    WriteCsvResponse(resp, csv, "people.csv");

    EXPECT_EQ(resp.code, 200);
    EXPECT_EQ(resp.get_header_value("Content-Type"), "text/csv; charset=utf-8");
    EXPECT_EQ(resp.body, csv.ToString());
}

TEST(CsvResponseTest, TheFileNameCannotBreakTheHeaderOrNameAFolder) {
    EXPECT_EQ(CsvDownloadFileName("a\"b\r\nX-Evil: 1.csv"), "a-b-X-Evil- 1.csv");
    EXPECT_EQ(CsvDownloadFileName("../../etc/passwd"), "etc-passwd.csv");
    EXPECT_EQ(CsvDownloadFileName("c:\\temp\\x.csv"), "c-temp-x.csv");
}

TEST(CsvResponseTest, TheFileNameKeepsAnOrdinaryName) {
    EXPECT_EQ(CsvDownloadFileName("enrollment_trend 2026-01-31.csv"),
              "enrollment_trend 2026-01-31.csv");
}

TEST(CsvResponseTest, TheFileNameAlwaysEndsInCsv) {
    EXPECT_EQ(CsvDownloadFileName("people"), "people.csv");
    EXPECT_EQ(CsvDownloadFileName("PEOPLE.CSV"), "PEOPLE.csv");
    EXPECT_EQ(CsvDownloadFileName("people.exe"), "people.exe.csv");
}

TEST(CsvResponseTest, TheExtensionAppearsOnceWhenSomethingFollowsIt) {
    EXPECT_EQ(CsvDownloadFileName("people.csv."), "people.csv");
    EXPECT_EQ(CsvDownloadFileName("people.csv "), "people.csv");
    EXPECT_EQ(CsvDownloadFileName("report.csv?"), "report.csv");
    EXPECT_EQ(CsvDownloadFileName("report.CSV -."), "report.csv");
    EXPECT_EQ(CsvDownloadFileName("report .csv."), "report.csv");
    EXPECT_EQ(CsvDownloadFileName(".csv."), "export.csv");
}

TEST(CsvResponseTest, AFileNameWithNothingUsableIsExport) {
    EXPECT_EQ(CsvDownloadFileName(""), "export.csv");
    EXPECT_EQ(CsvDownloadFileName(".csv"), "export.csv");
    EXPECT_EQ(CsvDownloadFileName("..."), "export.csv");
    EXPECT_EQ(CsvDownloadFileName("\xC3\xA9"), "export.csv");
}

}  // namespace
}  // namespace Endpoints
