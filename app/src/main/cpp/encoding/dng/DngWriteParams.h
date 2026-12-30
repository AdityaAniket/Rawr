#pragma once
#include <tinydng.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "color/DcpProfile.h"

namespace rawrcam::encoding::dng {

// Owned TinyDNG write parameters. All tinydng_* structs borrow from the
// owning vectors/strings below; the whole bundle outlives the write.
struct TinyDngWriteParams {
    tinydng_cfa cfa{};
    tinydng_raw_info raw{};
    tinydng_exif exif{};
    std::optional<tinydng_gps> gps;
    tinydng_write_image image{};
    tinydng_write_options options{};
    tinydng_tiling tiling{};

    // Pixel payload: points into the snapshot when tightly packed, else into
    // packedPixels.
    const uint8_t* pixelData = nullptr;
    size_t pixelBytes = 0;
    std::vector<uint8_t> packedPixels;

    std::vector<tinydng_opcode> opcodes;
    std::vector<std::vector<uint8_t>> opcodeParams;
    std::vector<uint8_t> privateData;
    // XMP packet (IFD0 tag 700) carrying the camera attitude; empty = none.
    std::string xmpPacket;

    // Owned string storage backing tinydng char* fields.
    std::string uniqueModel, make, model, software, datetime, description;
    std::string dateOriginal, dateDigitized, offsetTime, offsetOrig, offsetDig;
    std::string subsec, subsecOrig, subsecDig;
    std::string lensMake, lensModel;
    std::string profileName, profileCopyright;
    std::vector<uint8_t> compositeTimes;  // Rawr 17U fork: EXIF 0xA462 (metadata/SourceFrames.h)
    // Keeps the embedded camera profile's tables alive for the write.
    color::DcpProfilePtr dcp;

    // Re-point all tinydng char*/data pointers at owned storage. Must be
    // called after any move (short strings may live inline and not survive
    // relocation); vectors never SSO so their pointers survive moves.
    void rebind() noexcept;
};

}  // namespace rawrcam::encoding::dng
