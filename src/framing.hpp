#pragma once

#include "psklab/dsp.hpp"

#include <array>
#include <stdexcept>

namespace psk::framing {

using Bytes = std::vector<std::uint8_t>;

inline std::uint32_t crc32(const Bytes& bytes, std::size_t length)
{
    std::uint32_t crc = 0xffffffff;
    for (std::size_t i = 0; i < length; ++i) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320U : 0);
        }
    }
    return ~crc;
}

inline Bits encode(const Bits& bits)
{
    if (bits.size()%4) throw std::invalid_argument("incomplete Hamming nibble");
    // Hamming(7,4), interleaved by codeword column to spread short bursts.
    const std::size_t words = bits.size() / 4;
    Bits encoded(words * 7);
    for (std::size_t i = 0; i < words; ++i) {
        const auto a = bits[4 * i];
        const auto b = bits[4 * i + 1];
        const auto c = bits[4 * i + 2];
        const auto d = bits[4 * i + 3];
        encoded[i] = a ^ b ^ d;
        encoded[words + i] = a ^ c ^ d;
        encoded[2 * words + i] = a;
        encoded[3 * words + i] = b ^ c ^ d;
        encoded[4 * words + i] = b;
        encoded[5 * words + i] = c;
        encoded[6 * words + i] = d;
    }
    return encoded;
}

inline Bits decode(const Bits& decoded, std::size_t& corrected, Bits* trace=nullptr)
{
    if (decoded.size()%7) throw std::invalid_argument("incomplete Hamming word");
    Bits bits;
    const std::size_t words = decoded.size() / 7;
    bits.reserve(words * 4);
    if (trace) trace->reserve(decoded.size());
    for (std::size_t i = 0; i < words; ++i) {
        std::array<std::uint8_t, 8> word{};
        int syndrome = 0;
        for (int b = 1; b <= 7; ++b) {
            word[b] = decoded[(b - 1) * words + i];
            if (word[b]) {
                syndrome ^= b;
            }
        }
        if (syndrome) {
            ++corrected;
            word[syndrome] ^= 1;
        }
        if (trace) trace->insert(trace->end(),word.begin()+1,word.end());
        bits.insert(bits.end(), {word[3], word[5], word[6], word[7]});
    }
    return bits;
}

} // namespace psk::framing
