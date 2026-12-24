#include <algorithm>
#include <stdexcept>
#include <vector>
#include "settings/test_settings.h"
#include "middleware/thread/task_thread_pool.h"
#include "track_module/detection_tiling.h"

using namespace inspire;

namespace {

size_t GridTaskCount(const std::vector<DetectionTileTask>& tasks) {
    return static_cast<size_t>(std::count_if(tasks.begin(), tasks.end(), [](const DetectionTileTask& task) { return !task.coarse; }));
}

void CheckFullCoverage(const std::vector<DetectionTileTask>& tasks, int32_t width, int32_t height) {
    int32_t max_x = 0;
    int32_t max_y = 0;
    for (const auto& task : tasks) {
        if (task.coarse) {
            continue;
        }
        CHECK(task.source_rect.GetX() >= 0);
        CHECK(task.source_rect.GetY() >= 0);
        CHECK(task.source_rect.GetX() + task.source_rect.GetWidth() <= width);
        CHECK(task.source_rect.GetY() + task.source_rect.GetHeight() <= height);
        max_x = std::max(max_x, task.source_rect.GetX() + task.source_rect.GetWidth());
        max_y = std::max(max_y, task.source_rect.GetY() + task.source_rect.GetHeight());
    }
    CHECK(max_x == width);
    CHECK(max_y == height);
}

}  // namespace

TEST_CASE("test_TaskThreadPoolParallelFor", "[detection_tiling]") {
    REQUIRE(TaskThreadPool::SetConfiguredThreadCount(2) == 0);
    auto pool = TaskThreadPool::Instance();
    REQUIRE(pool != nullptr);
    CHECK(pool->Size() == 2);
    CHECK_FALSE(pool->IsWorkerThread());

    std::vector<int32_t> values(100, 0);
    pool->ParallelFor(values.size(), 4, [&](size_t index) { values[index] = static_cast<int32_t>(index); });
    for (size_t index = 0; index < values.size(); ++index) {
        CHECK(values[index] == static_cast<int32_t>(index));
    }

    CHECK_THROWS(pool->ParallelFor(4, 2, [](size_t index) {
        if (index == 1) {
            throw std::runtime_error("expected test exception");
        }
    }));

    TaskThreadPool::Shutdown();
    REQUIRE(TaskThreadPool::SetConfiguredThreadCount(0) == 0);
}

TEST_CASE("test_DetectionTilingEdgeGeometry", "[detection_tiling]") {
    DetectionTileConfig config;
    config.mode = DetectionTileMode::FIXED_GRID;
    DetectionTilingModule module(config);

    auto tasks = module.BuildTasks(1280, 720);
    REQUIRE(tasks.size() == 1);
    CHECK_FALSE(tasks[0].coarse);
    CheckFullCoverage(tasks, 1280, 720);

    tasks = module.BuildTasks(1920, 1080);
    REQUIRE(tasks.size() == 2);
    CHECK(tasks[0].source_rect.GetWidth() == 1200);
    CHECK(tasks[0].source_rect.GetHeight() == 1080);
    CHECK(tasks[0].source_rect.GetX() + tasks[0].source_rect.GetWidth() - tasks[1].source_rect.GetX() == 480);
    CheckFullCoverage(tasks, 1920, 1080);

    tasks = module.BuildTasks(2560, 1440);
    REQUIRE(GridTaskCount(tasks) == 8);
    REQUIRE(tasks.size() == 9);
    CHECK(tasks[0].source_rect.GetWidth() == 915);
    CHECK(tasks[0].source_rect.GetHeight() == 823);
    CHECK(tasks[0].source_rect.GetX() + tasks[0].source_rect.GetWidth() - tasks[1].source_rect.GetX() == 366);
    CHECK(tasks[0].source_rect.GetY() + tasks[0].source_rect.GetHeight() - tasks[4].source_rect.GetY() == 205);
    CHECK(tasks.back().coarse);
    CHECK(tasks.back().coarse_min_face == 823);
    CheckFullCoverage(tasks, 2560, 1440);

    tasks = module.BuildTasks(3840, 2160);
    REQUIRE(GridTaskCount(tasks) == 18);
    REQUIRE(tasks.size() == 19);
    CHECK(tasks[0].source_rect.GetWidth() == 960);
    CHECK(tasks[0].source_rect.GetHeight() == 864);
    CHECK(tasks[0].source_rect.GetX() + tasks[0].source_rect.GetWidth() - tasks[1].source_rect.GetX() == 384);
    CHECK(tasks[0].source_rect.GetY() + tasks[0].source_rect.GetHeight() - tasks[6].source_rect.GetY() == 216);
    CHECK(tasks.back().coarse_min_face == 864);
    CheckFullCoverage(tasks, 3840, 2160);
}

TEST_CASE("test_DetectionTilingBudgetKeepsCoverage", "[detection_tiling]") {
    DetectionTileConfig config;
    config.mode = DetectionTileMode::FIXED_GRID;
    config.max_tiles_per_frame = 2;
    DetectionTilingModule module(config);
    const auto tasks = module.BuildTasks(3840, 2160);
    REQUIRE(GridTaskCount(tasks) <= 2);
    CheckFullCoverage(tasks, 3840, 2160);
}

