#pragma once

#include <cstdint>
#include <vector>

namespace ImageResize {
namespace Test {

// A PNG with a valid header saying `width` x `height`, 8-bit RGB, and no
// pixels at all: a few dozen bytes, whatever size it declares. For testing
// that an image is measured, and refused, without being decoded.
std::vector<char> MakePngWithoutPixels(uint32_t width, uint32_t height);

// The same for a JPEG: a valid header saying `width` x `height`, in colour
// and without chroma subsampling, up to where the pixels would start.
std::vector<char> MakeJpegWithoutPixels(uint16_t width, uint16_t height);

}  // namespace Test
}  // namespace ImageResize
