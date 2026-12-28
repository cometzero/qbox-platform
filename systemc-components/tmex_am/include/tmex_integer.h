// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "tmex_v15.h"
#include <algorithm>
#include <cstdint>

namespace tmex {
namespace integer {

// Mesa panfrost/compiler/{bifrost/valhall/ISA.xml,kraid/isa-v15.xml}.
// Lane 0 is always least significant, independently of host byte order.
inline int64_t extend(uint32_t value, unsigned bits, bool sign)
{
    const int64_t range = int64_t(1) << bits;
    value &= uint32_t(range - 1);
    return sign && (value & (range >> 1)) ? int64_t(value) - range : value;
}

inline uint32_t narrow(int64_t value, unsigned bits, bool sign, bool saturate)
{
    const int64_t range = int64_t(1) << bits;
    const int64_t minimum = sign ? -(range >> 1) : 0;
    if (saturate) value = std::clamp(value, minimum, minimum + range - 1);
    return uint32_t(value) & uint32_t(range - 1);
}

inline uint32_t unpack_bytes(uint32_t value, unsigned lanes, bool sign)
{
    const uint32_t lo = uint32_t(extend(value >> (8 * (lanes & 3)), 8, sign));
    const uint32_t hi = uint32_t(extend(value >> (8 * (lanes >> 2)), 8, sign));
    return (lo & 0xffff) | (hi << 16);
}

inline bool halves(uint32_t& value, unsigned mode, bool sign)
{
    // swiz_int_m starts with the four swiz_m halfword pairs, then ten
    // byte pairs. Each pair here packs two two-bit byte indices.
    static constexpr uint8_t bytes[] = { 0, 2, 8, 10, 5, 7, 13, 15, 4, 14 };
    if (mode < 4) {
        const uint32_t low = (mode & 1) ? value >> 16 : value & 0xffff;
        value = low | ((mode & 2) ? value & 0xffff0000 : value << 16);
    } else if (mode < 14) {
        value = unpack_bytes(value, bytes[mode - 4], sign);
    } else return false;
    return true;
}

inline bool bytes(uint32_t& value, unsigned mode)
{
    // lanes_int_m: 0123, 3210, 0101, 2323, 0000, 1111, 2222, 3333,
    // 2301, 1032, 0011, 2233 (four two-bit indices per selector).
    static constexpr uint8_t lanes[] = {
        0xe4, 0x1b, 0x44, 0xee, 0x00, 0x55, 0xaa, 0xff, 0x4e, 0xb1, 0x50, 0xfa
    };
    if (mode >= sizeof(lanes)) return false;
    uint32_t result = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned index = (lanes[mode] >> (2 * i)) & 3;
        result |= ((value >> (8 * index)) & 255) << (8 * i);
    }
    value = result;
    return true;
}

inline int64_t scalar(uint32_t value, unsigned mode, bool sign)
{
    // The caller accepts widen_int_m none, h0..1, b0..3 only.
    const unsigned bits = mode < 2 ? 32 : mode < 4 ? 16 : 8;
    return extend(value >> ((mode * bits) & 31), bits, sign);
}

inline bool compare(unsigned condition, int64_t a, int64_t b)
{
    switch (condition) {
    case 0: return a == b;
    case 1: return a > b;
    case 2: return a >= b;
    case 3: return a != b;
    case 4: return a < b;
    default: return a <= b;
    }
}

// shift_bitwise_opcode2_t. Keep all shifts unsigned, including sign fill
// for negative packed lanes. Restrict every lane before combining it.
inline uint64_t shift(uint64_t word, uint64_t a, unsigned amount, uint64_t c, unsigned bits)
{
    const unsigned op = (word >> 30) & 15;
    const uint64_t mask = UINT64_MAX >> (64 - bits);
    a &= mask;
    amount &= bits - 1;
    if (op == 1 || op == 5 || op == 9) a <<= amount;
    else if (op >= 11 && (a & (uint64_t(1) << (bits - 1)))) a = ~((a ^ mask) >> amount);
    else a >>= amount;
    if (word & (1ULL << 35)) c = ~c;
    if (op == 0 || op == 1 || op == 12) a &= c;
    else if (op == 4 || op == 5 || op == 13) a |= c;
    else a ^= c;
    return ((word & (1ULL << 34)) ? ~a : a) & mask;
}

} // namespace integer

