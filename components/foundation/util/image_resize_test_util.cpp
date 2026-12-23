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

std::vector<char> MakeJpegWithoutPixels(uint16_t width, uint16_t height) {
    const std::string size = BigEndian((static_cast<uint32_t>(height) << 16) | width);
    // Each part is its marker, its length (2 bytes), then its data.
    const std::string jpeg = std::string("\xff\xd8")
        // The frame: 8 bits a sample, the size, and three colours, each its
        // number, its sampling (1 x 1) and its quantization table.
        + std::string("\xff\xc0\x00\x11\x08", 5) + size
        + std::string("\x03\x01\x11\x00\x02\x11\x00\x03\x11\x00", 10)
        // The scan: the same three colours, each with its Huffman tables, then
        // which coefficients it holds (0 to 63).
        + std::string("\xff\xda\x00\x0c\x03\x01\x00\x02\x00\x03\x00\x00\x3f\x00", 14);
    return std::vector<char>(jpeg.begin(), jpeg.end());
}

}  // namespace Test
}  // namespace ImageResize
