// Rawr 17U fork: sensor modes inside camera 0 - which lens a frame belongs to, and which lenses camera 0 can carry.
#undef NDEBUG
#include <cassert>
#include <cstdio>

#include "camera/CameraRouting.h"
#include "imaging/ReaderLensTag.h"

using namespace rawrcam;
namespace {
camera::CameraKeySetting key(const char* tag, double value) {
    camera::CameraKeySetting k;
    k.tag = tag;
    k.scope = camera::CameraKeySetting::Scope::Request;
    k.values = {value};
    return k;
}
camera::LensRoute lens(const char* id, const char* cameraId) {
    camera::LensRoute r;
    r.lensId = id;
    r.cameraId = cameraId;
    return r;
}
void testReaderTag() {
    imaging::ReaderLensTag t;
    assert(t.of(10, 500) == 10 && t.latest(10) == 10);
    t.follow(7, 1000);  // the zoom's generation may be the older one
    assert(t.of(10, 999) == 10 && t.of(10, 1000) == 7 && t.latest(10) == 7);
    t.follow(10, 2000);
    assert(t.of(10, 1999) == 7 && t.of(10, 2000) == 10 && t.latest(10) == 10);
    t.follow(10, 1900);  // told again
    assert(t.of(10, 1950) == 10 && t.of(10, 1800) == 7);
    t.reset();
    assert(t.of(3, 0) == 3);
}
void testRoute() {
    auto isz = lens("Tele ISZ", "4");
    isz.sensorLayoutBlock = 2;
    assert(!camera::sharedInSensorZoom(isz));  // no sensor mode asked
    isz.vendorKeys = {key(camera::kSensorModeTag, 9), key("xiaomi.zoomRatio.debug.setZoomRatioCode", 4.3)};
    assert(camera::sharedInSensorZoom(isz));
    auto dcg = isz;
    dcg.sensorLayoutBlock = 1;
    assert(!camera::sharedInSensorZoom(dcg));
    auto off = isz;
    off.vendorKeys[0].enabled = false;
    assert(!camera::sharedInSensorZoom(off));
    auto session = isz;
    session.vendorKeys[0].scope = camera::CameraKeySetting::Scope::Session;
    assert(!camera::sharedInSensorZoom(session));
    auto front = isz;
    front.cameraId = "1";
    assert(!camera::sharedInSensorZoom(front));
    assert(camera::normalSensorMode("2") == 1 && camera::normalSensorMode("3") == 1 && camera::normalSensorMode("4") == 4 &&
           camera::normalSensorMode("1") == -1);
}
void testModes() {
    auto dcg = lens("Tele DCG", "4");
    assert(!camera::namesSensorMode(dcg) && camera::sensorModeIsoMax(dcg) == 0);
    dcg.vendorKeys = {key(camera::kSensorModeTag, 6)};
    assert(camera::namesSensorMode(dcg) && camera::sensorModeIsoMax(dcg) == 320);
    auto isz = lens("Tele ISZ", "4");
    isz.sensorLayoutBlock = 2;
    isz.vendorKeys = {key(camera::kSensorModeTag, 9)};
    assert(camera::sensorModeIsoMax(isz) == 1280);
    auto dsg = lens("0.6x DSG", "3");
    dsg.vendorKeys = {key(camera::kSensorModeTag, 3)};
    assert(camera::sensorModeIsoMax(dsg) == 500);
    auto still = lens("1x 50MP Q", "2");
    still.vendorKeys = {key(camera::kSensorModeTag, 11)};
    still.vendorKeys[0].scope = camera::CameraKeySetting::Scope::Still;
    assert(!camera::namesSensorMode(still));
}
}  // namespace
int main() {
    testReaderTag();
    testRoute();
    testModes();
    std::puts("sensor_modes_test ok");
}
