#include "image_resize.h"

#include <boost/gil.hpp>
#include <boost/gil/extension/io/bmp.hpp>
#include <boost/gil/extension/io/png.hpp>
#include <boost/gil/extension/io/jpeg.hpp>
#include <boost/gil/extension/numeric/sampler.hpp>
#include <boost/gil/extension/numeric/resample.hpp>
#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/device/back_inserter.hpp>
#include <boost/iostreams/stream.hpp>

#include <png.h>

#include <algorithm>
#include <cmath>
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>

// After <cstdio>, whose types they use without including it.
#include <jerror.h>
#include <jpeglib.h>

namespace ImageResize {

    namespace {
        using VectorSink = boost::iostreams::
            back_insert_device<std::vector<char>>;
        using VectorStream = boost::iostreams::stream<VectorSink>;
        // Input needs to be an array even if it is coming from a vector.
        using ArraySource = boost::iostreams::array_source;
        using ArrayStream = boost::iostreams::stream<ArraySource>;

        template <typename Device, typename Image>
        void ReadImage(Device& device, Image& image, ImageType imageType) {
            // Use read_and_convert_image instead of read_image so that
            // images with different color spaces (e.g. RGBA or grayscale
            // PNGs) are automatically converted to the destination type.
            switch (imageType) {
            case IMAGE_TYPE_BMP:
                boost::gil::read_and_convert_image(device, image, boost::gil::bmp_tag());
                break;
            case IMAGE_TYPE_JPEG:
                boost::gil::read_and_convert_image(device, image, boost::gil::jpeg_tag());
                break;
            case IMAGE_TYPE_PNG:
                boost::gil::read_and_convert_image(device, image, boost::gil::png_tag());
                break;
            }
        }

        // Does this PNG actually carry transparency?
        //
        // Asked of the FILE rather than assumed, because the two answers need
        // different pixel types and neither is safe for the other: an RGBA
        // source read as rgb8 loses its alpha (transparency turns black),
        // while an RGB source read as rgba8 comes back as garbage — a wrong
        // alpha and shifted colour, which is what the opaque-PNG guard test
        // caught. Only genuinely transparent PNGs take the RGBA path; every
        // other PNG keeps the long-standing RGB one.
        //
        // The colour type is IHDR byte 25 (libpng's own numbering): bit 2 is
        // the alpha flag, so 4 = gray+alpha and 6 = RGBA. Read straight from
        // the header — the file is already in memory and this avoids decoding
        // the image twice just to ask one question.
        //
        // Palette PNGs (3) with a tRNS chunk are transparent too, but they
        // have always gone down the RGB path and this change deliberately does
        // not alter what they do.
        bool PngHasAlphaChannel(const std::vector<char>& srcImage) {
            constexpr size_t kColourTypeOffset = 25;
            constexpr unsigned char kAlphaFlag = 4;
            if (srcImage.size() <= kColourTypeOffset) {
                return false;
            }
            const auto colourType =
                static_cast<unsigned char>(srcImage[kColourTypeOffset]);
            return (colourType & kAlphaFlag) != 0;
        }

        // Any PNG as straight (non-premultiplied) 8-bit RGBA, by libpng's own
        // simplified reader. It knows every colour type: palette PNGs with a
        // tRNS chunk, grayscale with or without alpha or tRNS, 16-bit,
        // interlaced. GIL's reader needs a pixel type chosen to match the file
        // (and an opt-in macro for gray+alpha), and a wrong guess either
        // multiplies the colour by the alpha (see-through pixels come out
        // black) or throws. A home-screen icon can come from any logo an admin
        // uploaded, so it asks libpng for RGBA and lets it do the converting.
        void ReadPngAsRgba(const std::vector<char>& srcImage, boost::gil::rgba8_image_t& out) {
            png_image png;
            std::memset(&png, 0, sizeof(png));
            png.version = PNG_IMAGE_VERSION;
            if (!png_image_begin_read_from_memory(&png, srcImage.data(), srcImage.size())) {
                const std::string message = png.message;
                png_image_free(&png);
                throw std::runtime_error("Not a readable PNG: " + message);
            }
            png.format = PNG_FORMAT_RGBA;
            if (png.width < 1 || png.height < 1) {
                png_image_free(&png);
                throw std::invalid_argument("The image has no pixels");
            }
            std::vector<png_byte> pixels(PNG_IMAGE_SIZE(png));
            if (!png_image_finish_read(&png, nullptr, pixels.data(), 0, nullptr)) {
                const std::string message = png.message;
                png_image_free(&png);
                throw std::runtime_error("Not a readable PNG: " + message);
            }
            out.recreate(static_cast<int>(png.width), static_cast<int>(png.height));
            auto view = boost::gil::view(out);
            const png_byte* in = pixels.data();
            for (int y = 0; y < view.height(); ++y) {
                for (int x = 0; x < view.width(); ++x, in += 4) {
                    view(x, y) = boost::gil::rgba8_pixel_t(in[0], in[1], in[2], in[3]);
                }
            }
        }

