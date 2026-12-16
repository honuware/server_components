#pragma once

#include <string>
#include <string_view>

#include <crow/http_response.h>

#include "util/csv_writer.h"

namespace Endpoints {

// Answers `resp` with `csv` as a file the browser saves: 200, text/csv in
// UTF-8, `Content-Disposition: attachment` under `fileName` (cleaned by
// CsvDownloadFileName), and no-store, since an export holds people's details.
//
// The endpoint checks who is asking before it calls this.
void WriteCsvResponse(crow::response& resp,
                      const Util::CsvWriter& csv,
                      std::string_view fileName);

// The name a download is saved under: letters, digits, spaces, '.', '_' and
// '-' are kept, and each run of anything else becomes one '-', so a name built
// from what someone typed can't break out of the header or point at a folder.
// Ends in ".csv"; "export.csv" when nothing usable is left.
std::string CsvDownloadFileName(std::string_view fileName);

}  // namespace Endpoints
