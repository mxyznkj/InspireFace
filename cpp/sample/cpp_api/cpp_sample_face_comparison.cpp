#include <iostream>
#include <vector>
#include <memory>
#include <inspirecv/inspirecv.h>
#include <inspireface/inspireface.hpp>

using namespace inspirecv;
using namespace inspire;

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
    INSPIREFACE_CONTEXT->SwitchImageProcessingBackend(inspire::Launch::ImageProcessingBackend::IMAGE_PROCESSING_CPU);
    auto model_list = INSPIREFACE_CONTEXT->GetFaceDetectModelList();
    std::vector<std::string> my_model_list ={"face_detect_160"};
    INSPIREFACE_CONTEXT->SetFaceDetectModelList(model_list);


    // Create image and frame process
    inspirecv::Image image1 = inspirecv::Image::Create(image_path);
    inspirecv::FrameProcess process1 = inspirecv::FrameProcess::Create(image1.Data(), image1.Height(), image1.Width(), inspirecv::BGR, inspirecv::ROTATION_0);


    // Create session
    inspire::CustomPipelineParameter param;
    param.enable_recognition = true;
    std::shared_ptr<inspire::Session> session(
        inspire::Session::CreatePtr(inspire::DETECT_MODE_ALWAYS_DETECT, 1, param, 320));
    INSPIREFACE_CHECK_MSG(session != nullptr, "Session is not valid");


    // Detect and track
    std::vector<inspire::FaceTrackWrap> results1;
    session->FaceDetectAndTrack(process1, results1);
    INSPIREFACE_CHECK_MSG(!results1.empty() , "No face detected");
    std::cout << "人脸检测完成: "<< std::endl;
    std::cout <<"x,y,w,h="<<results1[0].rect.x<<","<<results1[0].rect.y<< ","<<results1[0].rect.width<<","<<results1[0].rect.height<< std::endl;


    // Get feature
    inspire::FaceEmbedding feature1;
    session->FaceFeatureExtract(process1, results1[0], feature1);
	std::cout << "人脸向量化完成: "<< std::endl;
	std::cout <<"isNormal="<<feature1.isNormal<< std::endl;
	std::cout <<",norm="<<feature1.norm<< std::endl;
	std::cout <<",embedding="<< std::endl;
	for (size_t i = 0; i < feature1.embedding.size(); i++) {
		std::cout << feature1.embedding[i] << " "<< std::endl;
	}
    return 0;
}