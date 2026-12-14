#include "av_container.hpp"

#include <QtEndian>

#include <cstring>

namespace {

constexpr quint64 segment = 0x18538067;
constexpr quint64 cluster = 0x1F43B675;
constexpr quint64 timestamp = 0xE7;
constexpr quint64 simpleBlock = 0xA3;
constexpr quint64 blockGroup = 0xA0;
constexpr quint64 blockId = 0xA1;
constexpr quint64 maxElementSize = 32 * 1024 * 1024;

QByteArray bigEndian(quint64 value)
{
    QByteArray bytes;
    do {
        bytes.prepend(static_cast<char>(value & 0xff));
        value >>= 8;
    } while (value);
    return bytes;
}

QByteArray elementSize(quint64 size)
{
    int bits = 7;
    while (size >= (quint64{1} << bits) - 1) bits += 7;
    return bigEndian((quint64{1} << bits) | size);
}

QByteArray element(quint64 id, QByteArrayView data)
{
    auto bytes = bigEndian(id) + elementSize(data.size());
    bytes.append(data);
    return bytes;
}

QByteArray number(quint64 id, quint64 value)
{
    return element(id, bigEndian(value));
}

struct Vint {
    quint64 value = 0;
    int bytes = 0;
    bool unknown = false;
};

Vint readVint(QByteArrayView input, bool id)
{
    if (input.empty()) return {};
    const auto lead = static_cast<quint8>(input.front());
    if (!lead) return {0, -1};
    quint8 mask = 0x80;
    int length = 1;
    while (!(lead & mask)) { mask >>= 1; ++length; }
    if (id && length > 4) return {0, -1};
    if (input.size() < length) return {};
    quint64 value = id ? lead : lead & (mask - 1);
    for (int i = 1; i < length; ++i) value = (value << 8) | static_cast<quint8>(input[i]);
    return {value, length, !id && value == (quint64{1} << (7 * length)) - 1};
}

bool readBlock(QByteArrayView data, qint64 base, const RawAvReader::Block& receive)
{
    const auto track = readVint(data, false);
    if (track.bytes <= 0 || track.value < 1 || track.value > 2 || data.size() <= track.bytes + 3
        || (data[track.bytes + 2] & 0x06) || base < 0) return false;
    const auto offset = qFromBigEndian<qint16>(data.data() + track.bytes);
    return receive(static_cast<AvTrack>(track.value), base + offset, data.sliced(track.bytes + 3));
}

bool readBlockGroup(QByteArrayView group, qint64 base, const RawAvReader::Block& receive)
{
    while (!group.empty()) {
        const auto id = readVint(group, true);
        if (id.bytes <= 0) return false;
        const auto size = readVint(group.sliced(id.bytes), false);
        if (size.bytes <= 0 || size.unknown || size.value > static_cast<quint64>(group.size() - id.bytes - size.bytes))
            return false;
        const auto start = id.bytes + size.bytes;
        if (id.value == blockId) return readBlock(group.sliced(start, static_cast<qsizetype>(size.value)), base, receive);
        group = group.sliced(start + static_cast<qsizetype>(size.value));
    }
    return false;
}

template<class Read>
bool readChildren(QByteArrayView group, const Read& read)
{
    while (!group.empty()) {
        const auto id = readVint(group, true);
        if (id.bytes <= 0) return false;
        const auto size = readVint(group.sliced(id.bytes), false);
        const auto start = id.bytes + size.bytes;
        if (size.bytes <= 0 || size.unknown || size.value > static_cast<quint64>(group.size() - start)) return false;
        const auto length = static_cast<qsizetype>(size.value);
        if (!read(id.value, group.sliced(start, length))) return false;
        group = group.sliced(start + length);
    }
    return true;
}

bool readTracks(QByteArrayView tracks, const RawAvReader::VideoConfiguration& configuration)
{
    bool video = false;
    return readChildren(tracks, [&](quint64 id, QByteArrayView entry) {
        if (id != 0xAE) return true;
        bool isVideo = false;
        bool firstTrack = false;
        QByteArrayView codec, extra;
        if (!readChildren(entry, [&](quint64 field, QByteArrayView data) {
            if (field == 0x83) isVideo = data.size() == 1 && data.front() == 1;
            if (field == 0xD7) firstTrack = data.size() == 1 && data.front() == 1;
            if (field == 0x86) codec = data;
            if (field == 0x63A2) extra = data;
            return true;
        })) return false;
        if (!isVideo) return true;
        if (video || !firstTrack || !configuration(codec, extra)) return false;
        video = true;
        return true;
    }) && video;
}

} // namespace

