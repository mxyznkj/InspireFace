#include <cmath>
#include "settings/test_settings.h"
#include "inspireface/c_api/inspireface.h"
#include "unit/test_helper/test_help.h"

struct TilingFaceGeometry {
    HFaceRect rect;
    HPoint2f points[5];
};

static TilingFaceGeometry GetTilingFaceGeometry(HFSession session, const inspirecv::Image& image) {
    HFImageStream stream;
    REQUIRE(CVImageToImageStream(image, stream) == HSUCCEED);
    HFMultipleFaceData faces = {0};
    REQUIRE(HFExecuteFaceTrack(session, stream, &faces) == HSUCCEED);
    REQUIRE(faces.detectedNum == 1);
    TilingFaceGeometry geometry{};
    geometry.rect = faces.rects[0];
    REQUIRE(HFGetFaceFiveKeyPointsFromFaceToken(faces.tokens[0], geometry.points, 5) == HSUCCEED);
    REQUIRE(HFReleaseImageStream(stream) == HSUCCEED);
    return geometry;
}

TEST_CASE("test_FaceDetectTileConfig", "[detection_tiling]") {
    HFFaceDetectTileConfig config;
    REQUIRE(HFInitFaceDetectTileConfig(&config) == HSUCCEED);
    CHECK(config.struct_size == sizeof(HFFaceDetectTileConfig));
    CHECK(config.version == HF_FACE_DETECT_TILE_CONFIG_VERSION_1);
    CHECK(config.mode == HF_FACE_DETECT_TILE_DISABLED);
    CHECK(config.max_detect_width == 1280);
    CHECK(config.max_detect_height == 1200);
    CHECK(config.tile_overlap_x_pct == 40);
    CHECK(config.tile_overlap_y_pct == 25);
    CHECK(config.detect_workers == 1);

    HFSessionCustomParameter parameter = {0};
    HFSession session = nullptr;
    config.mode = HF_FACE_DETECT_TILE_FIXED_GRID;
    config.detect_workers = 2;
    CHECK(HFCreateInspireFaceSessionEx(parameter, HF_DETECT_MODE_ALWAYS_DETECT, 3, 320, -1, &config, &session) == HERR_INVALID_PARAM);
    CHECK(session == nullptr);

    REQUIRE(HFInitFaceDetectTileConfig(&config) == HSUCCEED);
    config.mode = HF_FACE_DETECT_TILE_FIXED_GRID;
    config.version++;
    CHECK(HFCreateInspireFaceSessionEx(parameter, HF_DETECT_MODE_ALWAYS_DETECT, 3, 320, -1, &config, &session) == HERR_INVALID_PARAM);
    CHECK(session == nullptr);

    REQUIRE(HFInitFaceDetectTileConfig(&config) == HSUCCEED);
    config.mode = HF_FACE_DETECT_TILE_FIXED_GRID;
    config.enable_frame_diff = HF_STATUS_ENABLE;
    config.enable_adaptive_scale = HF_STATUS_ENABLE;
    CHECK(HFCreateInspireFaceSessionEx(parameter, HF_DETECT_MODE_ALWAYS_DETECT, 3, 320, -1, &config, &session) == HERR_INVALID_PARAM);
    CHECK(session == nullptr);
}

