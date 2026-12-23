#include "image_helper.h"

#include <algorithm>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "business_logic/images/image_upload_limit.h"
#include "db_schema/photos.h"
#include "sql_util/database_access/bytea.h"
#include "util/secrets/secret_keys.h"
#include "util/bounding_rect.h"
#include "util/image_resize.h"
#include "util/types.h"

namespace Images {

namespace {

// The bytea hex codec moved to sql_util/database_access/bytea.h when the font
// inventory became the second store of binary data (Tenant Theming Phase 4B).
// These thin aliases keep the call sites below reading the same.
std::string ByteaHexEncode(const std::vector<char>& bytes) {
    return SqlUtil::ByteaHexEncode(bytes);
}

std::vector<char> ByteaHexDecode(const std::string& hex) {
    return SqlUtil::ByteaHexDecodeToVector(hex);
}

constexpr std::string_view kTooManyPixelsMessage =
    "This image is too large: {width} by {height} pixels. "
    "Please upload a smaller copy of it.";

}  // namespace

ImageHelper::ImageHelper(DatabaseHelper databaseHelper)
    : databaseHelper_(databaseHelper)
    , secretsHelper_(nullptr)
    , photoInstances_(databaseHelper)
    , sourcePhotos_(databaseHelper)
    , scaledPhotos_(databaseHelper)
    , photoSupportTables_(databaseHelper)
    , tableItemPhotos_(databaseHelper) {
}

ImageHelper::ImageHelper(
    DatabaseHelper databaseHelper,
    Secrets::SecretsHelperPtr secretsHelper)
    : databaseHelper_(databaseHelper)
    , secretsHelper_(secretsHelper)
    , photoInstances_(databaseHelper)
    , sourcePhotos_(databaseHelper)
    , scaledPhotos_(databaseHelper)
    , photoSupportTables_(databaseHelper)
    , tableItemPhotos_(databaseHelper) {
}

int ImageHelper::ImageTypeFromString(std::string_view type) {
    if (type == "jpeg" || type == "jpg") {
        return ImageResize::IMAGE_TYPE_JPEG;
    } else if (type == "png") {
        return ImageResize::IMAGE_TYPE_PNG;
    } else if (type == "bmp") {
        return ImageResize::IMAGE_TYPE_BMP;
    }
    // Phase 11: "tiff" removed. It now falls through to -1 and is rejected as an
    // unsupported type, the same as any other unknown string. TIFF resizing never
    // actually worked (the output sink cannot seek, so it threw for every input),
    // so nothing that previously succeeded stops working.
    // NOTE: "svg" is deliberately absent — there is no raster enum for it and
    // it must never reach ImageResize. See IsVectorType.
    return -1;
}

std::string ImageMimeType(std::string_view storedType) {
    if (ImageHelper::IsVectorType(storedType)) return "image/svg+xml";
    return "image/" + std::string(storedType);
}

bool ImageHelper::IsVectorType(std::string_view type) {
    std::string_view subtype = type;
    const auto slash = subtype.rfind('/');
    if (slash != std::string_view::npos) {
        subtype = subtype.substr(slash + 1);
    }
    return subtype == "svg" || subtype == "svg+xml";
}

bool ImageHelper::IsSvgDocument(std::string_view bytes) {
    std::string_view rest = bytes;
    constexpr std::string_view kUtf8ByteOrderMark = "\xEF\xBB\xBF";
    if (rest.substr(0, kUtf8ByteOrderMark.size()) == kUtf8ByteOrderMark) {
        rest.remove_prefix(kUtf8ByteOrderMark.size());
    }

    auto isXmlWhitespace = [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    // Each skipper consumes one leading construct and reports whether it did.
    // An unterminated one is left in place, so the root check below fails.
    auto skipDelimited = [&rest](std::string_view open, std::string_view close) {
        if (rest.substr(0, open.size()) != open) return false;
        const auto end = rest.find(close, open.size());
        if (end == std::string_view::npos) return false;
        rest.remove_prefix(end + close.size());
        return true;
    };
    // A DOCTYPE's internal subset ([...]) holds declarations that end in '>'
    // themselves, so its end is the first '>' AFTER the subset closes.
    auto skipDoctype = [&rest]() {
        constexpr std::string_view kOpen = "<!DOCTYPE";
        if (rest.substr(0, kOpen.size()) != kOpen) return false;
        auto end = rest.find('>', kOpen.size());
        const auto subset = rest.find('[', kOpen.size());
        if (subset != std::string_view::npos && subset < end) {
            const auto subsetEnd = rest.find(']', subset);
            if (subsetEnd == std::string_view::npos) return false;
            end = rest.find('>', subsetEnd);
        }
        if (end == std::string_view::npos) return false;
        rest.remove_prefix(end + 1);
        return true;
    };

    while (true) {
        while (!rest.empty() && isXmlWhitespace(rest.front())) {
            rest.remove_prefix(1);
        }
        if (skipDelimited("<?", "?>") || skipDelimited("<!--", "-->") ||
            skipDoctype()) {
            continue;
        }
        break;
    }

    constexpr std::string_view kRoot = "<svg";
    if (rest.size() <= kRoot.size() || rest.substr(0, kRoot.size()) != kRoot) {
        return false;
    }
    // "<svg" must be the whole element name, not the start of "<svgfoo".
    const char next = rest[kRoot.size()];
    return isXmlWhitespace(next) || next == '>' || next == '/';
}

std::optional<PhotoData> ImageHelper::EnforceMaxDimensions(
    const std::vector<char>& imageBytes,
    std::string_view imageType,
    int maxWidth,
    int maxHeight,
    int64_t maxPixels,
    std::string& errorMessage) {
    const auto imageTypeEnum =
        static_cast<ImageResize::ImageType>(ImageTypeFromString(imageType));
    const auto dims = ImageResize::GetImageDimensions(imageBytes, imageTypeEnum);

    // Before anything below decodes the file. The upload's size in bytes is no
    // guide: 110 KB of PNG can declare 30000 x 30000 blank pixels, 2.7 GB once
    // decoded. A JPEG with a side the decoder doesn't take is too large however
    // few pixels it has.
    const bool overJpegSide = imageTypeEnum == ImageResize::IMAGE_TYPE_JPEG
        && std::max(dims.width, dims.height) > ImageResize::kMaxJpegSide;
    // The limit allows for a pixel's own bytes; whatever else the decoder has to
    // hold counts as the pixels it would have been.
    const int64_t pixels = static_cast<int64_t>(dims.width) * dims.height
        + dims.extraDecodeBytes / kImagePixelLimitBytesPerPixel;
    if (overJpegSide || pixels > maxPixels) {
        errorMessage = FormatString(kTooManyPixelsMessage, {
            {"width", std::to_string(dims.width)},
            {"height", std::to_string(dims.height)}});
        return std::nullopt;
    }

    PhotoData result;
    result.type = std::string(imageType);

    if (dims.width <= maxWidth && dims.height <= maxHeight) {
        // The header was fine, but the pixels after it may be cut off or
        // damaged, and those bytes are about to be stored as they came.
        ImageResize::RequireDecodableImage(imageBytes, imageTypeEnum);
        result.bytes = imageBytes;
        result.width = dims.width;
        result.height = dims.height;
        return result;
    }

    BoundingRect::Rect inputRect{dims.width, dims.height};
    BoundingRect::Rect boundingRect{maxWidth, maxHeight};
    BoundingRect::Rect clipped = BoundingRect::GetClippedRect(
        inputRect, boundingRect);

    result.bytes = ImageResize::ResizeImage(
        imageBytes, clipped.width, clipped.height, imageTypeEnum);
    result.width = clipped.width;
    result.height = clipped.height;
    return result;
}

void ImageHelper::CascadeDeleteSourcePhoto(
    Transaction& transaction, int64_t sourcePhotoId) {
    // DeleteScaledPhotosBySourcePhotoId deletes scaled photos and their instances
    scaledPhotos_.DeleteScaledPhotosBySourcePhotoId(transaction, sourcePhotoId);
    // DeleteSourcePhoto deletes the source photo and its photo instance
    sourcePhotos_.DeleteSourcePhoto(transaction, sourcePhotoId);
}

UploadResult ImageHelper::UploadAndAssociatePhoto(
    Transaction& transaction,
    std::string_view tableName,
    int64_t tableItemId,
    const std::vector<char>& imageBytes,
    std::string_view imageType) {
    UploadResult result;

    // Validate table is supported for photos
    if (!photoSupportTables_.IsPhotoSupportedForTable(transaction, tableName)) {
        result.errorMessage = "Photos are not supported for table '"
            + std::string(tableName) + "'";
        return result;
    }

    // Validate image type. A vector is legal but has no raster enum, so it is
    // admitted here rather than by ImageTypeFromString (Polish Phase 11.1).
    const bool isVector = IsVectorType(imageType);
    int imageTypeEnum = isVector ? -1 : ImageTypeFromString(imageType);
    if (!isVector && imageTypeEnum < 0) {
        result.errorMessage = "Unsupported image type '"
            + std::string(imageType) + "'";
        return result;
    }
    // A vector has no magic bytes to vouch for its label, so the bytes are
    // checked here (Finishing website 14.1). Otherwise a PNG labelled "svg"
    // would be stored as a vector and served as image/svg+xml.
    if (isVector &&
        !IsSvgDocument(std::string_view(imageBytes.data(), imageBytes.size()))) {
        result.errorMessage = "The file is not an SVG document";
        return result;
    }

    // Enforce max dimensions
    int maxWidth = 4096;
    int maxHeight = 4096;
    if (secretsHelper_) {
        std::string maxWidthStr = secretsHelper_->LookupSecret(
            transaction, Secrets::kImageMaxSourceWidth);
        std::string maxHeightStr = secretsHelper_->LookupSecret(
            transaction, Secrets::kImageMaxSourceHeight);
        if (!maxWidthStr.empty()) {
            maxWidth = std::stoi(maxWidthStr);
        }
        if (!maxHeightStr.empty()) {
            maxHeight = std::stoi(maxHeightStr);
        }
    }

    // A vector is stored exactly as uploaded. The max-DIMENSION cap is
    // meaningless for it (it has no pixels to exceed), and enforcing it would
    // mean decoding the file. The max-BYTES cap still applies and is enforced
    // at the upload endpoints, which is the bound that matters here.
    //
    // Width/height are recorded as 0: an honest "no intrinsic raster size"
    // rather than a number invented by parsing the file. Consumers that show
    // dimensions must read 0 as "vector" (see GetPhotoDimensions callers).
    PhotoData photo;
    if (isVector) {
        photo.bytes = imageBytes;
        photo.type = std::string(imageType);
        photo.width = 0;
        photo.height = 0;
    } else {
        std::optional<PhotoData> accepted = EnforceMaxDimensions(
            imageBytes, imageType, maxWidth, maxHeight,
            LoadImagePixelLimit(transaction, secretsHelper_), result.errorMessage);
        if (!accepted) {
            return result;
        }
        photo = std::move(*accepted);
    }

    // If item already has a photo, delete the old one
    if (tableItemPhotos_.HasPhoto(transaction, tableName, tableItemId)) {
        DeletePhotoForItem(transaction, tableName, tableItemId);
    }

    // Create photo instance with the image bytes (hex-encoded for bytea)
    std::string photoString = ByteaHexEncode(photo.bytes);
    int64_t photoInstanceId = photoInstances_.AddPhotoInstance(
        transaction, photoString, imageType, photo.width, photo.height);

    // Create source photo
    int64_t sourcePhotoId = sourcePhotos_.AddSourcePhoto(
        transaction, photoInstanceId);

    // Associate with table item
    tableItemPhotos_.AddTableItemPhoto(
        transaction, tableName, tableItemId, sourcePhotoId);

    // Build result
    result.success = true;
    KeyValueTable sourceRow = sourcePhotos_.GetSourcePhotoWithInstance(
        transaction, sourcePhotoId);
    result.sourcePhoto.id = sourcePhotoId;
    result.sourcePhoto.photoInstanceId = photoInstanceId;
    result.sourcePhoto.type = std::string(imageType);
    result.sourcePhoto.width = photo.width;
    result.sourcePhoto.height = photo.height;
    if (sourceRow.count("created_at_us")) {
        result.sourcePhoto.createdAtUs = std::stoll(
            sourceRow.at("created_at_us"));
    }
    if (sourceRow.count("last_updated_at_us")) {
        result.sourcePhoto.lastUpdatedAtUs = std::stoll(
            sourceRow.at("last_updated_at_us"));
    }

    return result;
}

bool ImageHelper::DeletePhotoForItem(
    Transaction& transaction,
    std::string_view tableName,
    int64_t tableItemId) {
    KeyValueTable tipRow = tableItemPhotos_.GetTableItemPhoto(
        transaction, tableName, tableItemId);
    if (tipRow.empty()) {
        return false;
    }

    int64_t sourcePhotoId = std::stoll(tipRow.at("source_photo_id"));
    tableItemPhotos_.DeleteTableItemPhoto(transaction, tableName, tableItemId);
    CascadeDeleteSourcePhoto(transaction, sourcePhotoId);
    return true;
}

std::optional<SourcePhotoInfo> ImageHelper::GetSourcePhotoForItem(
    Transaction& transaction,
    std::string_view tableName,
    int64_t tableItemId) {
    KeyValueTable tipRow = tableItemPhotos_.GetTableItemPhoto(
        transaction, tableName, tableItemId);
    if (tipRow.empty()) {
        return std::nullopt;
    }

    int64_t sourcePhotoId = std::stoll(tipRow.at("source_photo_id"));
    KeyValueTable sourceRow = sourcePhotos_.GetSourcePhotoWithInstance(
        transaction, sourcePhotoId);
    if (sourceRow.empty()) {
        return std::nullopt;
    }

    SourcePhotoInfo info;
    info.id = sourcePhotoId;
    info.photoInstanceId = std::stoll(
        sourceRow.at(std::string(DbSchema::kSourcePhotoPhotoInstanceId)));
    info.type = sourceRow.at("type");
    info.width = std::stoi(sourceRow.at("width"));
    info.height = std::stoi(sourceRow.at("height"));
    if (sourceRow.count("created_at_us")) {
        info.createdAtUs = std::stoll(sourceRow.at("created_at_us"));
    }
    if (sourceRow.count("last_updated_at_us")) {
        info.lastUpdatedAtUs = std::stoll(sourceRow.at("last_updated_at_us"));
    }
    return info;
}

std::optional<PhotoData> ImageHelper::GetSourcePhotoData(
    Transaction& transaction,
    std::string_view tableName,
    int64_t tableItemId) {
    auto sourceInfo = GetSourcePhotoForItem(transaction, tableName, tableItemId);
    if (!sourceInfo.has_value()) {
        return std::nullopt;
    }

    KeyValueTable instanceRow = photoInstances_.GetPhotoInstance(
        transaction, sourceInfo->photoInstanceId);
    if (instanceRow.empty()) {
        return std::nullopt;
    }

    PhotoData data;
    data.bytes = ByteaHexDecode(instanceRow.at("photo"));
    data.type = instanceRow.at("type");
    data.width = std::stoi(instanceRow.at("width"));
    data.height = std::stoi(instanceRow.at("height"));
    // Carried so GET /api/get_photo can answer a conditional request.
    data.lastUpdatedAtUs = sourceInfo->lastUpdatedAtUs;
    return data;
}

ScaledPhotoResult ImageHelper::GetOrCreateScaledPhoto(
    Transaction& transaction,
    int64_t sourcePhotoId,
    int width,
    int height) {
    ScaledPhotoResult result;

    // Check cache first
    KeyValueTable cachedRow = scaledPhotos_.GetScaledPhotoBySourceAndDimensions(
        transaction, sourcePhotoId, width, height);
    if (!cachedRow.empty()) {
        int64_t scaledPhotoId = std::stoll(
            cachedRow.at(std::string(DbSchema::kScaledPhotoId)));
        int64_t photoInstanceId = std::stoll(
            cachedRow.at(std::string(DbSchema::kScaledPhotoPhotoInstanceId)));

        // Update last used timestamp
        scaledPhotos_.UpdateLastUsedAtUs(transaction, scaledPhotoId);

        // Fetch the photo bytes
        KeyValueTable instanceRow = photoInstances_.GetPhotoInstance(
            transaction, photoInstanceId);
        if (!instanceRow.empty()) {
            result.success = true;
            result.photo.bytes = ByteaHexDecode(instanceRow.at("photo"));
            result.photo.type = instanceRow.at("type");
            result.photo.width = std::stoi(instanceRow.at("width"));
            result.photo.height = std::stoi(instanceRow.at("height"));
            return result;
        }
    }

    // Cache miss - fetch source photo and resize
    KeyValueTable sourceRow = sourcePhotos_.GetSourcePhotoWithInstance(
        transaction, sourcePhotoId);
    if (sourceRow.empty()) {
        result.errorMessage = "Source photo not found";
        return result;
    }

    int64_t sourceInstanceId = std::stoll(
        sourceRow.at(std::string(DbSchema::kSourcePhotoPhotoInstanceId)));
    KeyValueTable sourceInstanceRow = photoInstances_.GetPhotoInstance(
        transaction, sourceInstanceId);
    if (sourceInstanceRow.empty()) {
        result.errorMessage = "Source photo instance not found";
        return result;
    }

    std::string sourceType = sourceInstanceRow.at("type");

    // Polish Phase 11.2 — a VECTOR has no scaled derivatives.
    //
    // Short-circuit BEFORE ImageTypeFromString, and before anything touches
    // ImageResize: an SVG scales inherently, so the requested box is simply
    // ignored and the source bytes are served. No `scaled_photos` row is
    // written — there is no derivative to cache, and caching one per requested
    // box would fill the table with identical copies of the same file.
    //
    // This is what keeps every caller working unchanged:
    // /api/get_scaled_photo/<table>/<id>/<w>/<h> stays the one URL every
    // component builds, and the server decides whether the numbers mean
    // anything. No consumer needs to know it is holding a vector.
    if (IsVectorType(sourceType)) {
        result.success = true;
        result.photo.bytes = ByteaHexDecode(sourceInstanceRow.at("photo"));
        result.photo.type = sourceType;
        result.photo.width = 0;
        result.photo.height = 0;
        return result;
    }

    int imageTypeEnum = ImageTypeFromString(sourceType);
    if (imageTypeEnum < 0) {
        result.errorMessage = "Unsupported source image type";
        return result;
    }

    // Decode bytea hex and resize the image, preserving aspect ratio
    std::vector<char> sourceBytes = ByteaHexDecode(sourceInstanceRow.at("photo"));
    int sourceWidth = std::stoi(sourceInstanceRow.at("width"));
    int sourceHeight = std::stoi(sourceInstanceRow.at("height"));

    BoundingRect::Rect sourceRect{sourceWidth, sourceHeight};
    BoundingRect::Rect boundingRect{width, height};
    BoundingRect::Rect fitted = BoundingRect::GetClippedRect(
        sourceRect, boundingRect);

    std::vector<char> scaledBytes = ImageResize::ResizeImage(
        sourceBytes, fitted.width, fitted.height,
        static_cast<ImageResize::ImageType>(imageTypeEnum));

    // Store the scaled photo instance (hex-encoded for bytea)
    std::string scaledPhotoStr = ByteaHexEncode(scaledBytes);
    int64_t scaledInstanceId = photoInstances_.AddPhotoInstance(
        transaction, scaledPhotoStr, sourceType, fitted.width, fitted.height);

    // Create scaled photo record
    scaledPhotos_.AddScaledPhoto(
        transaction, sourcePhotoId, scaledInstanceId, width, height);

    result.success = true;
    result.photo.bytes = scaledBytes;
    result.photo.type = sourceType;
    result.photo.width = fitted.width;
    result.photo.height = fitted.height;
    return result;
}

ScaledPhotoResult ImageHelper::GetScaledPhotoForItem(
    Transaction& transaction,
    std::string_view tableName,
    int64_t tableItemId,
    int width,
    int height) {
    auto sourceInfo = GetSourcePhotoForItem(transaction, tableName, tableItemId);
    if (!sourceInfo.has_value()) {
        ScaledPhotoResult result;
        result.errorMessage = "No photo found for item";
        return result;
    }
    auto result = GetOrCreateScaledPhoto(transaction, sourceInfo->id, width, height);
    result.sourceLastUpdatedAtUs = sourceInfo->lastUpdatedAtUs;
    return result;
}

bool ImageHelper::HasPhoto(
    Transaction& transaction,
    std::string_view tableName,
    int64_t tableItemId) {
    return tableItemPhotos_.HasPhoto(transaction, tableName, tableItemId);
}

void ImageHelper::ClampToMaxScaledSize(Transaction& transaction, int& width, int& height) {
    if (!secretsHelper_) {
        return;
    }
    std::string maxWidthText = secretsHelper_->LookupSecret(
        transaction, Secrets::kImageMaxPublicScaledWidth);
    std::string maxHeightText = secretsHelper_->LookupSecret(
        transaction, Secrets::kImageMaxPublicScaledHeight);
    const int maxWidth = maxWidthText.empty() ? 800 : std::stoi(maxWidthText);
    const int maxHeight = maxHeightText.empty() ? 800 : std::stoi(maxHeightText);
    if (width > maxWidth || height > maxHeight) {
        BoundingRect::Rect inputRect{width, height};
        BoundingRect::Rect boundingRect{maxWidth, maxHeight};
        BoundingRect::Rect clipped = BoundingRect::GetClippedRect(inputRect, boundingRect);
        width = clipped.width;
        height = clipped.height;
    }
}

ImageHelper::PhotoDimensions ImageHelper::GetPhotoDimensions(
    Transaction& transaction,
    std::string_view tableName,
    int64_t tableItemId) {
    PhotoDimensions dimensions;
    KeyValueTable row = tableItemPhotos_.GetPhotoDimensions(
        transaction, tableName, tableItemId);
    if (row.empty()) {
        return dimensions;
    }
    auto width = row.find("width");
    auto height = row.find("height");
    auto type = row.find("type");
    if (width == row.end() || height == row.end()) {
        return dimensions;
    }
    dimensions.found = true;
    dimensions.width = std::atoi(width->second.c_str());
    dimensions.height = std::atoi(height->second.c_str());
    dimensions.type = type == row.end() ? std::string() : type->second;
    return dimensions;
}

int64_t ImageHelper::DeleteScaledPhotosOlderThan(
    Transaction& transaction,
    int64_t maxAgeUs) {
    // Get current time from the database
    std::string nowStr = transaction.RunSqlStatementReturningOneValue(
        "SELECT now_us()");
    int64_t nowUs = std::stoll(nowStr);
    int64_t cutoffUs = nowUs - maxAgeUs;

    KeyValueTableArray oldPhotos = scaledPhotos_.GetScaledPhotosOlderThan(
        transaction, cutoffUs);

    int64_t deletedCount = 0;
    for (const auto& row : oldPhotos) {
        int64_t scaledPhotoId = std::stoll(
            row.at(std::string(DbSchema::kScaledPhotoId)));
        // DeleteScaledPhoto also deletes the associated photo instance
        scaledPhotos_.DeleteScaledPhoto(transaction, scaledPhotoId);
        ++deletedCount;
    }
    return deletedCount;
}

StorageStats ImageHelper::GetScaledPhotoStorageStats(
    Transaction& transaction) {
    StorageStats stats;
    KeyValueTable row = transaction.RunSqlStatementReturningOneRow(
        "SELECT COUNT(*) AS total_count, "
        "COALESCE(SUM(octet_length(pi.photo)), 0) AS total_bytes "
        "FROM scaled_photos sp "
        "JOIN photo_instances pi ON sp.photo_instance_id = pi.photo_instance_id");
    if (!row.empty()) {
        stats.totalScaledPhotos = std::stoll(row.at("total_count"));
        stats.totalStorageBytes = std::stoll(row.at("total_bytes"));
    }
    return stats;
}

int64_t ImageHelper::DeleteOldestScaledPhotosUntilSize(
    Transaction& transaction,
    int64_t targetBytes) {
    int64_t deletedCount = 0;

    while (true) {
        int64_t currentBytes = scaledPhotos_.GetTotalScaledPhotoStorageBytes(
            transaction);
        if (currentBytes <= targetBytes) {
            break;
        }

        KeyValueTableArray oldest = scaledPhotos_.GetScaledPhotosOrderedByLastUsed(
            transaction, 1);
        if (oldest.empty()) {
            break;
        }

        int64_t scaledPhotoId = std::stoll(
            oldest[0].at(std::string(DbSchema::kScaledPhotoId)));
        // DeleteScaledPhoto also deletes the associated photo instance
        scaledPhotos_.DeleteScaledPhoto(transaction, scaledPhotoId);
        ++deletedCount;
    }
    return deletedCount;
}

}  // namespace Images
