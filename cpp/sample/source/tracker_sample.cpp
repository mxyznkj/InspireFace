#include <inspirecv/inspirecv.h>
#include <inspireface/track_module/face_track_module.h>
#include "inspireface/initialization_module/launch.h"
#include <inspireface/middleware/inspirecv_image_process.h>
#include <chrono>
#include <deque>

using namespace inspire;

int main(int argc, char* argv[]) {
    auto packPath = argv[1];
    auto sourcePath = argv[2];

    std::string expansion_path = "";
    INSPIRE_LAUNCH->Load(packPath);
    //INSPIRE_LAUNCH->SwitchImageProcessingBackend(inspire::Launch::ImageProcessingBackend::IMAGE_PROCESSING_RGA);
    INSPIRE_LAUNCH->SetRockchipDmaHeapPath("/dev/dma_heap/system");
    auto archive = INSPIRE_LAUNCH->getMArchive();
    auto mode = inspire::DetectModuleMode::DETECT_MODE_TRACK_BY_DETECT;
    FaceTrackModule tracker(mode, 100, 20, 640, -1, 30,false);
    tracker.Configuration(archive, expansion_path);

    auto image = inspirecv::Image::Create(sourcePath);
    inspirecv::InspireImageProcess processor;
    processor.SetDataBuffer(image.Data(), image.Height(), image.Width());
    processor.SetDataFormat(inspirecv::DATA_FORMAT::BGR);
    processor.SetRotationMode(inspirecv::ROTATION_MODE::ROTATION_0);

    std::deque<std::chrono::steady_clock::time_point> frame_times;
    int max_track_id = 0;
    while(true) {
        // 记录本帧时间
        auto now = std::chrono::steady_clock::now();
        frame_times.push_back(now);

        // 移除 1 秒之前的时间戳
        while (!frame_times.empty() &&std::chrono::duration_cast<std::chrono::milliseconds>(now - frame_times.front()).count() > 1000) {
            frame_times.pop_front();
        }
        // 最近 1 秒内的调用次数
        size_t fps = frame_times.size();

        tracker.UpdateStream(processor);
        auto faces = tracker.trackingFace;

        for (int j = 0; j < faces.size(); ++j) {
            auto &face = faces[j];
            max_track_id = std::max(max_track_id, face.GetTrackingId());
//            std::cout<<"keyPointFive:";
//            for (const auto& pt : face.keyPointFive) {
//                std::cout << "(" << pt.GetX() << ", " << pt.GetY() << ")";
//            }
//            std::cout<< std::endl;
//
//            std::cout<<"landmark_:";
//            for (const auto& pt : face.landmark_) {
//                std::cout << "(" << pt.GetX() << ", " << pt.GetY() << ")" ;
//            }
//            std::cout<< std::endl;
        }

        std::cout<<"image="<< image.Width() << "x" << image.Height()<< ", model=640x640, 跟踪人数："<<faces.size() << ", 帧率: " << fps << "fps, max_track_id="<< max_track_id<< std::endl;
    }

    return 0;
}