        // The size a PNG declares, from its first 24 bytes: the signature, then
        // the IHDR chunk's length and name, then the width and the height, each
        // four bytes with the highest first. IHDR is always the first chunk.
        //
        // Not asked of libpng, which refuses a side over a million pixels with
        // an error instead of saying what the size is. The caller has to know
        // it, to tell a person their image is too large.
        ImageDimensions ReadPngDimensions(const std::vector<char>& srcImage) {
            constexpr unsigned char kStart[] = {
                0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R' };
            constexpr size_t kWidthOffset = sizeof(kStart);
            constexpr size_t kHeightOffset = kWidthOffset + 4;
            if (srcImage.size() < kHeightOffset + 4
                || std::memcmp(srcImage.data(), kStart, sizeof(kStart)) != 0) {
                throw std::runtime_error("Not a readable PNG: it has no PNG header");
            }
            const auto readSide = [&](size_t offset) {
                uint32_t side = 0;
                for (size_t i = 0; i < 4; ++i) {
                    side = (side << 8) | static_cast<unsigned char>(srcImage[offset + i]);
                }
                // The PNG format allows no side of 0, or over 2^31 - 1.
                if (side == 0
                    || side > static_cast<uint32_t>(std::numeric_limits<int32_t>::max())) {
                    throw std::runtime_error("Not a readable PNG: its size is not valid");
                }
                return static_cast<int>(side);
            };
            return { readSide(kWidthOffset), readSide(kHeightOffset) };
        }

        static_assert(kMaxJpegSide == JPEG_MAX_DIMENSION);

        // libjpeg reports an error by calling error_exit, which must not return.
        // A C++ exception can't be thrown through its C code, so this jumps back
        // to the caller, as libjpeg's own example does.
        struct JpegErrors {
            jpeg_error_mgr base;   // first, as libjpeg only knows of this part
            std::jmp_buf jump;
            char message[JMSG_LENGTH_MAX];
        };

        void JumpOnJpegError(j_common_ptr jpeg) {
            auto* errors = reinterpret_cast<JpegErrors*>(jpeg->err);
            jpeg->err->format_message(jpeg, errors->message);
            std::longjmp(errors->jump, 1);
        }

        void IgnoreJpegWarning(j_common_ptr) {}

        // What libjpeg allocates for the coefficients of a JPEG whose header it has
        // read: nothing when all of it comes in one scan, or every colour's whole
        // blocks, rounded up to its sampling factors (jdcoefct.c). Counted in
        // blocks, not pixels, because a file can choose blocks of one pixel, each
        // still taking the memory of 64.
        int64_t JpegCoefficientBytes(const jpeg_decompress_struct& jpeg) {
            if (!jpeg_has_multiple_scans(const_cast<jpeg_decompress_struct*>(&jpeg))) {
                return 0;
            }
            const auto roundUp = [](int64_t blocks, int factor) {
                return (blocks + factor - 1) / factor * factor;
            };
            int64_t blocks = 0;
            for (int i = 0; i < jpeg.num_components; ++i) {
                const jpeg_component_info& colour = jpeg.comp_info[i];
                blocks += roundUp(colour.width_in_blocks, colour.h_samp_factor)
                    * roundUp(colour.height_in_blocks, colour.v_samp_factor);
            }
            return blocks * static_cast<int64_t>(sizeof(JBLOCK));
        }

        // The size a JPEG declares. jpeg_read_header stops where the pixels start.
        //
        // Not asked of GIL's read_image_info: libjpeg refuses a side over
        // kMaxJpegSide with an error, and GIL passes on only that there was one.
        // libjpeg has read the size by then, and the caller has to know it, to
        // tell a person their image is too large. The size is libjpeg's own
        // reading of the file, so it is always the one the decoder would use.
        ImageDimensions ReadJpegDimensions(const std::vector<char>& srcImage) {
            // Nothing with a destructor may be made between setjmp and the last
            // libjpeg call: the jump would skip it.
            jpeg_decompress_struct jpeg;
            std::memset(&jpeg, 0, sizeof(jpeg));
            JpegErrors errors;
            jpeg.err = jpeg_std_error(&errors.base);
            errors.base.error_exit = JumpOnJpegError;
            errors.base.output_message = IgnoreJpegWarning;
            if (setjmp(errors.jump)) {
                const ImageDimensions declared{
                    static_cast<int>(jpeg.image_width), static_cast<int>(jpeg.image_height), 0 };
                jpeg_destroy_decompress(&jpeg);
                if (errors.base.msg_code == JERR_IMAGE_TOO_BIG) {
                    return declared;
                }
                throw std::runtime_error(std::string("Not a readable JPEG: ") + errors.message);
            }
            jpeg_create_decompress(&jpeg);
            jpeg_mem_src(
                &jpeg, reinterpret_cast<const unsigned char*>(srcImage.data()), srcImage.size());
            jpeg_read_header(&jpeg, TRUE);
            const ImageDimensions dimensions{
                static_cast<int>(jpeg.image_width), static_cast<int>(jpeg.image_height),
                JpegCoefficientBytes(jpeg) };
            jpeg_destroy_decompress(&jpeg);
            return dimensions;
        }

        // The size a BMP declares. read_image_info stops at the header.
        template <typename FormatTag>
        ImageDimensions ReadHeaderDimensions(
            const std::vector<char>& srcImage, const FormatTag& formatTag) {
            ArraySource source(srcImage.data(), srcImage.size());
            ArrayStream inputStream(source);
            const auto header = boost::gil::read_image_info(inputStream, formatTag);
            const ImageDimensions dimensions{
                static_cast<int>(header._info._width),
                static_cast<int>(header._info._height) };
            if (dimensions.width < 1 || dimensions.height < 1) {
                throw std::runtime_error("Not a readable image: its size is not valid");
            }
            return dimensions;
        }

        template <typename Device, typename View>
        void WriteView(Device& device, View& view, ImageType imageType) {
            switch (imageType) {
            case IMAGE_TYPE_BMP:
                boost::gil::write_view(device, view, boost::gil::bmp_tag());
                break;
            case IMAGE_TYPE_JPEG:
                boost::gil::write_view(device, view, boost::gil::jpeg_tag());
                break;
            case IMAGE_TYPE_PNG:
                boost::gil::write_view(device, view, boost::gil::png_tag());
                break;
            }
        }

    }

