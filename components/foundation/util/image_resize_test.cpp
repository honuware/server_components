#include "image_resize.h"
#include "image_resize_test_util.h"

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <boost/gil.hpp>
#include <boost/gil/extension/io/bmp.hpp>
#include <boost/gil/extension/io/jpeg.hpp>
#include <boost/gil/extension/io/png.hpp>
#include <boost/gil/extension/numeric/sampler.hpp>
#include <boost/gil/extension/numeric/resample.hpp>
#include <boost/iostreams/device/array.hpp>
#include <boost/iostreams/device/back_inserter.hpp>
#include <boost/iostreams/stream.hpp>

#include <png.h>

#include <algorithm>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <string>

namespace ImageResize {
    namespace
    {
        using VectorSink = boost::iostreams
            ::back_insert_device<std::vector<char>>;
        using VectorStream = boost::iostreams::stream<VectorSink>;
        // Input needs to be an array even if it is coming from a vector.
        using ArraySource = boost::iostreams::array_source;
        using ArrayStream = boost::iostreams::stream<ArraySource>;

        using ::testing::Contains;
        using ::testing::ElementsAreArray;
        using ::testing::UnorderedElementsAre;
        using ::testing::ElementsAre;
        using ::testing::Eq;

        void MakeRedGreenImage(boost::gil::rgb8_image_t& img) {
            auto imgView = boost::gil::view(img);
            boost::gil::pixel<uint8_t, boost::gil::rgb_layout_t> pix;
            boost::gil::rgb8_pixel_t red(255, 0, 0);
            boost::gil::rgb8_pixel_t green(0, 255, 0);
            int halfWidth = imgView.width() / 2;
            for (int y = 0; y < imgView.height(); ++y) {
                auto iter = imgView.row_begin(y);
                for (int x = 0; x < imgView.width(); ++x) {
                    if (x < halfWidth) {
                        iter[x] = red;
                    }
                    else {
                        iter[x] = green;
                    }
                }
            }
        }

        std::vector<char> ImageToArray(const boost::gil::rgb8_image_t& img) {
            std::vector<char> result;
            VectorSink sink(result);
            VectorStream imgStream(sink);
            boost::gil::write_view(
                imgStream, 
                boost::gil::const_view(img), 
                boost::gil::jpeg_tag());
            return result;
        }

        boost::gil::rgb8_image_t ArrayToImage(const std::vector<char>& vec) {
            boost::gil::rgb8_image_t result;
            ArraySource source(vec.data(), vec.size());
            ArrayStream arrayStream(source);
            boost::gil::read_image(arrayStream, result, boost::gil::jpeg_tag());
            return result;
        }

        // Bilinear resampling frequently makes these a little off
        bool FuzzyMatch(int n1, int n2) {
            int diff = n1 - n2;
            return 5 > diff && diff > -5;
        }

        template <class Pixel>
        bool EqualPixel(const Pixel& pixel1, const Pixel& pixel2) {
            if (!FuzzyMatch(pixel1[0], pixel2[0]) || !FuzzyMatch(pixel1[1], pixel2[1]) || !FuzzyMatch(pixel1[2], pixel2[2])) {
                std::cout << "Mismatched pixels! ("
                    << (int)pixel1[0] << ", " << (int)pixel1[1] << ", " << (int)pixel1[2] << ") ("
                    << (int)pixel2[0] << ", " << (int)pixel2[1] << ", " << (int)pixel2[2] << ")\n";
                return false;
            }
            return true;
        }

        // Anything near the middle gets mangled by bilinear filtering so check the corners
        // and still do fuzzy matching.
        bool CheckCorners(
            const boost::gil::rgb8_image_t& img1,
            const boost::gil::rgb8_image_t& img2) {
            auto view1 = boost::gil::const_view(img1);
            auto view2 = boost::gil::const_view(img2);
            if (view1.width() != view2.width()
                || view1.height() != view2.height()) {
                return false;
            }
            return
                EqualPixel(view1(0, 0), view2(0, 0)) &&
                EqualPixel(view1(0, view1.height() - 1), view2(0, view1.height() - 1)) &&
                EqualPixel(view1(view1.width() - 1, 0), view2(view1.width() - 1, 0)) &&
                EqualPixel(view1(view1.width() - 1, view1.height() - 1), view2(view1.width() - 1, view1.height() - 1));
        }

