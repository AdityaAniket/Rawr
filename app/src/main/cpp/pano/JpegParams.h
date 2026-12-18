// Rawr 17U fork: copied from apos-fandango's rawr-xiaomi14u (main 656564fe).
#pragma once
// X14U (Dec 13, user: one JPEG setting for every JPEG Rawr writes): quality and Settings' chroma subsampling for the
// OpenCV writers in this library (Stack, HDR merge, Pano). Kotlin sets the subsampling before a job
// (FrameStackNative.setJpegSampling); 0 = 4:4:4, 1 = 4:2:2, 2 = 4:2:0.
#include <algorithm>
#include <atomic>
#include <vector>

#include <opencv2/imgcodecs.hpp>

namespace x14u {

inline std::atomic<int>& jpegSampling() {
    static std::atomic<int> value{1};
    return value;
}

inline std::vector<int> jpegParams(int quality) {
    const int sampling = jpegSampling().load();
    return {cv::IMWRITE_JPEG_QUALITY, std::clamp(quality, 50, 100), cv::IMWRITE_JPEG_SAMPLING_FACTOR,
            sampling == 0 ? cv::IMWRITE_JPEG_SAMPLING_FACTOR_444
            : sampling == 2 ? cv::IMWRITE_JPEG_SAMPLING_FACTOR_420 : cv::IMWRITE_JPEG_SAMPLING_FACTOR_422};
}

}  // namespace x14u
