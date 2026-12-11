// The libFuzzer entry point. One source, one executable per target: the
// build defines HONUWARE_FUZZ_TARGET as the function to call (see
// CMakeLists.txt in this directory).

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "fuzz/fuzz_targets.h"

#ifndef HONUWARE_FUZZ_TARGET
#error "Define HONUWARE_FUZZ_TARGET as the Fuzz:: function this executable runs"
#endif

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    HONUWARE_FUZZ_TARGET(std::string_view(reinterpret_cast<const char*>(data), size));
    return 0;
}