        TEST(ImageResizeTest, ResizeImageBasic)
        {
            boost::gil::rgb8_image_t imgBig(64, 64), imgSmall(32, 32);
            MakeRedGreenImage(imgBig);
            MakeRedGreenImage(imgSmall);
            auto vecBig = ImageToArray(imgBig);
            auto vecSmall = ResizeImage(vecBig, 32, 32, IMAGE_TYPE_JPEG);
            ASSERT_TRUE(CheckCorners(ArrayToImage(vecSmall), imgSmall));
        }

        TEST(ImageResizeTest, GetImageDimensionsBasic)
        {
            boost::gil::rgb8_image_t img(128, 96);
            MakeRedGreenImage(img);
            auto vec = ImageToArray(img);
            auto dims = GetImageDimensions(vec, IMAGE_TYPE_JPEG);
            EXPECT_EQ(dims.width, 128);
            EXPECT_EQ(dims.height, 96);
        }

        // The size comes from the header: these files have no pixels to decode,
        // and decoding a real one of 20000 x 20000 would take 1.2 GB.
        TEST(ImageResizeTest, GetImageDimensionsReadsAPngsHeaderWithoutItsPixels)
        {
            auto dims = GetImageDimensions(
                ImageResize::Test::MakePngWithoutPixels(20000, 20000), IMAGE_TYPE_PNG);
            EXPECT_EQ(dims.width, 20000);
            EXPECT_EQ(dims.height, 20000);

            // Over the million pixels a side that libpng will read.
            dims = GetImageDimensions(
                ImageResize::Test::MakePngWithoutPixels(2147483647, 2000000), IMAGE_TYPE_PNG);
            EXPECT_EQ(dims.width, 2147483647);
            EXPECT_EQ(dims.height, 2000000);
        }

        TEST(ImageResizeTest, GetImageDimensionsReadsAJpegsHeaderWithoutItsPixels)
        {
            boost::gil::rgb8_image_t img(16, 16);
            MakeRedGreenImage(img);
            std::string jpeg;
            for (char byte : ImageToArray(img)) {
                jpeg.push_back(byte);
            }
            // The frame header: FF C0, its length (2 bytes), the bit depth (1),
            // then the height and the width, two bytes each.
            const size_t frame = jpeg.find("\xff\xc0");
            ASSERT_NE(frame, std::string::npos);
            jpeg.replace(frame + 5, 4, std::string("\xc3\x50\x9c\x40", 4));
            // The scan header, FF DA and 12 bytes for three colours, is where
            // the pixels start. Keep it, and none of them.
            const size_t scan = jpeg.find("\xff\xda");
            ASSERT_NE(scan, std::string::npos);
            jpeg.resize(scan + 14);

            const auto dims = GetImageDimensions(
                std::vector<char>(jpeg.begin(), jpeg.end()), IMAGE_TYPE_JPEG);
            EXPECT_EQ(dims.width, 40000);
            EXPECT_EQ(dims.height, 50000);
        }

        // A JPEG's sides are two bytes each, and libjpeg reads none over 65500.
        TEST(ImageResizeTest, GetImageDimensionsReadsAJpegsSizeOverWhatLibjpegDecodes)
        {
            for (int side : { kMaxJpegSide, kMaxJpegSide + 1, 65535 }) {
                auto dims = GetImageDimensions(
                    ImageResize::Test::MakeJpegWithoutPixels(side, side), IMAGE_TYPE_JPEG);
                EXPECT_EQ(dims.width, side);
                EXPECT_EQ(dims.height, side);

                dims = GetImageDimensions(
                    ImageResize::Test::MakeJpegWithoutPixels(side, 100), IMAGE_TYPE_JPEG);
                EXPECT_EQ(dims.width, side);
                EXPECT_EQ(dims.height, 100);
            }
        }

