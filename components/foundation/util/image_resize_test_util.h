#pragma once

#include <cstdint>
#include <vector>

namespace ImageResize {
namespace Test {

// A PNG with a valid header saying `width` x `height`, 8-bit RGB, and no
// pixels at all: a few dozen bytes, whatever size it declares. For testing
// that an image is measured, and refused, without being decoded.
std::vector<char> MakePngWithoutPixels(uint32_t width, uint32_t height);

// How a JPEG's pixels are sent.
enum class JpegScans {
    kOne,          // all in one scan: an ordinary (baseline) JPEG
    kProgressive,  // coarse first, then finer
    kOnePerColour, // baseline, each colour in a scan of its own
    kOnePixelBlocks, // one scan per colour, in blocks of one pixel, not 8 x 8
};

// The same for a JPEG: a valid header saying `width` x `height`, in colour
// and without chroma subsampling, up to where the pixels would start.
std::vector<char> MakeJpegWithoutPixels(
    uint16_t width, uint16_t height, JpegScans scans = JpegScans::kOne);

}  // namespace Test
}  // namespace ImageResize