    ImageDimensions GetImageDimensions(
        const std::vector<char>& srcImage, ImageType imageType) {
        switch (imageType) {
        case IMAGE_TYPE_BMP: {
            // GIL's reader checks neither of these: it takes bytes that aren't
            // a BMP, and reads on past the end of a short file. The width and
            // height end at byte 26.
            constexpr size_t kSizeEnd = 26;
            if (srcImage.size() < kSizeEnd || srcImage[0] != 'B' || srcImage[1] != 'M') {
                throw std::runtime_error("Not a readable BMP: it has no BMP header");
            }
            return ReadHeaderDimensions(srcImage, boost::gil::bmp_tag());
        }
        case IMAGE_TYPE_JPEG:
            return ReadJpegDimensions(srcImage);
        case IMAGE_TYPE_PNG:
            return ReadPngDimensions(srcImage);
        }
        throw std::invalid_argument("Unknown image type");
    }

    void RequireDecodableImage(const std::vector<char>& srcImage, ImageType imageType) {
        boost::gil::rgb8_image_t img;
        ArraySource source(srcImage.data(), srcImage.size());
        ArrayStream inputStream(source);
        ReadImage(inputStream, img, imageType);
    }

    std::vector<char> ResizeImage(
        const std::vector<char>& srcImage, int width, int height, ImageType imageType) {
        // A TRANSPARENT PNG keeps its alpha channel; everything else stays RGB.
        //
        // PNG is the format people use precisely BECAUSE it has transparency —
        // logos, icons, artwork meant to sit on any background. Resizing one
        // through an `rgb8_image_t` threw the alpha away (read_and_convert does
        // that conversion silently), and a fully transparent pixel is stored as
        // 0,0,0,0 — so the transparency came back BLACK. That is how the
        // membership tier icons rendered as black squares.
        //
        // Note the condition is "this PNG HAS alpha", not "this is a PNG":
        // forcing an opaque RGB PNG through the rgba8 path returns garbage (a
        // wrong alpha and shifted colour). Both directions of that conversion
        // are lossy, so ask the file — see PngHasAlphaChannel.
        //
        // This path calls png_tag directly instead of going through the
        // ReadImage/WriteView switches below, and that is LOAD-BEARING: a
        // switch instantiates all four format branches for whatever pixel type
        // it is given, and `write_view` with `jpeg_tag` does not accept RGBA —
        // the enable_if fails to compile even though only the PNG branch could
        // ever run.
        //
        // Caveat worth knowing: this resamples straight (non-premultiplied)
        // RGBA, so a hard edge against fully transparent pixels can pick up a
        // slight dark fringe. Far smaller than the solid black rectangle it
        // replaces; premultiplying around the resize is the fix if it shows.
        if (imageType == IMAGE_TYPE_PNG && PngHasAlphaChannel(srcImage)) {
            std::vector<char> result;
            boost::gil::rgba8_image_t imgSrc;
            ArraySource pngSource(srcImage.data(), srcImage.size());
            ArrayStream pngInput(pngSource);
            boost::gil::read_and_convert_image(
                pngInput, imgSrc, boost::gil::png_tag());
            boost::gil::rgba8_image_t imgDest(width, height);
            boost::gil::resize_view(
                boost::gil::const_view(imgSrc),
                boost::gil::view(imgDest),
                boost::gil::bilinear_sampler{});
            VectorSink pngSink(result);
            VectorStream pngOutput(pngSink);
            boost::gil::write_view(
                pngOutput, boost::gil::const_view(imgDest),
                boost::gil::png_tag());
            // Explicit, because the stream buffers: without it the tail of the
            // image only reaches `result` when the stream is destroyed, which
            // is after this returns. It happens to work through NRVO — the
            // local and the returned vector are the same object — but relying
            // on that is how a caller ends up with a truncated file.
            pngOutput.flush();
            return result;
        }

        std::vector<char> result;
        boost::gil::rgb8_image_t imgSrc;
        ArraySource sink(srcImage.data(), srcImage.size());
        ArrayStream inputStream(sink);
        ReadImage(inputStream, imgSrc, imageType);
        boost::gil::rgb8_image_t imgDest(width, height);
        boost::gil::resize_view(
            boost::gil::const_view(imgSrc),
            boost::gil::view(imgDest),
            boost::gil::bilinear_sampler{});
        VectorSink outputSink(result);
        VectorStream outputStream(outputSink);
        WriteView(outputStream, boost::gil::const_view(imgDest), imageType);
        outputStream.flush();   // see the PNG branch above
        return result;
    }

