#pragma once
#ifndef INSPIRE_FACE_TRACK_MODULE_DETECTION_TILING_H
#define INSPIRE_FACE_TRACK_MODULE_DETECTION_TILING_H

#include <chrono>
#include <map>
#include <vector>
#include "data_type.h"
#include "face_detect/face_detect_adapt.h"
#include "frame_process.h"
#include "middleware/thread/thread_local_detector_cache.h"

namespace inspire {

struct DetectionTileTask {
    inspirecv::Rect2i source_rect;
    inspirecv::Rect2i canvas_rect;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    int32_t canvas_index = -1;
    int32_t region_id = 0;
    bool coarse = false;
    int32_t coarse_min_face = 0;
};

struct RegionScaleState {
    float minimum_face = 0.0f;
    int32_t samples = 0;
    std::chrono::steady_clock::time_point last_adjustment;
};

std::vector<DetectionTileTask> ScheduleDetectionTasks(const std::vector<DetectionTileTask>& tasks,
                                                      const std::vector<inspirecv::Rect2i>& changed_rects,
                                                      const std::vector<inspirecv::Rect2f>& activity_rects,
                                                      bool include_all);

class DetectionTilingModule {
public:
    explicit DetectionTilingModule(const DetectionTileConfig& config);

    FaceLocList Detect(inspirecv::FrameProcess& process, FaceDetectAdapt& detector,
                       const std::vector<inspirecv::Rect2f>& mask_rects = {},
                       const std::vector<inspirecv::Rect2f>& activity_rects = {},
                       const ThreadLocalDetectorSpec* parallel_spec = nullptr);

    std::vector<DetectionTileTask> BuildTasks(int32_t rotated_width, int32_t rotated_height) const;
    std::vector<DetectionTileTask> BuildMosaicTasks(std::vector<DetectionTileTask> tasks, int32_t detector_input_size, bool& fits);
    const DetectionTileConfig& GetConfig() const;
    void Reset();

private:
    std::vector<DetectionTileTask> BuildDynamicTasks(const std::vector<inspirecv::Rect2i>& changed_rects,
                                                     const std::vector<inspirecv::Rect2f>& activity_rects,
                                                     const std::vector<DetectionTileTask>& fixed_tasks,
                                                     int32_t rotated_width, int32_t rotated_height, int32_t detector_input_size);
    void UpdateScaleStates(const FaceLocList& faces, const std::vector<DetectionTileTask>& fixed_tasks);

private:
    DetectionTileConfig config_;
    size_t parallel_affinity_offset_ = 0;
    mutable uint64_t frame_index_ = 0;
    std::map<int32_t, RegionScaleState> region_scale_states_;
    std::vector<uint8_t> diff_reference_;
    int32_t diff_reference_width_ = 0;
    int32_t diff_reference_height_ = 0;
    bool has_full_detection_ = false;
    std::chrono::steady_clock::time_point last_full_detection_;
    std::vector<inspirecv::Rect2f> cached_activity_rects_;
    std::chrono::steady_clock::time_point activity_updated_at_;
};

}  // namespace inspire

#endif
