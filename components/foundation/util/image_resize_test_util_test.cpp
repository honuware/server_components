#include "image_resize.h"
#include "image_resize_test_util.h"

#include <cstring>

#include <gtest/gtest.h>

#include <png.h>

namespace ImageResize {
namespace {

// libpng checks the header's checksum, so its reading the size shows the file
// is a real PNG header and not only bytes this repo's own reader accepts.
TEST(ImageResizeTestUtilTest, MakePngWithoutPixelsHasAHeaderLibpngReads) {
    const std::vector<char> bytes = ImageResize::Test::MakePngWithoutPixels(20000, 300);
    EXPECT_LT(bytes.size(), 100u);

    png_image png;
    std::memset(&png, 0, sizeof(png));
    png.version = PNG_IMAGE_VERSION;
    ASSERT_NE(png_image_begin_read_from_memory(&png, bytes.data(), bytes.size()), 0)
        << png.message;
    EXPECT_EQ(png.width, 20000u);
    EXPECT_EQ(png.height, 300u);
    png_image_free(&png);
}

// GetImageDimensions asks libjpeg, so this too is more than this repo's word.
TEST(ImageResizeTestUtilTest, MakeJpegWithoutPixelsHasAHeaderLibjpegReads) {
    const std::vector<char> bytes = ImageResize::Test::MakeJpegWithoutPixels(20000, 300);
    EXPECT_LT(bytes.size(), 100u);
    const ImageDimensions dimensions = GetImageDimensions(bytes, IMAGE_TYPE_JPEG);
    EXPECT_EQ(dimensions.width, 20000);
    EXPECT_EQ(dimensions.height, 300);
}

}  // namespace
}  // namespace ImageResize