TEST_CASE("test_DetectionTilingManualGeometry", "[detection_tiling]") {
    DetectionTileConfig config;
    config.mode = DetectionTileMode::FIXED_GRID;
    config.tile_width = 320;
    config.tile_height = 240;
    config.tile_overlap_x_pct = 25;
    config.tile_overlap_y_pct = 25;
    config.enable_coarse_lane = false;
    DetectionTilingModule module(config);
    const auto tasks = module.BuildTasks(640, 480);
    REQUIRE(GridTaskCount(tasks) == 9);
    CheckFullCoverage(tasks, 640, 480);
}

TEST_CASE("test_DetectionTilingOverlapConsolidation", "[detection_tiling]") {
    DetectionTileTask first;
    first.source_rect = inspirecv::Rect2i::Create(0, 0, 1200, 1080);
    first.region_id = 0;
    DetectionTileTask second;
    second.source_rect = inspirecv::Rect2i::Create(720, 0, 1200, 1080);
    second.region_id = 1;
    const std::vector<DetectionTileTask> tasks = {first, second};
    const std::vector<inspirecv::Rect2f> no_activity;

    auto scheduled = ScheduleDetectionTasks(tasks, {inspirecv::Rect2i::Create(800, 100, 100, 100)}, no_activity, false);
    REQUIRE(scheduled.size() == 1);
    CHECK(scheduled[0].source_rect.GetX() <= 800);
    CHECK(scheduled[0].source_rect.GetY() <= 100);
    CHECK(scheduled[0].source_rect.GetX() + scheduled[0].source_rect.GetWidth() >= 900);
    CHECK(scheduled[0].source_rect.GetY() + scheduled[0].source_rect.GetHeight() >= 200);

    scheduled = ScheduleDetectionTasks(tasks,
                                       {inspirecv::Rect2i::Create(800, 100, 100, 100), inspirecv::Rect2i::Create(100, 100, 100, 100)},
                                       no_activity, false);
    CHECK(scheduled.size() == 2);

    scheduled = ScheduleDetectionTasks(tasks, {}, no_activity, false);
    CHECK(scheduled.empty());

    scheduled = ScheduleDetectionTasks(tasks, {}, no_activity, true);
    CHECK(scheduled.size() == 2);
}

TEST_CASE("test_DetectionTilingMosaicPacking", "[detection_tiling]") {
    DetectionTileConfig config;
    config.mode = DetectionTileMode::DYNAMIC_MOSAIC;
    config.max_mosaic_canvases = 1;
    DetectionTilingModule module(config);
    std::vector<DetectionTileTask> tasks;
    for (int index = 0; index < 4; ++index) {
        DetectionTileTask task;
        task.source_rect = inspirecv::Rect2i::Create((index % 2) * 400, (index / 2) * 400, 150, 150);
        task.region_id = index;
        tasks.push_back(task);
    }
    bool fits = false;
    const auto packed = module.BuildMosaicTasks(tasks, 640, fits);
    REQUIRE(fits);
    REQUIRE(packed.size() == 4);
    for (size_t first = 0; first < packed.size(); ++first) {
        CHECK(packed[first].canvas_index == 0);
        CHECK(packed[first].scale_x == Approx(2.0f));
        CHECK(packed[first].scale_y == Approx(2.0f));
        for (size_t second = first + 1; second < packed.size(); ++second) {
            const auto& a = packed[first].canvas_rect;
            const auto& b = packed[second].canvas_rect;
            const bool separated = a.GetX() + a.GetWidth() <= b.GetX() || b.GetX() + b.GetWidth() <= a.GetX() ||
                                   a.GetY() + a.GetHeight() <= b.GetY() || b.GetY() + b.GetHeight() <= a.GetY();
            CHECK(separated);
        }
    }
    const auto point_canvas_x = static_cast<float>(packed[3].canvas_rect.GetX()) + packed[3].canvas_rect.GetWidth() / 2.0f;
    const auto source_x = packed[3].source_rect.GetX() + (point_canvas_x - packed[3].canvas_rect.GetX()) / packed[3].scale_x;
    CHECK(source_x == Approx(packed[3].source_rect.GetX() + packed[3].source_rect.GetWidth() / 2.0f));
}

TEST_CASE("test_DetectionTilingMosaicOverflow", "[detection_tiling]") {
    DetectionTileConfig config;
    config.mode = DetectionTileMode::DYNAMIC_MOSAIC;
    config.max_mosaic_canvases = 1;
    DetectionTilingModule module(config);
    std::vector<DetectionTileTask> tasks(2);
    tasks[0].source_rect = inspirecv::Rect2i::Create(0, 0, 400, 400);
    tasks[1].source_rect = inspirecv::Rect2i::Create(500, 0, 400, 400);
    bool fits = true;
    const auto packed = module.BuildMosaicTasks(tasks, 640, fits);
    CHECK_FALSE(fits);
    CHECK(packed.empty());
}
