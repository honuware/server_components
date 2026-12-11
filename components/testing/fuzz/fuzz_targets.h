#pragma once

#include <string_view>

// Better using Claude for Agentic development, 6d.1: fuzz targets for the
// parsers that read what a browser (or anyone) sends.
//
// Each function takes one input of arbitrary bytes and exercises one parser
// with it. A crash, a sanitizer report, or a broken check (the function calls
// std::abort() when a round trip comes back different) is a finding.
//
// Two ways in:
//   * libFuzzer: with HONUWARE_BUILD_FUZZERS=ON (clang only), each target gets
//     an executable, honuware_fuzz_<name>, whose LLVMFuzzerTestOneInput calls
//     it. The Linux sanitizer gate builds and runs them.
//   * FuzzTargetsTest (fuzz_targets_test.cpp) runs every target over a fixed
//     set of inputs in the ordinary test suite, so the targets compile and run
//     on every platform, and an input a fuzzer once found can be added there
//     to keep it fixed.
namespace Fuzz {

// Json::Value::FromText, then ToString and back. Invalid JSON may throw;
// valid JSON must read back as the same value after its first trip.
void FuzzJson(std::string_view input);

// The Cookie header, through Crow's CookieParser and the CsrfGuard
// middleware. Input: the Cookie header, then optionally '\n' and the
// X-CSRF-Token header.
void FuzzCookies(std::string_view input);

// A query string, through crow::query_string (what req.url_params reads)
// and URLDecode / URLEncodeQueryValue, whose round trip must be exact.
void FuzzQueryString(std::string_view input);

// FormatString. Input: the template, then optionally '\n' and lines of
// key=value for the table.
void FuzzFormatString(std::string_view input);

}  // namespace Fuzz