QByteArray rawAvHeader(QSize size, int fps, int sampleRate, int channels, bool nv12)
{
    const auto ebml = number(0x4286, 1) + number(0x42F7, 1) + number(0x42F2, 4) + number(0x42F3, 8)
        + element(0x4282, "matroska") + number(0x4287, 4) + number(0x4285, 2);
    const auto info = number(0x2AD7B1, 1000000) + element(0x4D80, "PSK Lab") + element(0x5741, "PSK Lab");
    // RGB uses a negative height for top-down rows. NV12 in VFW has a
    // positive height and two packed planes (Y, followed by interleaved UV).
    QByteArray bitmap(40, '\0');
    qToLittleEndian<quint32>(40, bitmap.data());
    qToLittleEndian<qint32>(size.width(), bitmap.data() + 4);
    qToLittleEndian<qint32>(nv12 ? size.height() : -size.height(), bitmap.data() + 8);
    qToLittleEndian<quint16>(1, bitmap.data() + 12);
    qToLittleEndian<quint16>(nv12 ? 12 : 32, bitmap.data() + 14);
    if (nv12) std::memcpy(bitmap.data()+16, "NV12", 4);
    qToLittleEndian<quint32>(size.width() * size.height() * (nv12 ? 3 : 8) / 2, bitmap.data() + 20);
    const auto video = number(0xD7, 1) + number(0x73C5, 1) + number(0x83, 1) + number(0x9C, 0)
        + element(0x86, "V_MS/VFW/FOURCC") + element(0x63A2, bitmap)
        + number(0x23E383, 1000000000 / fps)
        + element(0xE0, number(0xB0, size.width()) + number(0xBA, size.height()));
    const double rate = sampleRate;
    quint64 rateBits;
    std::memcpy(&rateBits, &rate, sizeof(rate));
    const auto audio = number(0xD7, 2) + number(0x73C5, 2) + number(0x83, 2) + number(0x9C, 0)
        + element(0x86, "A_PCM/INT/LIT")
        + element(0xE1, number(0xB5, rateBits) + number(0x9F, channels) + number(0x6264, 16));
    return element(0x1A45DFA3, ebml) + bigEndian(segment) + QByteArray(1, '\xff')
        + element(0x1549A966, info) + element(0x1654AE6B, element(0xAE, video) + element(0xAE, audio));
}

QByteArray rawAvBlock(AvTrack track, qint64 ptsMs, QByteArrayView payload)
{
    QByteArray bytes;
    appendRawAvBlock(bytes, track, ptsMs, payload);
    return bytes;
}

void appendRawAvBlock(QByteArray& bytes, AvTrack track, qint64 ptsMs, QByteArrayView payload)
{
    const auto time = number(timestamp, static_cast<quint64>(ptsMs));
    const auto block = bigEndian(simpleBlock) + elementSize(payload.size() + 4);
    const auto header = bigEndian(cluster) + elementSize(time.size() + block.size() + 4 + payload.size());
    bytes.reserve(bytes.size() + header.size() + time.size() + block.size() + 4 + payload.size());
    bytes += header;
    bytes += time;
    bytes += block;
    bytes += static_cast<char>(0x80 | static_cast<int>(track));
    bytes += QByteArrayLiteral("\0\0\x80");
    bytes.append(payload);
}

bool RawAvReader::read(QByteArray bytes, const Block& receive, const VideoConfiguration& configuration)
{
    if (buffer_.isEmpty()) buffer_ = std::move(bytes);
    else buffer_ += bytes;
    qsizetype cursor = 0;
    while (cursor < buffer_.size()) {
        const auto pending = QByteArrayView(buffer_).sliced(cursor);
        const auto id = readVint(pending, true);
        if (id.bytes < 0) return false;
        if (!id.bytes) break;
        const auto size = readVint(pending.sliced(id.bytes), false);
        if (size.bytes < 0) return false;
        if (!size.bytes) break;
        const qsizetype header = id.bytes + size.bytes;
        if (id.value == segment || id.value == cluster) {
            if (clusterRemaining_ > 0) return false;
            clusterRemaining_ = id.value == cluster ? (size.unknown ? -1 : static_cast<qint64>(size.value)) : -2;
            timestampMs_ = -1;
            cursor += header;
            continue;
        }
        if (size.unknown || size.value > maxElementSize) return false;
        const auto length = static_cast<qsizetype>(size.value);
        if (pending.size() - header < length) break;
        const auto data = pending.sliced(header, length);
        begin_ = consumed_ + cursor;
        end_ = begin_ + header + length;
        if (timestampMs_ < 0 && id.value == timestamp && clusterRemaining_ != -2) {
            if (length < 1 || length > 7) return false;
            timestampMs_ = 0;
            for (auto byte : data) timestampMs_ = (timestampMs_ << 8) | static_cast<quint8>(byte);
        } else if (id.value == 0x1654AE6B && configuration && !readTracks(data, configuration)) {
            return false;
        } else if (id.value == simpleBlock && !readBlock(data, timestampMs_, receive)) {
            return false;
        } else if (id.value == blockGroup && !readBlockGroup(data, timestampMs_, receive)) {
            return false;
        }
        cursor += header + length;
        if (clusterRemaining_ > 0) {
            clusterRemaining_ -= header + length;
            if (clusterRemaining_ < 0) return false;
            if (clusterRemaining_ == 0) clusterRemaining_ = -2;
        }
    }
    consumed_ += cursor;
    buffer_.remove(0, cursor);
    return true;
}
