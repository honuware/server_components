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

std::vector<char> MakeJpegWithoutPixels(uint16_t width, uint16_t height, JpegScans scans) {
    const std::string size = BigEndian((static_cast<uint32_t>(height) << 16) | width);
    // The frame's marker says how the file is coded: C0 baseline, C1 extended
    // (which allows other block sizes), C2 progressive.
    char frameMarker = '\xc0';
    // The last coefficient the first scan holds. A progressive file's first scan
    // has only number 0; and outside one, a last coefficient of 0 is how libjpeg
    // is told that the blocks are one pixel.
    char lastCoefficient = 63;
    if (scans == JpegScans::kProgressive) {
        frameMarker = '\xc2';
        lastCoefficient = 0;
    } else if (scans == JpegScans::kOnePixelBlocks) {
        frameMarker = '\xc1';
        lastCoefficient = 0;
    }
    // The scan's colours, each its number and its Huffman tables: all three, or
    // the first alone when each has a scan of its own.
    const bool threeColours = scans == JpegScans::kOne || scans == JpegScans::kProgressive;
    const std::string scanColours = threeColours
        ? std::string("\x03\x01\x00\x02\x00\x03\x00", 7) : std::string("\x01\x01\x00", 3);

    // Each part is its marker, its length (2 bytes), then its data.
    const std::string jpeg = std::string("\xff\xd8")
        // The frame: 8 bits a sample, the size, and three colours, each its
        // number, its sampling (1 x 1) and its quantization table.
        + "\xff" + frameMarker + std::string("\x00\x11\x08", 3) + size
        + std::string("\x03\x01\x11\x00\x02\x11\x00\x03\x11\x00", 10)
        // The scan: its colours, then the first and last coefficient it holds.
        + std::string("\xff\xda\x00", 3) + static_cast<char>(scanColours.size() + 5)
        + scanColours + '\0' + lastCoefficient + '\0';
    return std::vector<char>(jpeg.begin(), jpeg.end());
}

}  // namespace Test
}  // namespace ImageResize
