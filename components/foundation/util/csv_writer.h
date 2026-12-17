#pragma once

#include <string>
#include <string_view>

#include "util/types.h"

namespace Util {

// Builds a CSV file that a spreadsheet opens safely: RFC 4180 quoting and CRLF
// line ends, a UTF-8 byte-order mark so Excel reads accents, and a guard
// against formula injection. Cells hold what people typed (names, notes), and a
// spreadsheet runs a cell that looks like a formula when the file is opened.
//
// Every row is written as given: the header row is the caller's first AddRow.
class CsvWriter {
public:
    void AddRow(const StringArray& cells);

    // The whole file: the byte-order mark, then each row ending in CRLF.
    std::string ToString() const;

    // One cell as it goes into the file.
    //
    // A cell starting with '=', '+', '-' or '@' (or a tab or line break, which
    // a spreadsheet may skip on the way to one of those) gets a leading
    // apostrophe, so it is read as text. A plain negative number ("-25",
    // "-12.50") is left alone: it can't be a formula, and a refund or a loss
    // has to stay a number that adds up.
    //
    // Then the cell is quoted if it holds a comma, a quote or a line break, or
    // a semicolon or tab (what Excel splits on in some locales), with each
    // quote doubled.
    static std::string FormatCell(std::string_view cell);

private:
    std::string rows_;
};

}  // namespace Util