        // What libjpeg allocates for the whole image before it gives a pixel.
        TEST(ImageResizeTest, GetImageDimensionsSaysWhatAJpegOfSeveralScansTakesToDecode)
        {
            using ImageResize::Test::JpegScans;
            using ImageResize::Test::MakeJpegWithoutPixels;
            const auto extraBytes = [](const std::vector<char>& bytes, ImageType type) {
                return GetImageDimensions(bytes, type).extraDecodeBytes;
            };
            EXPECT_EQ(extraBytes(MakeJpegWithoutPixels(8060, 8060), IMAGE_TYPE_JPEG), 0);
            EXPECT_EQ(extraBytes(
                ImageResize::Test::MakePngWithoutPixels(8060, 8060), IMAGE_TYPE_PNG), 0);

            // 1008 x 1008 blocks of 64 coefficients, 2 bytes each, in 3 colours.
            constexpr int64_t kEveryCoefficient = int64_t{1008} * 1008 * 64 * 2 * 3;
            EXPECT_EQ(extraBytes(
                MakeJpegWithoutPixels(8060, 8060, JpegScans::kProgressive), IMAGE_TYPE_JPEG),
                kEveryCoefficient);
            EXPECT_EQ(extraBytes(
                MakeJpegWithoutPixels(8060, 8060, JpegScans::kOnePerColour), IMAGE_TYPE_JPEG),
                kEveryCoefficient);

            // A block for each pixel, still of 64 coefficients.
            EXPECT_EQ(extraBytes(
                MakeJpegWithoutPixels(1000, 1000, JpegScans::kOnePixelBlocks), IMAGE_TYPE_JPEG),
                int64_t{1000} * 1000 * 64 * 2 * 3);
        }

        TEST(ImageResizeTest, GetImageDimensionsReadsABmpsHeaderWithoutItsPixels)
        {
            boost::gil::rgb8_image_t img(12, 7);
            MakeRedGreenImage(img);
            std::vector<char> bmp;
            {
                VectorSink sink(bmp);
                VectorStream stream(sink);
                boost::gil::write_view(
                    stream, boost::gil::const_view(img), boost::gil::bmp_tag());
            }
            constexpr size_t kHeaderSize = 54;
            ASSERT_GT(bmp.size(), kHeaderSize);
            bmp.resize(kHeaderSize);

            auto dims = GetImageDimensions(bmp, IMAGE_TYPE_BMP);
            EXPECT_EQ(dims.width, 12);
            EXPECT_EQ(dims.height, 7);

            // A negative height means the rows run from the top down.
            const std::string minusSeven("\xf9\xff\xff\xff", 4);
            std::copy(minusSeven.begin(), minusSeven.end(), bmp.begin() + 22);
            dims = GetImageDimensions(bmp, IMAGE_TYPE_BMP);
            EXPECT_EQ(dims.width, 12);
            EXPECT_EQ(dims.height, 7);

            // A negative width means nothing.
            std::copy(minusSeven.begin(), minusSeven.end(), bmp.begin() + 18);
            EXPECT_THROW(GetImageDimensions(bmp, IMAGE_TYPE_BMP), std::exception);
        }

