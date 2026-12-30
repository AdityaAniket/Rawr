#include <cassert>
#include <cstdio>
#include <initializer_list>

#include "pipeline/FrameRoute.h"

using namespace rawrcam::pipeline;

namespace {

// Every RingFill must be listed: a new way of filling the ring does not build until it says what it needs here.
void checkRing(const FrameRouteInput& in, const FrameRoute& route) {
    switch (route.ring) {
        case RingFill::None:
            break;
        case RingFill::FromBuffer:
            assert(in.multiframe && route.readBuffer && !route.fillBridge);
            break;
        case RingFill::FromBridge:
            assert(in.multiframe && route.fillBridge && in.bridgeAllocated);
            break;
    }
}

void everyViewfinderCombination() {
    static_assert(sizeof(FrameRouteInput) == 6 * sizeof(bool), "a new input must be walked below too");
    for (unsigned bits = 0; bits < 128u; ++bits) {
        const auto on = [bits](unsigned i) { return ((bits >> i) & 1u) != 0u; };
        const FrameRouteInput in{on(0), on(1), on(2), on(3), on(4), on(5)};
        const bool canImportBuffers = on(6);
        const FrameRoute route = planFrame(in);
        checkRing(in, route);

        // A multiframe camera frame is never silently left out: it reaches the ring or asks for the bridge.
        if (in.multiframe && in.cameraFrame) assert((route.ring != RingFill::None) != route.ringStarved);
        if (route.ringStarved) assert(route.ring == RingFill::None && !in.bridgeAllocated);
        // A test pattern touches neither the camera frame nor the ring.
        if (!in.cameraFrame)
            assert(!route.readBuffer && !route.fillBridge && !route.acquireForTransfer && route.ring == RingFill::None);
        if (route.fillBridge) assert(route.acquireForTransfer);
        // If memory setup did its part, no route fills a bridge that does not exist.
        const bool setUp = !bridgeNeededAtConfigure(in.cameraFrame, canImportBuffers, in.multiframe, in.zeroCopy,
                                                    in.ringFromBuffer) ||
                           in.bridgeAllocated;
        if (setUp && route.fillBridge) assert(in.bridgeAllocated);
    }
}

// The cases by device, with the default settings (zero copy on, ring filled from the buffer).
void namedCases() {
    // Buffer (shared camera memory or a CPU copy), multiframe: no bridge at all.
    FrameRoute route = planFrame({true, true, true, true, true, false});
    assert(route.readBuffer && route.ring == RingFill::FromBuffer && !route.fillBridge && !route.ringStarved);
    // Buffer, single shot.
    route = planFrame({true, true, false, true, true, false});
    assert(route.readBuffer && route.ring == RingFill::None && !route.fillBridge);
    // No buffer, multiframe: the first frame asks for the bridge, the next ones go through it.
    route = planFrame({true, false, true, true, true, false});
    assert(!route.readBuffer && route.ring == RingFill::None && route.ringStarved);
    route = planFrame({true, false, true, true, true, true});
    assert(!route.readBuffer && route.ring == RingFill::FromBridge && route.fillBridge && !route.ringStarved);
    // No buffer, single shot: the imported image is read directly.
    route = planFrame({true, false, false, true, true, false});
    assert(!route.readBuffer && !route.fillBridge && route.ring == RingFill::None);
    // debug.rawr.ring_from_buffer=0: the ring takes the bridge even though the viewfinder reads the buffer.
    route = planFrame({true, true, true, true, false, true});
    assert(route.readBuffer && route.ring == RingFill::FromBridge && route.fillBridge);
    // Zero copy setting off: a frame without a buffer is always copied.
    route = planFrame({true, false, false, false, true, true});
    assert(route.fillBridge && route.acquireForTransfer);
}

void videoCases() {
    for (const bool hasBuffer : {false, true})
        for (const bool bridge : {false, true}) {
            const FrameRoute route = planVideoFrame(hasBuffer, bridge);
            assert(route.ring == RingFill::None && !route.ringStarved);
            assert(route.readBuffer == hasBuffer);
            assert(route.fillBridge == (!hasBuffer && bridge));
            assert(route.acquireForTransfer == route.fillBridge);
        }
}

}  // namespace

int main() {
    everyViewfinderCombination();
    namedCases();
    videoCases();
    std::puts("FRAME_ROUTE_TEST_OK");
    return 0;
}
