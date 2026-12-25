#include "thread_local_detector_cache.h"

#include <sstream>
#include <stdexcept>

namespace inspire {

thread_local std::unordered_map<std::string, std::unique_ptr<FaceDetectAdapt>> ThreadLocalDetectorCache::cache_;

std::string MakeThreadLocalDetectorCacheKey(const InspireModel& model, int32_t input_size) {
    std::ostringstream key;
    key << model.name << '|' << model.fullname << '|' << model.version << '|' << model.modelType << '|' << model.inferEngine << '|' << model.inferDevice
        << '|' << model.inferBackend << '|' << input_size;
    return key.str();
}

FaceDetectAdapt& ThreadLocalDetectorCache::Acquire(const ThreadLocalDetectorSpec& spec) {
    auto& cache = LocalCache();
    auto found = cache.find(spec.cache_key);
    if (found == cache.end()) {
        std::unique_ptr<FaceDetectAdapt> detector(new FaceDetectAdapt(spec.input_size));
        InspireModel model_copy = spec.model;
        const int32_t status = detector->LoadData(model_copy, model_copy.modelType, false);
        if (status != InferenceWrapper::WrapperOk) {
            std::ostringstream message;
            message << "failed to initialize thread-local detector: " << spec.cache_key << ", status=" << status;
            throw std::runtime_error(message.str());
        }
        found = cache.emplace(spec.cache_key, std::move(detector)).first;
    }
    found->second->SetClsThreshold(spec.cls_threshold);
    found->second->SetNmsThreshold(spec.nms_threshold);
    return *found->second;
}

void ThreadLocalDetectorCache::Clear() {
    LocalCache().clear();
}

std::unordered_map<std::string, std::unique_ptr<FaceDetectAdapt>>& ThreadLocalDetectorCache::LocalCache() {
    return cache_;
}

}  // namespace inspire