        TEST(ImageResizeTest, GetImageDimensionsRefusesAFileWithNoReadableHeader)
        {
            const std::vector<char> notAnImage = { 'n', 'o', 'p', 'e' };
            EXPECT_THROW(GetImageDimensions(notAnImage, IMAGE_TYPE_PNG), std::exception);
            EXPECT_THROW(GetImageDimensions(notAnImage, IMAGE_TYPE_JPEG), std::exception);
            EXPECT_THROW(GetImageDimensions(notAnImage, IMAGE_TYPE_BMP), std::exception);

            // Long enough to hold a BMP's header, but another format's.
            EXPECT_THROW(
                GetImageDimensions(ImageResize::Test::MakePngWithoutPixels(64, 64), IMAGE_TYPE_BMP),
                std::exception);

            // Cut off in the middle of the height.
            std::vector<char> cutOff = ImageResize::Test::MakePngWithoutPixels(64, 64);
            cutOff.resize(22);
            EXPECT_THROW(GetImageDimensions(cutOff, IMAGE_TYPE_PNG), std::exception);
            cutOff = ImageResize::Test::MakeJpegWithoutPixels(64, 64);
            cutOff.resize(8);
            EXPECT_THROW(GetImageDimensions(cutOff, IMAGE_TYPE_JPEG), std::exception);
            EXPECT_THROW(GetImageDimensions({}, IMAGE_TYPE_JPEG), std::exception);

            // Sizes the PNG format doesn't allow.
            EXPECT_THROW(
                GetImageDimensions(ImageResize::Test::MakePngWithoutPixels(0, 64), IMAGE_TYPE_PNG),
                std::exception);
            EXPECT_THROW(
                GetImageDimensions(ImageResize::Test::MakePngWithoutPixels(64, 2147483648u), IMAGE_TYPE_PNG),
                std::exception);
        }

        TEST(ImageResizeTest, RequireDecodableImageThrowsWhenThePixelsAreMissing)
        {
            boost::gil::rgb8_image_t img(16, 16);
            MakeRedGreenImage(img);
            EXPECT_NO_THROW(RequireDecodableImage(ImageToArray(img), IMAGE_TYPE_JPEG));
            EXPECT_THROW(
                RequireDecodableImage(ImageResize::Test::MakePngWithoutPixels(16, 16), IMAGE_TYPE_PNG),
                std::exception);
        }

        // ---- PNG transparency ----

        // Left half opaque red, right half FULLY TRANSPARENT. The transparent
        // pixels carry rgb 0,0,0 — exactly how a real exported PNG stores
        // them, and exactly what surfaces as black if the alpha is dropped.
        void MakeHalfTransparentImage(boost::gil::rgba8_image_t& img) {
            auto imgView = boost::gil::view(img);
            boost::gil::rgba8_pixel_t opaqueRed(255, 0, 0, 255);
            boost::gil::rgba8_pixel_t transparent(0, 0, 0, 0);
            int halfWidth = imgView.width() / 2;
            for (int y = 0; y < imgView.height(); ++y) {
                auto iter = imgView.row_begin(y);
                for (int x = 0; x < imgView.width(); ++x) {
                    iter[x] = (x < halfWidth) ? opaqueRed : transparent;
                }
            }
        }

        std::vector<char> PngToArray(const boost::gil::rgba8_image_t& img) {
            std::vector<char> result;
            VectorSink sink(result);
            VectorStream imgStream(sink);
            boost::gil::write_view(
                imgStream, boost::gil::const_view(img), boost::gil::png_tag());
            imgStream.flush();   // see OpaquePngToArray
            return result;
        }

        boost::gil::rgba8_image_t ArrayToPng(const std::vector<char>& vec) {
            boost::gil::rgba8_image_t result;
            ArraySource source(vec.data(), vec.size());
            ArrayStream arrayStream(source);
            boost::gil::read_image(arrayStream, result, boost::gil::png_tag());
            return result;
        }

        // A resized PNG must still be transparent where it was transparent.
        // Reading an RGBA source into an rgb8 image silently drops the alpha
        // and every see-through pixel comes back BLACK — which is how the
        // membership tier icons rendered as black squares (Polish Phase 5.4).
        TEST(ImageResizeTest, ResizePngKeepsItsAlphaChannel)
        {
            boost::gil::rgba8_image_t img(64, 64);
            MakeHalfTransparentImage(img);

            auto resized = ResizeImage(PngToArray(img), 32, 32, IMAGE_TYPE_PNG);
            auto out = ArrayToPng(resized);
            auto view = boost::gil::const_view(out);
            ASSERT_EQ(view.width(), 32);
            ASSERT_EQ(view.height(), 32);

            // Corners, so bilinear blending across the middle seam is not what
            // is being measured.
            const auto opaqueCorner = view(0, 0);
            EXPECT_EQ(static_cast<int>(opaqueCorner[3]), 255)
                << "the opaque half lost its opacity";
            EXPECT_TRUE(FuzzyMatch(opaqueCorner[0], 255));

            const auto transparentCorner = view(view.width() - 1, 0);
            EXPECT_EQ(static_cast<int>(transparentCorner[3]), 0)
                << "the transparent half came back opaque — alpha was dropped, "
                   "which renders as a black background";
        }

