#include <iostream>
#include <vector>
#include <memory>
#include <inspirecv/inspirecv.h>
#include <inspireface/inspireface.hpp>

using namespace inspirecv;
using namespace inspire;
#include <chrono>
#include <deque>

int main(int argc, char** argv) {

    //参数解析
    if (argc != 3) {
        std::cout << "Usage: " << argv[0] << " <model_path> <image_path>" << std::endl;
        return -1;
    }
    std::string model_path = argv[1];
    std::string image_path = argv[2];


    // Global init(only once)
    INSPIREFACE_CONTEXT->Reload(model_path);
    INSPIREFACE_CONTEXT->SwitchImageProcessingBackend(inspire::Launch::ImageProcessingBackend::IMAGE_PROCESSING_RGA);
    INSPIREFACE_CONTEXT->SetRockchipDmaHeapPath("/dev/dma_heap/system");

    // Create image and frame process
    inspirecv::Image image1 = inspirecv::Image::Create(image_path);
    inspirecv::FrameProcess process1 = inspirecv::FrameProcess::Create(image1.Data(), image1.Height(), image1.Width(), inspirecv::BGR, inspirecv::ROTATION_0);


    int detect_level_px = 640;
    // Create session
    inspire::CustomPipelineParameter param;
    param.enable_recognition = true;
    std::shared_ptr<inspire::Session> session(
        inspire::Session::CreatePtr(inspire::DETECT_MODE_TRACK_BY_DETECT, 100, param, 640));
    INSPIREFACE_CHECK_MSG(session != nullptr, "Session is not valid");

    // Detect and track
    // 在 while 循环外定义
    std::deque<std::chrono::steady_clock::time_point> frame_times;
    while(true){

        // 记录本帧时间
        auto now = std::chrono::steady_clock::now();
        frame_times.push_back(now);

        // 移除 1 秒之前的时间戳
        while (!frame_times.empty() &&std::chrono::duration_cast<std::chrono::milliseconds>(now - frame_times.front()).count() > 1000) {
            frame_times.pop_front();
        }
        // 最近 1 秒内的调用次数
        size_t fps = frame_times.size();

        std::vector<inspire::FaceTrackWrap> results1;
        session->FaceDetectAndTrack(process1, results1);
        int max_track_id = 0;

        for (int i = 0; i < results1.size(); ++i) {
            max_track_id = std::max(max_track_id, results1[i].trackId);

            //auto rect = results1[i].rect;
            //image1.DrawRect(inspirecv::Rect<int>(rect.x,rect.y,rect.width,rect.height), inspirecv::Color::Green, 3);

            // Get feature
            //inspire::FaceEmbedding feature1;
            //session->FaceFeatureExtract(process1, results1[i], feature1);
            //std::cout << "人脸向量化完成: " << results1[i].trackState<< std::endl;
            //std::cout <<"isNormal="<<feature1.isNormal<< std::endl;
            //std::cout <<",norm="<<feature1.norm<< std::endl;
            //std::cout <<",embedding=";
            //for (size_t i = 0; i < feature1.embedding.size(); i++) {
            //    std::cout << feature1.embedding[i] << ",";
            //}

        }
        std::cout<< "跟踪人数："<<results1.size() << ",帧率: " << fps << " fps max_track_id="<< max_track_id<< std::endl;
    }
    /*
    image1.Write("images/out-640.jpg");

    // Get feature
    inspire::FaceEmbedding feature1;
    session->FaceFeatureExtract(process1, results1[0], feature1);
	std::cout << "人脸向量化完成: "<< std::endl;
	std::cout <<"isNormal="<<feature1.isNormal<< std::endl;
	std::cout <<",norm="<<feature1.norm<< std::endl;
	std::cout <<",embedding=";
	for (size_t i = 0; i < feature1.embedding.size(); i++) {
		std::cout << feature1.embedding[i] << ",";
	}*/
    return 0;
}