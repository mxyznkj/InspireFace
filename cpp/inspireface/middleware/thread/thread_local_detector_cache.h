#ifndef INSPIRE_THREAD_LOCAL_DETECTOR_CACHE_H
#define INSPIRE_THREAD_LOCAL_DETECTOR_CACHE_H

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include "middleware/model_archive/inspire_model/inspire_model.h"
#include "track_module/face_detect/face_detect_adapt.h"

namespace inspire {

struct ThreadLocalDetectorSpec {
    InspireModel model;
    std::string cache_key;
    int32_t input_size = 320;
    float cls_threshold = 0.5f;
    float nms_threshold = 0.4f;
};

std::string MakeThreadLocalDetectorCacheKey(const InspireModel& model, int32_t input_size);

class ThreadLocalDetectorCache {
public:
    static FaceDetectAdapt& Acquire(const ThreadLocalDetectorSpec& spec);
    static void Clear();

private:
    static std::unordered_map<std::string, std::unique_ptr<FaceDetectAdapt>>& LocalCache();

private:
    static thread_local std::unordered_map<std::string, std::unique_ptr<FaceDetectAdapt>> cache_;
};

}  // namespace inspire

#endif  // INSPIRE_THREAD_LOCAL_DETECTOR_CACHE_H