        std::vector<char> OpaquePngToArray(const boost::gil::rgb8_image_t& img) {
            std::vector<char> result;
            VectorSink sink(result);
            VectorStream imgStream(sink);
            boost::gil::write_view(
                imgStream, boost::gil::const_view(img), boost::gil::png_tag());
            // Explicit: the stream buffers, and without this the tail of the
            // PNG only reaches `result` when the stream is destroyed — i.e.
            // after it has already been returned and read. That produces a
            // truncated file and `png_check_validity: ... iostream error`.
            imgStream.flush();
            return result;
        }

        // The other half of the contract, and it is NOT a formality: an opaque
        // RGB PNG must keep taking the rgb8 path. Forcing one through rgba8
        // returns garbage — a wrong alpha and shifted colour — so "always use
        // RGBA for PNG" trades the black-background bug for a broken-colour
        // one. This test is what caught that.
        TEST(ImageResizeTest, ResizeOpaquePngStaysOnTheRgbPath)
        {
            boost::gil::rgb8_image_t img(64, 64);
            MakeRedGreenImage(img);

            auto resized = ResizeImage(
                OpaquePngToArray(img), 32, 32, IMAGE_TYPE_PNG);

            // Reads back as RGB, which is the point: an opaque PNG comes out
            // opaque, not silently widened to a 4-channel image.
            boost::gil::rgb8_image_t out;
            ArraySource source(resized.data(), resized.size());
            ArrayStream arrayStream(source);
            boost::gil::read_image(arrayStream, out, boost::gil::png_tag());

            auto view = boost::gil::const_view(out);
            ASSERT_EQ(view.width(), 32);
            ASSERT_EQ(view.height(), 32);
            // Left half still red, right half still green.
            EXPECT_TRUE(EqualPixel(
                view(0, 0), boost::gil::rgb8_pixel_t(255, 0, 0)));
            EXPECT_TRUE(EqualPixel(
                view(view.width() - 1, 0), boost::gil::rgb8_pixel_t(0, 255, 0)));
        }

        // The routing decision itself, stated directly: alpha in the IHDR
        // colour type is what selects the RGBA path, not the file extension.
        TEST(ImageResizeTest, PngColourTypeDecidesWhichPathAResizeTakes)
        {
            boost::gil::rgba8_image_t transparent(16, 16);
            MakeHalfTransparentImage(transparent);
            const auto rgbaBytes = PngToArray(transparent);

            boost::gil::rgb8_image_t opaque(16, 16);
            MakeRedGreenImage(opaque);
            const auto rgbBytes = OpaquePngToArray(opaque);

            // IHDR colour type is byte 25; bit 2 is the alpha flag.
            constexpr size_t kColourTypeOffset = 25;
            EXPECT_EQ(
                static_cast<unsigned char>(rgbaBytes[kColourTypeOffset]) & 4, 4)
                << "fixture is not actually a transparent PNG";
            EXPECT_EQ(
                static_cast<unsigned char>(rgbBytes[kColourTypeOffset]) & 4, 0)
                << "fixture is not actually an opaque PNG";

            // And each survives its own path — the pair of assertions the two
            // tests above make separately, tied to the routing input here.
            EXPECT_EQ(static_cast<int>(boost::gil::const_view(
                ArrayToPng(ResizeImage(rgbaBytes, 8, 8, IMAGE_TYPE_PNG)))(
                    7, 0)[3]), 0);
            EXPECT_NO_THROW(ResizeImage(rgbBytes, 8, 8, IMAGE_TYPE_PNG));
        }

