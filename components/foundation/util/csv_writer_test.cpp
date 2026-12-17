#include "util/csv_writer.h"

#include <string>

#include <gtest/gtest.h>

namespace Util {
namespace {

const std::string kByteOrderMark = "\xEF\xBB\xBF";

TEST(CsvWriterTest, AnEmptyFileIsJustTheByteOrderMark) {
    CsvWriter writer;
    EXPECT_EQ(writer.ToString(), kByteOrderMark);
}

TEST(CsvWriterTest, RowsAreCommaSeparatedAndEndInCrLf) {
    CsvWriter writer;
    writer.AddRow({"name", "classes"});
    writer.AddRow({"Ada Lovelace", "12"});
    EXPECT_EQ(writer.ToString(),
              kByteOrderMark + "name,classes\r\nAda Lovelace,12\r\n");
}

TEST(CsvWriterTest, EmptyCellsKeepTheirColumns) {
    CsvWriter writer;
    writer.AddRow({"", "b", ""});
    EXPECT_EQ(writer.ToString(), kByteOrderMark + ",b,\r\n");
}

TEST(CsvWriterTest, AccentsGoThroughAsUtf8) {
    CsvWriter writer;
    writer.AddRow({"Zo\xC3\xAB Ren\xC3\xA9"});
    EXPECT_EQ(writer.ToString(), kByteOrderMark + "Zo\xC3\xAB Ren\xC3\xA9\r\n");
}

TEST(CsvWriterTest, AQuoteIsDoubledAndTheCellQuoted) {
    EXPECT_EQ(CsvWriter::FormatCell("the \"flow\" class"),
              "\"the \"\"flow\"\" class\"");
}

TEST(CsvWriterTest, ACommaQuotesTheCell) {
    EXPECT_EQ(CsvWriter::FormatCell("Lovelace, Ada"), "\"Lovelace, Ada\"");
}

TEST(CsvWriterTest, ANewlineStaysInsideAQuotedCell) {
    EXPECT_EQ(CsvWriter::FormatCell("one\ntwo"), "\"one\ntwo\"");
    EXPECT_EQ(CsvWriter::FormatCell("one\r\ntwo"), "\"one\r\ntwo\"");
    EXPECT_EQ(CsvWriter::FormatCell("one\rtwo"), "\"one\rtwo\"");
}

TEST(CsvWriterTest, OtherLocalesSeparatorsQuoteTheCell) {
    EXPECT_EQ(CsvWriter::FormatCell("a;=1+1"), "\"a;=1+1\"");
    EXPECT_EQ(CsvWriter::FormatCell("a\t=1+1"), "\"a\t=1+1\"");
}

TEST(CsvWriterTest, AnEqualsSignIsGuarded) {
    EXPECT_EQ(CsvWriter::FormatCell("=1+1"), "'=1+1");
}

TEST(CsvWriterTest, APlusSignIsGuarded) {
    EXPECT_EQ(CsvWriter::FormatCell("+1+1"), "'+1+1");
    // A phone number stays as typed rather than losing its plus.
    EXPECT_EQ(CsvWriter::FormatCell("+15555550100"), "'+15555550100");
}

TEST(CsvWriterTest, AMinusSignIsGuarded) {
    EXPECT_EQ(CsvWriter::FormatCell("-1+1"), "'-1+1");
    EXPECT_EQ(CsvWriter::FormatCell("-cmd"), "'-cmd");
    EXPECT_EQ(CsvWriter::FormatCell("-"), "'-");
    EXPECT_EQ(CsvWriter::FormatCell("-1."), "'-1.");
    EXPECT_EQ(CsvWriter::FormatCell("-.5"), "'-.5");
    EXPECT_EQ(CsvWriter::FormatCell("-1.2.3"), "'-1.2.3");
}

TEST(CsvWriterTest, APlainNegativeNumberStaysANumber) {
    EXPECT_EQ(CsvWriter::FormatCell("-25"), "-25");
    EXPECT_EQ(CsvWriter::FormatCell("-12.50"), "-12.50");
}

TEST(CsvWriterTest, AnAtSignIsGuarded) {
    EXPECT_EQ(CsvWriter::FormatCell("@SUM(A1)"), "'@SUM(A1)");
}

TEST(CsvWriterTest, ALeadingTabOrLineBreakIsGuarded) {
    EXPECT_EQ(CsvWriter::FormatCell("\t=1+1"), "\"'\t=1+1\"");
    EXPECT_EQ(CsvWriter::FormatCell("\r=1+1"), "\"'\r=1+1\"");
    EXPECT_EQ(CsvWriter::FormatCell("\n=1+1"), "\"'\n=1+1\"");
}

TEST(CsvWriterTest, AGuardedCellIsStillQuoted) {
    EXPECT_EQ(CsvWriter::FormatCell("=HYPERLINK(\"x\",\"y\")"),
              "\"'=HYPERLINK(\"\"x\"\",\"\"y\"\")\"");
}

TEST(CsvWriterTest, AFormulaCharacterLaterInTheCellIsLeftAlone) {
    EXPECT_EQ(CsvWriter::FormatCell("a=b+c-d@e"), "a=b+c-d@e");
}

TEST(CsvWriterTest, AddRowGuardsAndQuotesEachCell) {
    CsvWriter writer;
    writer.AddRow({"=1", "a,b"});
    EXPECT_EQ(writer.ToString(), kByteOrderMark + "'=1,\"a,b\"\r\n");
}

}  // namespace
}  // namespace Util
