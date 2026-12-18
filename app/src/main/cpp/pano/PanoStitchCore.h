// Rawr 17U fork: from apos-fandango's rawr-xiaomi14u (as of his main 98b070c, Dec 13), unchanged.
// X14U Pano (Dec 3): the panorama stitch itself, without JNI, so it also builds on a desktop for testing.
//
// OpenCV's matching and camera solving are kept; warping, exposure / vignetting matching, seams and blending are our
// own (the default Stitcher's bilinear warp and multi-band blender lost about 70% of the frames' fine detail).

#pragma once

#include <array>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace rawrpano {

struct StitchInput {
    /** Frames, BGR 8-bit, upright (EXIF rotation applied). */
    std::vector<cv::Mat> frames;
    /** Per frame: the phone's orientation when it was taken (Android rotation matrix, device to world, row-major),
     *  or empty when not known. */
    std::vector<std::vector<float>> orientations;
    /** Field of view across a frame's short side (degrees); 0 when not known. */
    double fovShortDeg = 0.0;
    /** 0 Auto, 1 Rectilinear, 2 Cylindrical, 3 Panini, 4 Spherical. */
    int projection = 0;
    double spanDegrees = 0.0;
    /** An up / down sweep. */
    bool vertical = false;
    /** Free memory (bytes), 0 if unknown. */
    double availableBytes = 0.0;
    /** Dec 4: the result will have its edge gaps filled (a Mercator crop may then leave a few % of gaps). */
    bool fillEdges = false;
};

struct StitchResult {
    cv::Mat pano;
    /** How it was made (for the EXIF), on success. */
    std::string how;
    /** Why it failed ("" on success). */
    std::string error;
    /** The projection used (1..4, 5 = Mercator for tall sets in Auto). */
    int projection = 0;
    int framesUsed = 0;
};

/** Projection for [asked] (0 = Auto): Rectilinear up to 120° across, else Cylindrical (Spherical for up / down).
 *  Tall sets (3x3) in Auto end as Mercator (stitched on a sideways sphere, then re-projected). */
int resolveProjection(int asked, double spanDegrees, bool vertical);

/** The detailed stitch. Frames are corrected in place (exposure / vignetting) and may be released. */
StitchResult stitchDetailed(StitchInput& input);

}  // namespace rawrpano
