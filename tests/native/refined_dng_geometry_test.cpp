#include <cassert>

#include "capture/multiframe/RefinedDngGeometry.h"

using namespace rawrcam;

int main() {
    imaging::RawSnapshot frame{};
    frame.width = 5648;
    frame.height = 4252;
    auto context = std::make_shared<metadata::CameraContextMetadata>();
    context->geometry.pixelArrayWidth = 4080;
    context->geometry.pixelArrayHeight = 3072;
    context->geometry.preCorrectionActiveArray = context->geometry.activeArray = {8, 6, 4072, 3066, true};
    context->cropBottom = 4;
    frame.metadata.cameraContext = context;
    assert(capture::multiframe::refineSensorGeometry(frame, 4080, 3072));
    const auto& refined = *frame.metadata.cameraContext;
    const auto& a = refined.geometry.preCorrectionActiveArray;
    // Inside the scaled area, on whole colour cells, within a cell of it.
    assert(a.left == 12 && a.top == 10 && a.right == 5636 && a.bottom == 4242);
    assert(refined.cropBottom == 6 && refined.cropTop == 0);
    assert(refined.geometry.pixelArrayWidth == 5648 && refined.geometry.pixelArrayHeight == 4252);
    assert(context->geometry.pixelArrayWidth == 4080 && context->cropBottom == 4);  // the shared context is untouched

    // A RAW that is not the whole pixel array: the frame is its own geometry.
    auto other = std::make_shared<metadata::CameraContextMetadata>(*context);
    other->geometry.pixelArrayWidth = 8160;
    frame.metadata.cameraContext = other;
    assert(!capture::multiframe::refineSensorGeometry(frame, 4080, 3072));
    assert(frame.metadata.cameraContext->geometry.preCorrectionActiveArray.right == 4072);
}
