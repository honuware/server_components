#include "util/csv_writer.h"

namespace Util {

namespace {

constexpr std::string_view kByteOrderMark = "\xEF\xBB\xBF";
constexpr std::string_view kLineEnd = "\r\n";
constexpr std::string_view kFormulaStarts = "=+-@\t\r\n";
constexpr std::string_view kNeedsQuoting = ",\";\t\r\n";

bool IsDigits(std::string_view text) {
    return !text.empty() &&
           text.find_first_not_of("0123456789") == std::string_view::npos;
}

// '-', digits, and optionally a point and more digits. Nothing else.
bool IsNegativeNumber(std::string_view cell) {
    if (cell.empty() || cell.front() != '-') {
        return false;
    }
    cell.remove_prefix(1);
    const size_t point = cell.find('.');
    if (point == std::string_view::npos) {
        return IsDigits(cell);
    }
    return IsDigits(cell.substr(0, point)) && IsDigits(cell.substr(point + 1));
}

bool NeedsFormulaGuard(std::string_view cell) {
    return !cell.empty() &&
           kFormulaStarts.find(cell.front()) != std::string_view::npos &&
           !IsNegativeNumber(cell);
}

}  // namespace

std::string CsvWriter::FormatCell(std::string_view cell) {
    std::string text;
    if (NeedsFormulaGuard(cell)) {
        text.push_back('\'');
    }
    text.append(cell);

    if (text.find_first_of(kNeedsQuoting) == std::string::npos) {
        return text;
    }

    std::string quoted = "\"";
    for (const char character : text) {
        if (character == '"') {
            quoted.push_back('"');
        }
        quoted.push_back(character);
    }
    quoted.push_back('"');
    return quoted;
}

void CsvWriter::AddRow(const StringArray& cells) {
    for (size_t i = 0; i < cells.size(); ++i) {
        if (i > 0) {
            rows_.push_back(',');
        }
        rows_.append(FormatCell(cells[i]));
    }
    rows_.append(kLineEnd);
}

std::string CsvWriter::ToString() const {
    return std::string(kByteOrderMark) + rows_;
}

}  // namespace Util
