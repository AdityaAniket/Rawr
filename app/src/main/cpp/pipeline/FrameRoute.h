#pragma once

// Where a camera frame goes. Frame intake, the viewfinder, video and the image memory setup all take their answer from
// this file, so a new case is added here. tests/native/frame_route_test.cpp walks every combination.
//
// The cases, by what the device can do with a camera frame:
//   buffer    The frame can be read as a buffer (the camera's own memory, or a CPU copy of it). The viewfinder reads
//             it and the ring is filled from it, so the recovery backup can read the ring in place.
//   image     No buffer (GPU unpack or copy, block-CFA remosaic, image-only import). The frame is copied into the
//             slot's own image (the "bridge") for the ring, and the backup reads the ring back through the GPU.
//   full-res  50 and 200 MP photos never pass through here: SessionEngine reads their frames from their own stream
//             into the acquired-frame journal, with no ring.

namespace rawrcam::pipeline {

enum class RingFill {
    None,        // no multiframe, a test pattern, or the bridge is not allocated yet
    FromBuffer,  // recorded by the viewfinder pass, straight from the camera buffer
    FromBridge,  // recorded after the viewfinder pass, from the bridge image
};

struct FrameRouteInput {
    bool cameraFrame = false;      // false: a screen test pattern is shown instead of the camera
    bool hasBuffer = false;        // this frame can be read as a buffer
    bool multiframe = false;       // multiframe capture is on
    bool zeroCopy = false;         // the background zero-copy setting (on by default)
    bool ringFromBuffer = false;   // debug.rawr.ring_from_buffer is not 0
    bool bridgeAllocated = false;  // the frame slot has its bridge image
};

struct FrameRoute {
    bool readBuffer = false;          // demosaic reads the buffer, not an image
    RingFill ring = RingFill::None;
    bool fillBridge = false;          // copy the frame into the bridge image, and read that image
    bool acquireForTransfer = false;  // the imported image is acquired for a transfer, not for compute
    bool ringStarved = false;         // the ring needs the bridge and it is missing: skip the ring, allocate it
};

// A viewfinder frame.
constexpr FrameRoute planFrame(const FrameRouteInput& in) {
    FrameRoute route;
    route.readBuffer = in.cameraFrame && in.hasBuffer;
    const bool fromBuffer = in.multiframe && route.readBuffer && in.ringFromBuffer;
    route.ringStarved = in.multiframe && !fromBuffer && !in.bridgeAllocated;
    const bool ringWanted = in.multiframe && in.cameraFrame && !route.ringStarved;
    if (fromBuffer)
        route.ring = RingFill::FromBuffer;
    else if (ringWanted)
        route.ring = RingFill::FromBridge;
    route.fillBridge = in.cameraFrame && (route.ring == RingFill::FromBridge || (!in.hasBuffer && !in.zeroCopy));
    route.acquireForTransfer = in.cameraFrame && (!in.zeroCopy || ringWanted);
    return route;
}

// A frame while recording video (its own two-queue submit): no ring, and the bridge only serves a frame without a
// buffer.
constexpr FrameRoute planVideoFrame(bool hasBuffer, bool bridgeAllocated) {
    FrameRoute route;
    route.readBuffer = hasBuffer;
    route.fillBridge = !hasBuffer && bridgeAllocated;
    route.acquireForTransfer = route.fillBridge;
    return route;
}

// Memory setup: buffer frames fill the ring without the bridge, so it is only allocated once a frame needs it.
constexpr bool ringSkipsBridge(bool cameraFrame, bool canImportBuffers, bool ringFromBuffer) {
    return cameraFrame && canImportBuffers && ringFromBuffer;
}

constexpr bool bridgeNeededAtConfigure(bool cameraFrame, bool canImportBuffers, bool multiframe, bool zeroCopy,
                                       bool ringFromBuffer) {
    return !zeroCopy || !canImportBuffers ||
           (multiframe && !ringSkipsBridge(cameraFrame, canImportBuffers, ringFromBuffer));
}

}  // namespace rawrcam::pipeline
