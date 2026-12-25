#include "settings/test_settings.h"
#include "unit/test_helper/test_help.h"
#include <inspireface/include/inspireface/inspireface.hpp>

using namespace inspire;

TEST_CASE("test_CppDetectionTiling", "[detection_tiling]") {
    auto image = inspirecv::Image::Create(GET_DATA("data/bulk/kun.jpg"));
    REQUIRE_FALSE(image.Empty());

    DetectionTileConfig config;
    config.mode = DetectionTileMode::FIXED_GRID;
    config.tile_width = image.Width() * 2 / 3;
    config.tile_height = image.Height();
    config.enable_coarse_lane = false;

    CustomPipelineParameter parameter;
    auto session = std::shared_ptr<Session>(Session::CreatePtr(DetectModuleMode::DETECT_MODE_ALWAYS_DETECT, 3, parameter, 320, -1, config));
    REQUIRE(session != nullptr);
    auto process = inspirecv::FrameProcess::Create(image, inspirecv::BGR, inspirecv::ROTATION_0);
    std::vector<FaceTrackWrap> faces;
    REQUIRE(session->FaceDetectAndTrack(process, faces) == HSUCCEED);
    CHECK(faces.size() == 1);

    DetectionTileConfig invalid = config;
    invalid.detect_workers = 257;
    int32_t result = HSUCCEED;
    auto failed = std::shared_ptr<Session>(Session::CreatePtr(DetectModuleMode::DETECT_MODE_ALWAYS_DETECT, 3, parameter, 320, -1, invalid, &result));
    REQUIRE(failed != nullptr);
    CHECK(result == HERR_INVALID_PARAM);
}