TEST_CASE("test_FaceDetectTileTokenAndRotation", "[detection_tiling]") {
    auto image = inspirecv::Image::Create(GET_DATA("data/bulk/kun.jpg"));
    REQUIRE_FALSE(image.Empty());

    HFFaceDetectTileConfig config;
    REQUIRE(HFInitFaceDetectTileConfig(&config) == HSUCCEED);
    config.mode = HF_FACE_DETECT_TILE_FIXED_GRID;
    config.tile_width = image.Width() * 2 / 3;
    config.tile_height = image.Height();
    config.enable_coarse_lane = HF_STATUS_DISABLE;

    HFSessionCustomParameter parameter = {0};
    parameter.enable_recognition = HF_STATUS_ENABLE;
    HFSession session = nullptr;
    REQUIRE(HFCreateInspireFaceSessionEx(parameter, HF_DETECT_MODE_ALWAYS_DETECT, 3, 320, -1, &config, &session) == HSUCCEED);
    REQUIRE(session != nullptr);
    CHECK(HFSessionSetTrackPreviewSize(session, 320) == HERR_INVALID_PARAM);

    float similarity = 0.0f;
    REQUIRE(CompareTwoFaces(session, image, image, similarity));
    CHECK(similarity > 0.99f);
    REQUIRE(HFReleaseInspireFaceSession(session) == HSUCCEED);

    auto rotated = inspirecv::Image::Create(GET_DATA("data/bulk/r90.jpg"));
    REQUIRE_FALSE(rotated.Empty());
    REQUIRE(HFInitFaceDetectTileConfig(&config) == HSUCCEED);
    config.mode = HF_FACE_DETECT_TILE_FIXED_GRID;
    config.tile_width = rotated.Height() * 2 / 3;
    config.tile_height = rotated.Width();
    config.enable_coarse_lane = HF_STATUS_DISABLE;
    parameter.enable_recognition = HF_STATUS_DISABLE;
    REQUIRE(HFCreateInspireFaceSessionEx(parameter, HF_DETECT_MODE_ALWAYS_DETECT, 3, 320, -1, &config, &session) == HSUCCEED);

    HFImageStream stream;
    REQUIRE(CVImageToImageStream(rotated, stream, HF_STREAM_BGR, HF_CAMERA_ROTATION_90) == HSUCCEED);
    HFMultipleFaceData faces = {0};
    REQUIRE(HFExecuteFaceTrack(session, stream, &faces) == HSUCCEED);
    CHECK(faces.detectedNum == 1);
    REQUIRE(HFReleaseImageStream(stream) == HSUCCEED);
    REQUIRE(HFReleaseInspireFaceSession(session) == HSUCCEED);
}

TEST_CASE("test_FaceDetectTileSingleTracker", "[detection_tiling]") {
    auto image = inspirecv::Image::Create(GET_DATA("data/bulk/kun.jpg"));
    REQUIRE_FALSE(image.Empty());
    HFFaceDetectTileConfig config;
    REQUIRE(HFInitFaceDetectTileConfig(&config) == HSUCCEED);
    config.mode = HF_FACE_DETECT_TILE_FIXED_GRID;
    config.tile_width = image.Width() * 2 / 3;
    config.tile_height = image.Height();
    config.enable_coarse_lane = HF_STATUS_DISABLE;

    HFSessionCustomParameter parameter = {0};
    HFSession session = nullptr;
    REQUIRE(HFCreateInspireFaceSessionEx(parameter, HF_DETECT_MODE_TRACK_BY_DETECTION, 3, 320, 30, &config, &session) == HSUCCEED);
    HFImageStream stream;
    REQUIRE(CVImageToImageStream(image, stream) == HSUCCEED);

    HInt32 track_id = -1;
    for (int frame = 0; frame < 5; ++frame) {
        HFMultipleFaceData faces = {0};
        REQUIRE(HFExecuteFaceTrack(session, stream, &faces) == HSUCCEED);
        REQUIRE(faces.detectedNum == 1);
        if (frame == 0) {
            track_id = faces.trackIds[0];
        } else {
            CHECK(faces.trackIds[0] == track_id);
        }
    }
    REQUIRE(HFReleaseImageStream(stream) == HSUCCEED);
    REQUIRE(HFReleaseInspireFaceSession(session) == HSUCCEED);
}