// Source reads, including any aliased destination, must finish before writeback.
template <typename Source, typename Pair>
inline bool execute_integer(v15::Op op, uint64_t word, uint32_t* r, unsigned dst,
                            unsigned registers, Source& source, Pair& pair)
{
    using v15::Op;
    if (dst >= registers || registers > 128) return false;
    const unsigned sw0 = (word >> 36) & 15, sw1 = (word >> 26) & 15;
    const unsigned condition = (word >> 33) & 7, type = (word >> 24) & 3;
    const bool saturate = word & (1ULL << 25);
    auto write = [&](uint32_t value) {
        const unsigned width = (word >> 53) & 3;
        if (!width) return false;
        const uint32_t mask = (width & 1 ? 0xffffu : 0) | (width & 2 ? 0xffff0000u : 0);
        r[dst] = (r[dst] & ~mask) | (value & mask);
        return true;
    };

    uint32_t a, b, c, d, out = 0;
    switch (op) {
    case Op::MKVEC_v2i8:
        if (!source(0, a) || !source(1, b) || !source(2, c)) return false;
        return write(((a >> (8 * (sw0 >> 2))) & 255) |
                     (((b >> (8 * (sw0 & 3))) & 255) << 8) | (c << 16));
    case Op::V2S8_TO_V2S16: case Op::V2U8_TO_V2U16:
        if (!source(0, a)) return false;
        return write(integer::unpack_bytes(a, sw0, op == Op::V2S8_TO_V2S16));
    case Op::CLZ_v2u16: case Op::CLZ_v4u8: {
        const unsigned bits = op == Op::CLZ_v2u16 ? 16 : 8;
        if ((word & (1ULL << 30)) || !source(0, a)) return false;
        if (bits == 16) integer::halves(a, (word >> 28) & 3, false);
        for (unsigned i = 0; i < 32; i += bits) {
            unsigned zeros = 0;
            while (zeros < bits && !(a & (1u << (i + bits - 1 - zeros)))) ++zeros;
            out |= zeros << i;
        }
        return write(out);
    }
    case Op::IABS_v2s16:
        if (!source(0, a) || !integer::halves(a, sw0, true)) return false;
        for (unsigned i = 0; i < 32; i += 16) {
            const auto x = integer::extend(a >> i, 16, true);
            out |= uint32_t(x < 0 ? -x : x) << i;
        }
        return write(out);
    case Op::IADD_IMM_v2i16:
        if (!source(0, a)) return false;
        b = uint32_t(word >> 8);
        return write(((a + b) & 0xffff) | ((a & 0xffff0000) + (b & 0xffff0000)));
    case Op::IADD_v2s16: case Op::IADD_v2u16: case Op::ISUB_v2s16: case Op::ISUB_v2u16:
    case Op::IMUL_v2i16: case Op::IMUL_v2s16: case Op::IMUL_v4i8: case Op::IMUL_v4s8: {
        const bool sign = op == Op::IADD_v2s16 || op == Op::ISUB_v2s16 ||
                          op == Op::IMUL_v2s16 || op == Op::IMUL_v4s8;
        const unsigned bits = op == Op::IMUL_v4i8 || op == Op::IMUL_v4s8 ? 8 : 16;
        if (!source(0, a) || !source(1, b)) return false;
        if (bits == 8) {
            if (!integer::bytes(a, sw0) || !integer::bytes(b, sw1)) return false;
        } else if (!integer::halves(a, sw0, sign) || !integer::halves(b, sw1, sign)) return false;
        for (unsigned i = 0; i < 32; i += bits) {
            const auto x = integer::extend(a >> i, bits, sign), y = integer::extend(b >> i, bits, sign);
            const auto z = op == Op::IADD_v2s16 || op == Op::IADD_v2u16 ? x + y :
                           op == Op::ISUB_v2s16 || op == Op::ISUB_v2u16 ? x - y : x * y;
            out |= integer::narrow(z, bits, sign, saturate) << i;
        }
        return write(out);
    }
    case Op::IDPADD_v4s8: case Op::IDPADD_v4u8: {
        const bool sign = op == Op::IDPADD_v4s8;
        if ((!sign && (word & (3ULL << 26))) || !source(0, a) || !source(1, b) || !source(2, c))
            return false;
        int64_t sum = integer::extend(c, 32, sign);
        for (unsigned i = 0; i < 32; i += 8)
            sum += integer::extend(a >> i, 8, sign && !(word & (1ULL << 26))) *
                   integer::extend(b >> i, 8, sign && !(word & (1ULL << 27)));
        return write(integer::narrow(sum, 32, sign, saturate));
    }
    case Op::MUX_v2i16: case Op::MUX_v4i8: {
        const unsigned bits = op == Op::MUX_v2i16 ? 16 : 8;
        const unsigned mode = (word >> 34) & 3;
        if (bits == 8 && mode == 2) return false; // No floating-point zero mode for bytes.
        if (!source(0, a) || !source(1, b) || !source(2, c)) return false;
        if (bits == 16) {
            integer::halves(a, (word >> 28) & 3, false);
            integer::halves(b, sw1 & 3, false);
            integer::halves(c, type, false);
        }
        if (mode == 3) return write((a & c) | (b & ~c));
        const uint32_t sign = 1u << (bits - 1), mask = sign * 2 - 1;
        for (unsigned i = 0; i < 32; i += bits) {
            const auto x = (c >> i) & mask;
            const bool select = mode == 0 ? (x & sign) != 0 : mode == 1 ? x == 0 : (x & ~sign) == 0;
            out |= (select ? a : b) & (mask << i);
        }
        return write(out);
    }
    case Op::CSEL_v2s16: case Op::CSEL_v2u16:
    case Op::ICMP_AND_v2s16: case Op::ICMP_OR_v2s16:
    case Op::ICMP_AND_v2u16: case Op::ICMP_OR_v2u16: {
        const bool select = op == Op::CSEL_v2s16 || op == Op::CSEL_v2u16;
        const bool sign = op == Op::CSEL_v2s16 || op == Op::ICMP_AND_v2s16 || op == Op::ICMP_OR_v2s16;
        if (condition > 5 || !source(0, a) || !source(1, b) || !source(2, c)) return false;
        if (select) {
            if (!source(3, d)) return false;
        } else if (type == 3 || !integer::halves(a, sw0, sign) || !integer::halves(b, sw1, sign))
            return false;
        for (unsigned i = 0; i < 32; i += 16) {
            const bool test = integer::compare(condition, integer::extend(a >> i, 16, sign),
                                               integer::extend(b >> i, 16, sign));
            if (select) out |= (test ? c : d) & (0xffffu << i);
            else {
                const bool prior = (c & (0xffffu << i)) != 0;
                const bool pass = (word & (1ULL << 51)) ? test && prior : test || prior;
                if (pass) out |= (type == 0 ? 1u : type == 1 ? 0x3c00u : 0xffffu) << i;
            }
        }
        return write(out);
    }
    case Op::ICMP_MULTI_u32: case Op::ICMP_MULTI_s32: {
        if ((op == Op::ICMP_MULTI_s32 && type == 3) || condition > 5 ||
            sw0 == 1 || sw0 > 7 || sw1 == 1 || sw1 > 7 ||
            !source(0, a) || !source(1, b) || !source(2, c)) return false;
        const bool sign = op == Op::ICMP_MULTI_s32;
        const auto x = integer::scalar(a, sw0, sign), y = integer::scalar(b, sw1, sign);
        // Mesa seeds a 64-bit compare with .u1 on the low words. Equal
        // high words defer to the low result even for signed comparisons.
        const bool pass = type != 3 && x == y ? c != 0 : integer::compare(condition, x, y);
        return write(!pass ? 0 : type == 1 ? 0x3f800000u : type == 2 ? UINT32_MAX : 1u);
    }
    case Op::LSHIFT_AND_v2i16: case Op::RSHIFT_AND_v2i16: case Op::ARSHIFT_AND_v2i16:
    case Op::LSHIFT_OR_v2i16: case Op::RSHIFT_OR_v2i16: case Op::ARSHIFT_OR_v2i16:
    case Op::LSHIFT_XOR_v2i16: case Op::RSHIFT_XOR_v2i16: case Op::ARSHIFT_XOR_v2i16:
    case Op::LSHIFT_AND_v4i8: case Op::RSHIFT_AND_v4i8: case Op::ARSHIFT_AND_v4i8:
    case Op::LSHIFT_OR_v4i8: case Op::RSHIFT_OR_v4i8: case Op::ARSHIFT_OR_v4i8:
    case Op::LSHIFT_XOR_v4i8: case Op::RSHIFT_XOR_v4i8: case Op::ARSHIFT_XOR_v4i8: {
        const unsigned bits = type == 1 ? 16 : 8;
        if (!source(0, a) || !source(1, b) || !source(2, c)) return false;
        if (bits == 8) {
            if (!integer::bytes(a, sw0) || !integer::bytes(b, sw1)) return false;
        } else {
            if (!integer::halves(a, sw0, ((word >> 30) & 15) >= 11)) return false;
            // shift_bitwise_i16_lanes_m selects two byte shift counts.
            if (sw1 == 0) b = integer::unpack_bytes(b, 8, false);
            else if (sw1 >= 4 && sw1 <= 7) b = integer::unpack_bytes(b, (sw1 - 4) * 5, false);
            else if (sw1 == 10 || sw1 == 11) b = integer::unpack_bytes(b, sw1 == 10 ? 4 : 14, false);
            else return false;
        }
        for (unsigned i = 0; i < 32; i += bits)
            out |= uint32_t(integer::shift(word, a >> i, b >> i, c >> i, bits)) << i;
        return write(out);
    }
    case Op::LSHIFT_AND_i64: case Op::RSHIFT_AND_i64: case Op::ARSHIFT_AND_i64:
    case Op::LSHIFT_OR_i64: case Op::RSHIFT_OR_i64: case Op::ARSHIFT_OR_i64:
    case Op::LSHIFT_XOR_i64: case Op::RSHIFT_XOR_i64: case Op::ARSHIFT_XOR_i64: {
        if ((dst & 1) || dst + 1 >= registers || type || sw1 < 4 || sw1 > 7 || !source(1, b))
            return false;
        auto wide = [&](unsigned index, uint64_t& value) {
            // Register, uniform and special FAU operands use the caller's
            // pair reader. Only accept unambiguous replicated immediates.
            const unsigned src = (word >> (8 * index)) & 255;
            if (!((word >> (48 + index)) & 1) || (src & 0xa0) != 0x80)
                return pair(index, value);
            uint32_t immediate;
            if (!source(index, immediate) || (immediate && immediate != UINT32_MAX)) return false;
            value = immediate ? UINT64_MAX : 0;
            return true;
        };
        uint64_t x, y;
        if (!sw0) {
            if (!wide(0, x)) return false;
        } else {
            if (sw0 == 1 || sw0 > 7 || !source(0, a)) return false;
            x = uint64_t(integer::scalar(a, sw0, ((word >> 30) & 15) >= 11));
        }
        if (!wide(2, y)) return false;
        const uint64_t result = integer::shift(word, x, b >> (8 * (sw1 - 4)), y, 64);
        r[dst] = uint32_t(result);
        r[dst + 1] = result >> 32;
        return true;
    }
    default: return false;
    }
}
} // namespace tmex