        // ---- Home-screen icons ----

        boost::gil::rgb8_image_t ReadOpaquePng(const std::vector<char>& vec) {
            boost::gil::rgb8_image_t out;
            ArraySource source(vec.data(), vec.size());
            ArrayStream arrayStream(source);
            boost::gil::read_image(arrayStream, out, boost::gil::png_tag());
            return out;
        }

        // A wide logo is scaled to fit and centred, not stretched: the bands
        // above and below it are the background colour.
        TEST(ImageResizeTest, SquareIconKeepsTheProportionsAndLetterboxesOnTheBackground)
        {
            boost::gil::rgb8_image_t wide(200, 100);
            MakeRedGreenImage(wide);

            const auto icon = MakeSquareIcon(
                OpaquePngToArray(wide), IMAGE_TYPE_PNG, 64, RgbColor{ 10, 20, 30 });
            const auto out = ReadOpaquePng(icon);
            const auto view = boost::gil::const_view(out);
            ASSERT_EQ(view.width(), 64);
            ASSERT_EQ(view.height(), 64);

            // 200x100 fits 64 wide and 32 tall, so rows 16..47 hold the logo.
            EXPECT_TRUE(EqualPixel(view(0, 2), boost::gil::rgb8_pixel_t(10, 20, 30)));
            EXPECT_TRUE(EqualPixel(view(63, 61), boost::gil::rgb8_pixel_t(10, 20, 30)));
            EXPECT_TRUE(EqualPixel(view(1, 20), boost::gil::rgb8_pixel_t(255, 0, 0)));
            EXPECT_TRUE(EqualPixel(view(62, 44), boost::gil::rgb8_pixel_t(0, 255, 0)));
        }

        // Where the logo is see-through the icon shows the background, not the
        // black that 0,0,0,0 would turn into.
        TEST(ImageResizeTest, SquareIconPutsTransparencyOnTheBackgroundColour)
        {
            boost::gil::rgba8_image_t img(64, 64);
            MakeHalfTransparentImage(img);

            const auto icon = MakeSquareIcon(
                PngToArray(img), IMAGE_TYPE_PNG, 32, RgbColor{ 255, 255, 255 });
            const auto out = ReadOpaquePng(icon);
            const auto view = boost::gil::const_view(out);
            ASSERT_EQ(view.width(), 32);
            ASSERT_EQ(view.height(), 32);
            EXPECT_TRUE(EqualPixel(view(0, 0), boost::gil::rgb8_pixel_t(255, 0, 0)));
            EXPECT_TRUE(EqualPixel(view(31, 0), boost::gil::rgb8_pixel_t(255, 255, 255)))
                << "the see-through half should be the background colour";
            EXPECT_TRUE(EqualPixel(view(31, 31), boost::gil::rgb8_pixel_t(255, 255, 255)));
        }

        TEST(ImageResizeTest, SquareIconScalesASmallImageUp)
        {
            boost::gil::rgb8_image_t img(16, 16);
            MakeRedGreenImage(img);

            const auto icon = MakeSquareIcon(
                ImageToArray(img), IMAGE_TYPE_JPEG, 48, RgbColor{});
            const auto out = ReadOpaquePng(icon);
            EXPECT_EQ(boost::gil::const_view(out).width(), 48);
            EXPECT_EQ(boost::gil::const_view(out).height(), 48);
        }

        // ---- PNGs that aren't plain RGB or RGBA ----
        //
        // Logos are saved by every tool there is: optimisers write palette PNGs
        // with a tRNS chunk, and a one-colour logo on transparency is often
        // grayscale with alpha. GIL can't write those, so these are made with
        // libpng directly.

        void AppendToVector(png_structp png, png_bytep data, png_size_t length) {
            auto* out = static_cast<std::vector<char>*>(png_get_io_ptr(png));
            out->insert(out->end(), reinterpret_cast<char*>(data),
                        reinterpret_cast<char*>(data) + length);
        }

