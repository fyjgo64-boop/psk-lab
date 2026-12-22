#pragma once

#include "psklab/simulation.hpp"
#include "framing.hpp"

namespace psk::telegram {

using framing::Bytes;

// Nine header bytes become exactly 126 bits: a whole number of BPSK,
// QPSK or 8PSK symbols. Interleave header and body separately so the
// receiver can check the length before allocating or demapping the body.
inline Bits block(Bytes bytes)
{
    const auto crc = framing::crc32(bytes, bytes.size());
    for (int shift=0; shift<32; shift+=8) bytes.push_back(std::uint8_t(crc >> shift));
    Bits bits;
    bits.reserve(bytes.size()*8);
    for (auto byte : bytes)
        for (int shift=7; shift>=0; --shift) bits.push_back((byte >> shift) & 1);
    return framing::encode(bits);
}

inline Bits encode(const Bytes& payload, bool binary, std::uint8_t sequence)
{
    if (payload.empty() || payload.size()>maxTelegramBytes)
        throw std::invalid_argument("passband payload must contain 1 to 128 bytes");
    auto head = block({'P','B',std::uint8_t(0x10 | unsigned(binary)),sequence,std::uint8_t(payload.size())});
    auto body = block(payload);
    head.insert(head.end(),body.begin(),body.end());
    return head;
}

inline Bytes checkedBlock(const Bits& encoded, Telegram& result)
{
    const auto bits = framing::decode(encoded, result.corrected);
    if (bits.size()%8 || bits.size()<40) return {};
    Bytes bytes(bits.size()/8, 0);
    for (std::size_t i=0; i<bits.size(); ++i)
        bytes[i/8] |= std::uint8_t(bits[i] << (7-i%8));
    const auto end = bytes.size()-4;
    const auto crc = framing::crc32(bytes,end);
    for (int i=0; i<4; ++i)
        if (bytes[end+i]!=std::uint8_t(crc >> (8*i))) return {};
    bytes.resize(end);
    return bytes;
}

inline std::size_t readHeader(const Bits& wire, Telegram& result)
{
    result.status = TelegramStatus::badHeader;
    const auto head = checkedBlock(wire,result);
    if (head.size()!=5 || head[0]!='P' || head[1]!='B' || (head[2]&0xfe)!=0x10 ||
        !head[4] || head[4]>maxTelegramBytes) return 0;
    result.sequence = head[3];
    result.binary = (head[2]&1)!=0;
    result.declaredBytes = head[4];
    result.status = TelegramStatus::truncated;
    return telegramHeaderBits + (result.declaredBytes+4)*14;
}

inline void readBody(const Bits& wire, Telegram& result)
{
    result.status = TelegramStatus::badCrc;
    auto body = checkedBlock(Bits(wire.begin()+telegramHeaderBits,wire.end()),result);
    if (body.size()!=result.declaredBytes) return;
    result.payload = std::move(body);
    result.status = TelegramStatus::delivered;
}

} // namespace psk::telegram
