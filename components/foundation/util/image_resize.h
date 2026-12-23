#pragma once

#include <cstddef>
#include <vector>

namespace ImageResize {

    // Phase 11: IMAGE_TYPE_TIFF removed. TIFF was never used, and libtiff was one
    // of the two original VS2026 blockers; dropping it takes libtiff out of all
    // three dependency graphs. Note libjpeg used to be reached transitively
    // THROUGH libtiff — honuware_foundation now links ${JPEG_LIB} explicitly
    // (see util/CMakeLists.txt), which had to land first.
    enum ImageType { IMAGE_TYPE_BMP, IMAGE_TYPE_JPEG, IMAGE_TYPE_PNG };

    // The longest side libjpeg decodes. A JPEG can declare up to 65535.
    inline constexpr int kMaxJpegSide = 65500;

    struct ImageDimensions {
        int width = 0;
        int height = 0;
    };

    struct RgbColor {
        unsigned char red = 255;
        unsigned char green = 255;
        unsigned char blue = 255;
    };

    // The image's size, read from the file's header alone: no pixel is decoded
    // and nothing is allocated for one. A file of a few KB can declare a size
    // that would take gigabytes to decode, so an upload is measured with this
    // before anything decodes it. It is the declared size even when that is more
    // than the decoder takes (see kMaxJpegSide). Throws std::runtime_error (or the decoder's
    // own std::exception) when the header can't be read. A good header says
    // nothing about the pixels after it: see RequireDecodableImage.
    ImageDimensions GetImageDimensions(const std::vector<char>& srcImage, ImageType imageType);

    // Decodes the whole image and throws a std::exception if it can't be. It
    // takes width x height x 3 bytes, so check GetImageDimensions first.
    void RequireDecodableImage(const std::vector<char>& srcImage, ImageType imageType);

    std::vector<char> ResizeImage(const std::vector<char>& srcImage, int width, int height, ImageType imageType);

    // A `size` x `size` opaque PNG holding the image, scaled to fit with its
    // proportions kept and centred, over `background`. For a home-screen icon:
    // a logo that isn't square must not be stretched, and transparency has to
    // land on a colour we chose (iOS paints it black). A transparent PNG's
    // see-through pixels take the background colour before the resize, so its
    // edges don't pick up a dark fringe. Throws std::invalid_argument for a
    // `size` under 1 or an image with no pixels.
    std::vector<char> MakeSquareIcon(
        const std::vector<char>& srcImage, ImageType imageType, int size, RgbColor background);

}  // namespace ImageResize
