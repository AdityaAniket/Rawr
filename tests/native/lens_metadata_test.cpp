#include "encoding/LensMetadata.h"
#include "encoding/jpeg/JpegLensMetadata.h"

#include <cassert>
#include <clocale>

using namespace rawrcam::encoding;

int main() {
    const std::array<float, 2> teleSensor{9.16f, 6.87f};
    const auto teleOptics = lensIdentityOptics({22.5f}, widestLensAperture({4.0f, 2.7f}));
    const auto tele = buildLensMetadata("vivo", "X300 Ultra", 22.5f, teleOptics, teleSensor, 1);
    assert(tele.make == "vivo");
    assert(tele.model == "vivo X300 Ultra back camera 22.5mm f/2.7");
    assert(tele.focalLength35mm == 85);
    assert(buildLensMetadata("vivo", "vivo X300 Ultra", 22.5f, teleOptics, teleSensor, 1).model == tele.model);
    assert(buildLensMetadata("vivo", "VIVO X300 Ultra", 22.5f, teleOptics, teleSensor, 1).model ==
           "VIVO X300 Ultra back camera 22.5mm f/2.7");
    assert(buildLensMetadata("  vivo ", " X300 Ultra ", 22.5f, teleOptics, teleSensor, 1).model == tele.model);
    assert(buildLensMetadata("A", "Another", 22.5f, teleOptics, teleSensor, 1).model ==
           "A Another back camera 22.5mm f/2.7");
    assert(buildLensMetadata("Apple", "iPhone 17 Pro Max", 6.765f,
                             lensIdentityOptics({6.765f}, widestLensAperture({1.78f})), {}, 1).model ==
           "Apple iPhone 17 Pro Max back camera 6.765mm f/1.78");
    assert(buildLensMetadata("Example", "Phone", 2.35f, lensIdentityOptics({2.35f}, widestLensAperture({2.2f})),
                             {5.08f, 3.81f}, 0).model ==
           "Example Phone front camera 2.35mm f/2.2");
    assert(buildLensMetadata("Example", "Phone", 4.0f, lensIdentityOptics({4.0f}, widestLensAperture({2.0f})),
                             {9.6f, 7.2f}, 2).model ==
           "Example Phone external camera 4mm f/2.0");

    assert(!equivalentFocalLength35mm(std::nullopt, teleSensor));
    assert(!equivalentFocalLength35mm(22.5f, {}));
    assert(buildLensMetadata("vivo", "X300 Ultra", 22.5f, lensIdentityOptics({22.5f}, {}), {}, -1).model ==
           "vivo X300 Ultra camera 22.5mm");
    assert(buildLensMetadata("vivo", "X300 Ultra", 22.5f,
                             lensIdentityOptics({}, widestLensAperture({2.7f})), teleSensor, 1).model ==
           "vivo X300 Ultra back camera");
    assert(buildLensMetadata("vivo", "X300 Ultra", 22.5f,
                             lensIdentityOptics({6.0f, 22.5f}, widestLensAperture({1.8f, 2.7f})), teleSensor, 1).model ==
           "vivo X300 Ultra back camera");
    assert(buildLensMetadata("", "", 22.5f, teleOptics, teleSensor, 1).model.empty());
    assert(buildLensMetadata("", "Phone", 22.5f, teleOptics, teleSensor, 1).model ==
           "Phone back camera 22.5mm f/2.7");
    const auto nonAscii = buildLensMetadata("Make", "Phone\n\xc3\xa9", 22.5f, teleOptics, teleSensor, 1);
    assert(nonAscii.model.find('\n') == std::string::npos);
    for (unsigned char c : nonAscii.model) assert(c >= 0x20 && c <= 0x7e);

    // Decimal formatting must not inherit an application's/device's locale.
    const auto localeBefore = std::string(std::setlocale(LC_NUMERIC, nullptr));
    for (const char* locale : {"de_DE.UTF-8", "fr_FR.UTF-8", "C"}) {
        if (std::setlocale(LC_NUMERIC, locale)) {
            assert(buildLensMetadata("vivo", "X300 Ultra", 22.5f, teleOptics, teleSensor, 1).model == tele.model);
        }
    }
    std::setlocale(LC_NUMERIC, localeBefore.c_str());

    // Rawr 17U fork: the 17 Ultra tele zoom (stock camera EXIF at 75/85/90/100 mm) and the in-sensor crop.
    {
        const std::array<float, 2> sensor{9.2f, 6.9f};
        const auto optics17 = lensIdentityOptics({19.9f}, widestLensAperture({2.39f}));
        const auto at = [&](double mm, std::string_view lens = "Tele Normal") {
            const auto z = teleZoomExif(mm);
            return buildLensMetadata("Xiaomi", "17 Ultra", z.focalMm, optics17, sensor, 1, {lens, z.fNumber});
        };
        // The four stock stops come out as the stock camera wrote them.
        assert(teleZoomExif(75).focalMm == 19.9f && teleZoomExif(75).fNumber == 2.39f);
        assert(teleZoomExif(85).focalMm == 23.0f && teleZoomExif(85).fNumber == 2.68f);
        assert(teleZoomExif(90).focalMm == 24.0f && teleZoomExif(90).fNumber == 2.78f);
        assert(teleZoomExif(100).focalMm == 26.5f && teleZoomExif(100).fNumber == 2.96f);
        for (int mm : {75, 85, 90, 100}) assert(at(mm).focalLength35mm == mm);
        assert(at(85).model == "Xiaomi 17 Ultra back camera 23mm f/2.68");
        assert(at(75).model == "Xiaomi 17 Ultra back camera 19.9mm f/2.39");
        // Every whole millimetre between reads back as itself; the aperture follows the zoom between the stops.
        for (int mm = 75; mm <= 100; ++mm) assert(at(mm).focalLength35mm == mm);
        assert(teleZoomExif(80).focalMm == 21.47f && teleZoomExif(80).fNumber == 2.54f);
        assert(teleZoomExif(95).focalMm == 25.45f && teleZoomExif(95).fNumber == 2.88f);
        assert(teleZoomExif(89.9995).fNumber == 2.78f && teleZoomExif(77.5).fNumber == 2.47f);
        assert(teleZoomExif(60).focalMm == 19.9f && teleZoomExif(140).fNumber == 2.96f);  // clamped to the optics' range
        // The crop doubles the equivalent only, and the lens string keeps the real glass.
        assert(at(75, "Tele ISZ").focalLength35mm == 150);
        assert(at(100, "Tele ISZ").focalLength35mm == 200);
        const std::array<float, 2> mainSensor{13.0f, 9.75f};
        const auto mainOptics = lensIdentityOptics({8.71f}, widestLensAperture({1.67f}));
        const auto plain = buildLensMetadata("Xiaomi", "17 Ultra", 8.71f, mainOptics, mainSensor, 1, {"1x Normal", 1.67f});
        const auto isz = buildLensMetadata("Xiaomi", "17 Ultra", 8.71f, mainOptics, mainSensor, 1, {"1x ISZ", 1.67f});
        assert(plain.focalLength35mm && isz.focalLength35mm);
        assert(*isz.focalLength35mm == std::lround(2.0 * *equivalentFocalLength35mmExact(8.71f, mainSensor)));
        assert(isz.model == plain.model && plain.model == "Xiaomi 17 Ultra back camera 8.71mm f/1.67");
        assert(lensIsInSensorZoom("Tele isz") && !lensIsInSensorZoom("Tele Normal"));
        // No lens context (the old callers, imported DNGs) or another make: the plain formula, nothing scaled.
        assert(buildLensMetadata("Xiaomi", "17 Ultra", 23.0f, optics17, sensor, 1).focalLength35mm ==
               equivalentFocalLength35mm(23.0f, sensor));
        assert(buildLensMetadata("vivo", "X300 Ultra", 23.0f, optics17, sensor, 1, {"Tele", 2.68f}).focalLength35mm ==
               equivalentFocalLength35mm(23.0f, sensor));
        // A frame whose focal length is already the real one passes through the same inverse.
        assert(teleZoomEquivalentFromFocal(5.0f) == std::nullopt && teleZoomEquivalentFromFocal(40.0f) == std::nullopt);
    }

    jpeg::JpegCaptureContext capture;
    capture.deviceMake = "vivo";
    capture.deviceModel = "X300 Ultra";
    capture.aperture = 2.7f;
    capture.focalLengthMm = 22.5f;
    capture.captureSensorSizeMm = teleSensor;
    capture.captureLensOptics = teleOptics;
    capture.captureLensFacing = 1;
    LensMetadata generated;
    const auto jpegLens = jpeg::lensMetadataForJpeg(capture, generated);
    assert(jpegLens.make == tele.make && jpegLens.model == tele.model);
    assert(jpegLens.focalLength35mm == tele.focalLength35mm);
    capture.aperture = 4.0f;
    assert(jpeg::lensMetadataForJpeg(capture, generated).model == tele.model);
    const auto zoomSpecification = lensSpecification({22.5f, 45.0f}, widestLensAperture({2.7f, 4.0f}));
    assert(zoomSpecification && (*zoomSpecification)[2] == 0 && (*zoomSpecification)[3] == 0);
    capture.aperture.reset();
    capture.focalLengthMm.reset();
    assert(jpeg::lensMetadataForJpeg(capture, generated).model == tele.model);
    assert(!jpeg::lensMetadataForJpeg(capture, generated).focalLength35mm);

    // Re-renders must preserve source names/omissions, even on another phone.
    capture.captureSensorSizeMm.reset();
    capture.lensMake = "Source maker";
    capture.lensModel = "Source lens 16.891mm f/2.8";
    capture.focalLength35mm = 200;
    auto source = jpeg::lensMetadataForJpeg(capture, generated);
    assert(source.make == capture.lensMake && source.model == capture.lensModel);
    assert(source.focalLength35mm == 200);
    capture.lensMake.clear();
    capture.lensModel.clear();
    capture.focalLength35mm.reset();
    source = jpeg::lensMetadataForJpeg(capture, generated);
    assert(source.make.empty() && source.model.empty() && !source.focalLength35mm);

    const rawrcam::metadata::RectI active{0, 0, 4000, 3000, true};
    const rawrcam::metadata::RectI crop{1000, 750, 3000, 2250, true};
    capture.digitalZoomRatio = jpeg::captureDigitalZoomRatio(active, crop);
    assert(capture.digitalZoomRatio && double((*capture.digitalZoomRatio)[0]) / (*capture.digitalZoomRatio)[1] == 2.0);
    capture.digitalZoomRatio = jpeg::captureDigitalZoomRatio(active, active);
    assert(capture.digitalZoomRatio && (*capture.digitalZoomRatio)[0] == (*capture.digitalZoomRatio)[1]);
    capture.digitalZoomRatio = jpeg::captureDigitalZoomRatio(active, {});
    assert(!capture.digitalZoomRatio);
}