    std::vector<char> MakeSquareIcon(
        const std::vector<char>& srcImage, ImageType imageType, int size, RgbColor background) {
        if (size < 1) {
            throw std::invalid_argument("An icon needs a size of at least 1 pixel");
        }

        // Everything is brought to RGBA first, so one path serves every source.
        // A PNG is read as RGBA by libpng whatever its colour type (see
        // ReadPngAsRgba); a JPEG or BMP is read as RGB and given an opaque
        // alpha by hand.
        boost::gil::rgba8_image_t imgSrc;
        if (imageType == IMAGE_TYPE_PNG) {
            ReadPngAsRgba(srcImage, imgSrc);
        }
        else {
            boost::gil::rgb8_image_t imgRgb;
            ArraySource source(srcImage.data(), srcImage.size());
            ArrayStream input(source);
            ReadImage(input, imgRgb, imageType);
            imgSrc.recreate(imgRgb.dimensions());
            const auto rgbView = boost::gil::const_view(imgRgb);
            auto rgbaView = boost::gil::view(imgSrc);
            for (int y = 0; y < rgbView.height(); ++y) {
                for (int x = 0; x < rgbView.width(); ++x) {
                    const auto& pixel = rgbView(x, y);
                    rgbaView(x, y) = boost::gil::rgba8_pixel_t(
                        boost::gil::get_color(pixel, boost::gil::red_t()),
                        boost::gil::get_color(pixel, boost::gil::green_t()),
                        boost::gil::get_color(pixel, boost::gil::blue_t()),
                        255);
                }
            }
        }
        const int sourceWidth = static_cast<int>(imgSrc.width());
        const int sourceHeight = static_cast<int>(imgSrc.height());
        if (sourceWidth < 1 || sourceHeight < 1) {
            throw std::invalid_argument("The image has no pixels");
        }

        // Fully see-through pixels are stored as 0,0,0,0; resampled beside a
        // coloured edge they would drag it dark. Give them the background.
        {
            auto srcView = boost::gil::view(imgSrc);
            for (int y = 0; y < sourceHeight; ++y) {
                for (int x = 0; x < sourceWidth; ++x) {
                    if (boost::gil::get_color(srcView(x, y), boost::gil::alpha_t()) == 0) {
                        srcView(x, y) = boost::gil::rgba8_pixel_t(
                            background.red, background.green, background.blue, 0);
                    }
                }
            }
        }

        // Scale to fit the longer side, keeping the proportions.
        const double scale = static_cast<double>(size) / std::max(sourceWidth, sourceHeight);
        const int scaledWidth = std::max(1, static_cast<int>(std::lround(sourceWidth * scale)));
        const int scaledHeight = std::max(1, static_cast<int>(std::lround(sourceHeight * scale)));
        boost::gil::rgba8_image_t imgScaled(scaledWidth, scaledHeight);
        boost::gil::resize_view(
            boost::gil::const_view(imgSrc),
            boost::gil::view(imgScaled),
            boost::gil::bilinear_sampler{});

        // The canvas, then the scaled image blended onto it, centred.
        boost::gil::rgb8_image_t imgCanvas(size, size);
        auto canvasView = boost::gil::view(imgCanvas);
        boost::gil::fill_pixels(
            canvasView,
            boost::gil::rgb8_pixel_t(background.red, background.green, background.blue));
        const auto scaledView = boost::gil::const_view(imgScaled);
        const int offsetX = (size - scaledWidth) / 2;
        const int offsetY = (size - scaledHeight) / 2;
        const auto blend = [](int over, int under, int alpha) {
            return static_cast<unsigned char>((over * alpha + under * (255 - alpha) + 127) / 255);
        };
        for (int y = 0; y < scaledHeight; ++y) {
            for (int x = 0; x < scaledWidth; ++x) {
                const auto& pixel = scaledView(x, y);
                const int alpha = boost::gil::get_color(pixel, boost::gil::alpha_t());
                canvasView(offsetX + x, offsetY + y) = boost::gil::rgb8_pixel_t(
                    blend(boost::gil::get_color(pixel, boost::gil::red_t()), background.red, alpha),
                    blend(boost::gil::get_color(pixel, boost::gil::green_t()), background.green, alpha),
                    blend(boost::gil::get_color(pixel, boost::gil::blue_t()), background.blue, alpha));
            }
        }

        std::vector<char> result;
        VectorSink sink(result);
        VectorStream output(sink);
        boost::gil::write_view(output, boost::gil::const_view(imgCanvas), boost::gil::png_tag());
        output.flush();   // see ResizeImage's PNG branch
        return result;
    }

}  // namespace ImageResize
