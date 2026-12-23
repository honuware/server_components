#pragma once

#include <cstdint>
#include <vector>

namespace ImageResize {
namespace Test {

// A PNG with a valid header saying `width` x `height`, 8-bit RGB, and no
// pixels at all: a few dozen bytes, whatever size it declares. For testing
// that an image is measured, and refused, without being decoded.
std::vector<char> MakePngWithoutPixels(uint32_t width, uint32_t height);

}  // namespace Test
}  // namespace ImageResize
