#pragma once

// Windows x64 declarations for the dynamically loaded CUDA Driver and NVDEC
// 12.2 interfaces. The picture parameter object is owned by the NVDEC parser.
#include <cstddef>
#include <cstdint>

namespace nvdec {

using DeviceAddress = std::uint64_t;
using Context = void*;
using GraphicsResource = void*;
using Array = void*;

enum class Codec : int { hevc = 8, av1 = 11 };
enum class Memory : int { host = 1, device = 2, array = 3 };

template<class T> struct Rectangle { T left, top, right, bottom; };

struct Format {
    Codec codec;
    unsigned rateNumerator, rateDenominator;
    unsigned char progressive, lumaDepthMinus8, chromaDepthMinus8, minSurfaces;
    unsigned codedWidth, codedHeight;
    Rectangle<int> visible;
    int chroma;
    unsigned bitrate;
    int aspectX, aspectY;
    unsigned char signalFlags, primaries, transfer, matrix;
    unsigned sequenceHeaderSize;
};

struct DecoderConfig {
    unsigned width, height, decodeSurfaces;
    Codec codec;
    int chroma;
    unsigned creationFlags, bitDepthMinus8, intraOnly, maxWidth, maxHeight, reserved;
    Rectangle<short> visible;
    int outputFormat, deinterlaceMode;
    unsigned mappedWidth, mappedHeight, outputSurfaces;
    void* contextLock;
    Rectangle<short> target;
    unsigned histogram, reservedTail[4];
};

struct PictureParameters;

struct DisplayPicture {
    int index, progressive, topFieldFirst, repeatFirstField;
    std::int64_t timestamp;
};

struct ParserConfig {
    Codec codec;
    unsigned decodeSurfaces, clockHz, errorThreshold, displayDelay, flags, reserved[4];
    void* user;
    int (__stdcall *sequence)(void*, Format*);
    int (__stdcall *decode)(void*, PictureParameters*);
    int (__stdcall *display)(void*, DisplayPicture*);
    void* operatingPoint;
    void* sei;
    void* reservedTail[5];
    void* extendedFormat;
};

enum PacketFlags : unsigned { endOfStream = 1, hasTimestamp = 2, endOfPicture = 8 };

struct Packet {
    unsigned flags, size;
    const unsigned char* data;
    std::int64_t timestamp;
};

struct Processing {
    int progressive, secondField, topFieldFirst, unpairedField;
    unsigned reservedFlags, reservedZero;
    DeviceAddress rawInput;
    unsigned rawInputPitch, rawInputFormat;
    DeviceAddress rawOutput;
    unsigned rawOutputPitch, reserved;
    void* stream;
    unsigned reservedTail[46];
    DeviceAddress* histogram;
    void* reservedPointer;
};

struct Copy2D {
    std::size_t srcX, srcY;
    Memory srcType;
    const void* srcHost;
    DeviceAddress srcDevice;
    Array srcArray;
    std::size_t srcPitch;
    std::size_t dstX, dstY;
    Memory dstType;
    void* dstHost;
    DeviceAddress dstDevice;
    Array dstArray;
    std::size_t dstPitch, widthBytes, height;
};

static_assert(sizeof(Format) == 64 && offsetof(Format, visible) == 24);
static_assert(sizeof(DecoderConfig) == 112 && offsetof(DecoderConfig, contextLock) == 72);
static_assert(sizeof(ParserConfig) == 136 && offsetof(ParserConfig, user) == 40);
static_assert(sizeof(DisplayPicture) == 24 && sizeof(Packet) == 24);
static_assert(sizeof(Processing) == 264 && offsetof(Processing, stream) == 56);
static_assert(sizeof(Copy2D) == 128 && offsetof(Copy2D, widthBytes) == 112);

} // namespace nvdec