TEST_CASE("test_FaceDetectDynamicMosaicToken", "[detection_tiling]") {
    auto image = inspirecv::Image::Create(GET_DATA("data/bulk/kun.jpg"));
    REQUIRE_FALSE(image.Empty());
    HFSessionCustomParameter baseline_parameter = {0};
    baseline_parameter.enable_recognition = HF_STATUS_ENABLE;
    HFSession baseline_session = nullptr;
    REQUIRE(HFCreateInspireFaceSession(baseline_parameter, HF_DETECT_MODE_ALWAYS_DETECT, 3, 320, -1, &baseline_session) == HSUCCEED);
    float baseline_similarity = 0.0f;
    REQUIRE(CompareTwoFaces(baseline_session, image, image, baseline_similarity));
    const auto baseline_geometry = GetTilingFaceGeometry(baseline_session, image);
    REQUIRE(HFReleaseInspireFaceSession(baseline_session) == HSUCCEED);
    TEST_PRINT("Dynamic tiling baseline similarity: {}", baseline_similarity);
    for (auto mode : {HF_FACE_DETECT_TILE_DYNAMIC_ROI, HF_FACE_DETECT_TILE_DYNAMIC_MOSAIC}) {
        HFFaceDetectTileConfig config;
        REQUIRE(HFInitFaceDetectTileConfig(&config) == HSUCCEED);
        config.mode = mode;
        config.tile_width = image.Width() * 2 / 3;
        config.tile_height = image.Height();
        config.enable_coarse_lane = HF_STATUS_DISABLE;
        config.enable_frame_diff = HF_STATUS_ENABLE;
        config.enable_adaptive_scale = HF_STATUS_ENABLE;

        HFSessionCustomParameter parameter = {0};
        parameter.enable_recognition = HF_STATUS_ENABLE;
        HFSession session = nullptr;
        REQUIRE(HFCreateInspireFaceSessionEx(parameter, HF_DETECT_MODE_ALWAYS_DETECT, 3, 320, -1, &config, &session) == HSUCCEED);
        float similarity = 0.0f;
        REQUIRE(CompareTwoFaces(session, image, image, similarity));
        const auto geometry = GetTilingFaceGeometry(session, image);
        CHECK(CalculateOverlap(geometry.rect, baseline_geometry.rect) > 0.90);
        for (int index = 0; index < 5; ++index) {
            const auto error = std::hypot(geometry.points[index].x - baseline_geometry.points[index].x,
                                          geometry.points[index].y - baseline_geometry.points[index].y);
            CHECK(error < 5.0);
        }
        CHECK(similarity > 0.95f);
        REQUIRE(HFReleaseInspireFaceSession(session) == HSUCCEED);
    }
}

TEST_CASE("test_FaceDetectTileLightTracker", "[detection_tiling]") {
    auto image = inspirecv::Image::Create(GET_DATA("data/bulk/kun.jpg"));
    REQUIRE_FALSE(image.Empty());
    HFFaceDetectTileConfig config;
    REQUIRE(HFInitFaceDetectTileConfig(&config) == HSUCCEED);
    config.mode = HF_FACE_DETECT_TILE_FIXED_GRID;
    config.tile_width = image.Width() * 2 / 3;
    config.tile_height = image.Height();
    config.enable_coarse_lane = HF_STATUS_DISABLE;
    config.enable_frame_diff = HF_STATUS_ENABLE;

    HFSessionCustomParameter parameter = {0};
    HFSession session = nullptr;
    REQUIRE(HFCreateInspireFaceSessionEx(parameter, HF_DETECT_MODE_LIGHT_TRACK, 3, 320, -1, &config, &session) == HSUCCEED);
    HFImageStream stream;
    REQUIRE(CVImageToImageStream(image, stream) == HSUCCEED);

    HInt32 track_id = -1;
    for (int frame = 0; frame < 5; ++frame) {
        HFMultipleFaceData faces = {0};
        REQUIRE(HFExecuteFaceTrack(session, stream, &faces) == HSUCCEED);
        REQUIRE(faces.detectedNum == 1);
        if (frame == 0) {
            track_id = faces.trackIds[0];
        } else {
            CHECK(faces.trackIds[0] == track_id);
            CHECK(faces.trackCounts[0] > 0);
        }
    }
    REQUIRE(HFReleaseImageStream(stream) == HSUCCEED);
    REQUIRE(HFReleaseInspireFaceSession(session) == HSUCCEED);
}

TEST_CASE("test_FaceDetectDynamicMosaic640", "[detection_tiling]") {
    auto image = inspirecv::Image::Create(GET_DATA("data/bulk/kun.jpg"));
    REQUIRE_FALSE(image.Empty());
    HFFaceDetectTileConfig config;
    REQUIRE(HFInitFaceDetectTileConfig(&config) == HSUCCEED);
    config.mode = HF_FACE_DETECT_TILE_DYNAMIC_MOSAIC;
    config.tile_width = image.Width() * 2 / 3;
    config.tile_height = image.Height();
    config.enable_coarse_lane = HF_STATUS_DISABLE;
    config.enable_frame_diff = HF_STATUS_ENABLE;

    HFSessionCustomParameter parameter = {0};
    parameter.enable_recognition = HF_STATUS_ENABLE;
    HFSession session = nullptr;
    REQUIRE(HFCreateInspireFaceSessionEx(parameter, HF_DETECT_MODE_ALWAYS_DETECT, 3, 640, -1, &config, &session) == HSUCCEED);
    float similarity = 0.0f;
    REQUIRE(CompareTwoFaces(session, image, image, similarity));
    CHECK(similarity > 0.95f);
    REQUIRE(HFReleaseInspireFaceSession(session) == HSUCCEED);
}