        template <typename Configure>
        std::vector<char> EncodePng(
            int width, int height, int colourType, int bytesPerPixel,
            const std::vector<png_byte>& pixels, Configure configure) {
            std::vector<char> result;
            png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
            png_infop info = png_create_info_struct(png);
            png_set_write_fn(png, &result, &AppendToVector, nullptr);
            png_set_IHDR(png, info, width, height, 8, colourType, PNG_INTERLACE_NONE,
                         PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
            configure(png, info);
            png_write_info(png, info);
            for (int y = 0; y < height; ++y) {
                png_write_row(png, const_cast<png_bytep>(&pixels[static_cast<size_t>(y) * width * bytesPerPixel]));
            }
            png_write_end(png, nullptr);
            png_destroy_write_struct(&png, &info);
            return result;
        }

        // Left half `left`, right half `right`, one byte (or two, for gray+alpha)
        // per pixel.
        std::vector<png_byte> HalvesOf(
            int width, int height, std::vector<png_byte> left, std::vector<png_byte> right) {
            std::vector<png_byte> pixels;
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const auto& pixel = x < width / 2 ? left : right;
                    pixels.insert(pixels.end(), pixel.begin(), pixel.end());
                }
            }
            return pixels;
        }

        void ExpectRedThenBackground(const std::vector<char>& png) {
            const auto icon = MakeSquareIcon(png, IMAGE_TYPE_PNG, 32, RgbColor{ 255, 255, 255 });
            const auto out = ReadOpaquePng(icon);
            const auto view = boost::gil::const_view(out);
            ASSERT_EQ(view.width(), 32);
            EXPECT_TRUE(EqualPixel(view(0, 0), boost::gil::rgb8_pixel_t(255, 0, 0)));
            EXPECT_TRUE(EqualPixel(view(31, 0), boost::gil::rgb8_pixel_t(255, 255, 255)))
                << "the see-through half should be the background colour, not black";
            EXPECT_TRUE(EqualPixel(view(31, 31), boost::gil::rgb8_pixel_t(255, 255, 255)));
        }

        // A palette PNG whose transparent entry is blue with a tRNS alpha of 0
        // (what pngquant and friends write). Read through an RGB image its
        // alpha multiplies the colour away to black before the background is
        // ever applied.
        TEST(ImageResizeTest, SquareIconPutsAPalettePngsTransparencyOnTheBackgroundColour)
        {
            const auto png = EncodePng(
                16, 16, PNG_COLOR_TYPE_PALETTE, 1, HalvesOf(16, 16, { 0 }, { 1 }),
                [](png_structp png, png_infop info) {
                    png_color palette[2] = { { 255, 0, 0 }, { 0, 0, 255 } };
                    png_set_PLTE(png, info, palette, 2);
                    const png_byte alpha[2] = { 255, 0 };
                    png_set_tRNS(png, info, alpha, 2, nullptr);
                });
            ExpectRedThenBackground(png);
        }

        // A palette PNG with no tRNS is opaque, and stays opaque.
        TEST(ImageResizeTest, SquareIconKeepsAnOpaquePalettePngOpaque)
        {
            const auto png = EncodePng(
                16, 16, PNG_COLOR_TYPE_PALETTE, 1, HalvesOf(16, 16, { 0 }, { 1 }),
                [](png_structp png, png_infop info) {
                    png_color palette[2] = { { 255, 0, 0 }, { 0, 0, 255 } };
                    png_set_PLTE(png, info, palette, 2);
                });
            const auto icon = MakeSquareIcon(png, IMAGE_TYPE_PNG, 32, RgbColor{ 255, 255, 255 });
            const auto out = ReadOpaquePng(icon);
            const auto view = boost::gil::const_view(out);
            EXPECT_TRUE(EqualPixel(view(0, 0), boost::gil::rgb8_pixel_t(255, 0, 0)));
            EXPECT_TRUE(EqualPixel(view(31, 31), boost::gil::rgb8_pixel_t(0, 0, 255)));
        }

