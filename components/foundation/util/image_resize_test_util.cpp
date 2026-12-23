#include "image_resize_test_util.h"

#include <string>
#include <string_view>

#include <zlib.h>

namespace ImageResize {
namespace Test {
namespace {

std::string BigEndian(uint32_t number) {
    std::string bytes;
    for (int shift = 24; shift >= 0; shift -= 8) {
        bytes.push_back(static_cast<char>((number >> shift) & 0xff));
    }
    return bytes;
}

// A PNG chunk: the data's length, the name, the data, and a checksum of the
// name and data.
std::string Chunk(std::string_view name, std::string_view data) {
    const std::string checked = std::string(name) + std::string(data);
    const auto checksum = static_cast<uint32_t>(crc32(
        0, reinterpret_cast<const Bytef*>(checked.data()), static_cast<uInt>(checked.size())));
    return BigEndian(static_cast<uint32_t>(data.size())) + checked + BigEndian(checksum);
}

}  // namespace

std::vector<char> MakePngWithoutPixels(uint32_t width, uint32_t height) {
    // Bit depth 8, colour type 2 (RGB), and the only compression, filter and
    // plain (not interlaced) methods there are.
    constexpr std::string_view kEightBitRgb("\x08\x02\x00\x00\x00", 5);
    const std::string png = std::string("\x89PNG\r\n\x1a\n")
        + Chunk("IHDR", BigEndian(width) + BigEndian(height) + std::string(kEightBitRgb))
        + Chunk("IDAT", "")
        + Chunk("IEND", "");
    return std::vector<char>(png.begin(), png.end());
}

}  // namespace Test
}  // namespace ImageResize