        // Grayscale with alpha: GIL doesn't read it unless a macro is defined.
        TEST(ImageResizeTest, SquareIconReadsAGrayscalePngWithAlpha)
        {
            const auto png = EncodePng(
                16, 16, PNG_COLOR_TYPE_GRAY_ALPHA, 2, HalvesOf(16, 16, { 100, 255 }, { 200, 0 }),
                [](png_structp, png_infop) {});
            const auto icon = MakeSquareIcon(png, IMAGE_TYPE_PNG, 32, RgbColor{ 255, 255, 255 });
            const auto out = ReadOpaquePng(icon);
            const auto view = boost::gil::const_view(out);
            EXPECT_TRUE(EqualPixel(view(0, 0), boost::gil::rgb8_pixel_t(100, 100, 100)));
            EXPECT_TRUE(EqualPixel(view(31, 0), boost::gil::rgb8_pixel_t(255, 255, 255)));
        }

        // Grayscale whose tRNS names the one transparent gray.
        TEST(ImageResizeTest, SquareIconReadsAGrayscalePngWithATransparentColour)
        {
            const auto png = EncodePng(
                16, 16, PNG_COLOR_TYPE_GRAY, 1, HalvesOf(16, 16, { 100 }, { 200 }),
                [](png_structp png, png_infop info) {
                    png_color_16 transparent;
                    std::memset(&transparent, 0, sizeof(transparent));
                    transparent.gray = 200;
                    png_set_tRNS(png, info, nullptr, 0, &transparent);
                });
            const auto icon = MakeSquareIcon(png, IMAGE_TYPE_PNG, 32, RgbColor{ 255, 255, 255 });
            const auto out = ReadOpaquePng(icon);
            const auto view = boost::gil::const_view(out);
            EXPECT_TRUE(EqualPixel(view(0, 0), boost::gil::rgb8_pixel_t(100, 100, 100)));
            EXPECT_TRUE(EqualPixel(view(31, 0), boost::gil::rgb8_pixel_t(255, 255, 255)));
        }

        TEST(ImageResizeTest, SquareIconThrowsForABrokenPng)
        {
            const std::vector<char> notAPng = { 'n', 'o', 'p', 'e' };
            EXPECT_THROW(
                MakeSquareIcon(notAPng, IMAGE_TYPE_PNG, 32, RgbColor{}), std::runtime_error);
        }

        TEST(ImageResizeTest, SquareIconRefusesASizeUnderOnePixel)
        {
            boost::gil::rgb8_image_t img(8, 8);
            MakeRedGreenImage(img);
            EXPECT_THROW(
                MakeSquareIcon(ImageToArray(img), IMAGE_TYPE_JPEG, 0, RgbColor{}),
                std::invalid_argument);
        }

        // ---- TIFF: removed in Phase 11 ----
        //
        // TIFF support is gone, and with it libtiff from all three dependency
        // graphs -- it was one of the two original VS2026 blockers (its 4.6.0
        // recipe tool_requires cmake/[>=3.18 <4], and CMake 3.x cannot emit the
        // "Visual Studio 18 2026" generator).
        //
        // Two tests lived here and both are deliberately deleted, not ported:
        //
        //   GetImageDimensionsTiff -- exercised the read path.
        //
        //   ResizeTiffThrowsBecauseTheOutputSinkCannotSeek -- a CHARACTERIZATION
        //   test written in Phase 3.2 to pin a real pre-existing defect: ResizeImage
        //   writes through VectorSink (back_insert_device, append-only), while a
        //   TIFF writer must seek back to patch the IFD offset, so resizing a TIFF
        //   threw "no random access: iostream error" for EVERY input, on every
        //   platform, always. It was written to FAIL the day that defect was fixed.
        //   Deleting the feature is the other way it could legitimately go, and
        //   this is that -- the defect is resolved by removal rather than repair.
        //
        // Worth keeping in mind if TIFF is ever reinstated: resizing it never
        // worked, so "restore TIFF" means writing the seekable-sink fix too, not
        // just putting the enum value back.

    } // namespace {
}  // namespace ImageResize
