// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "tmex_v15.h"
#include "tmex_atomic.h"
#include "tmex_float.h"
#include "tmex_integer.h"
#include "tmex_graphics.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace tmex {

// All commands in one submission share the worker start time.
struct ClockSample {
    uint64_t cycles = 0, timestamp = 0;
};

// The instruction stream stays immutable for a dispatch. Fetch lazily so a
// branch past an unmapped page never causes a speculative DMA fault.
struct ShaderCache {
    struct Line {
        uint64_t pc = UINT64_MAX, word = 0;
        v15::Op op = v15::Op::Unknown;
    };
    // Rusticl FP16 stores span 256 instructions. Aliasing the two halves
    // re-fetches the program for every lane and stalls the M7 on DMA yields.
    std::array<Line, 256> lines {};
    std::array<uint64_t, 256> uniforms {};
    std::array<bool, 256> valid {};
    uint64_t srt = 0; // SR0/SR1, table count in the low six bits.
    GraphicsState* graphics = nullptr;
    image::DescriptorCache images;
    ClockSample clock;
    uint64_t wls = 0, tls = 0, stack_size = 0;
    unsigned remaining = 1u << 27; // Bound total execution across all work-items.
    unsigned yield_at = 0, slice_end = 0;
    const bool* park = nullptr;

    static constexpr unsigned slice_size = 1u << 17;

    void start_slice(const bool* request, unsigned budget = slice_size)
    {
        park = request;
        slice_end = remaining - std::min(remaining, budget);
    }

    void start_lane()
    {
        yield_at = std::max(slice_end, remaining - std::min(remaining, 512u));
    }
};

struct ShaderThread {
    uint32_t regs[128];
    uint64_t resume = 0;
    unsigned steps = 0;
    uint64_t collective = 0;
    uint32_t operand = 0, lane = 0;
    bool interrupted = false;

    void save(const uint32_t* r, uint64_t pc, unsigned issued)
    {
        std::memcpy(regs, r, sizeof(regs));
        resume = pc;
        steps = issued;
    }

    // Valhall warps have 16 lanes. Exchange the inputs only after every
    // active lane has reached the same instruction, including partial warps.
    static void exchange(ShaderThread* warp, unsigned count)
    {
        const uint64_t word = warp->collective;
        const unsigned width = 2u << ((word >> 36) & 3);
        const unsigned dst = (word >> 40) & 255;
        const bool ballot = v15::decode(word) == v15::Op::WMASK;
        static constexpr uint32_t inactive[] = {
            0, UINT32_MAX, 1, 0x10001, 0x80000000, 0x7fffffff, 0x80008000, 0x7fff7fff,
            0x80808080, 0x7f7f7f7f, 0x3f800000, 0x3c003c00, 0xff800000, 0x7f800000,
            0xfc00fc00, 0x7c007c00
        };
        for (unsigned start = 0; start < count; start += width) {
            const unsigned n = std::min(width, count - start);
            unsigned mask = 0;
            if (ballot)
                for (unsigned i = 0; i < n; ++i)
                    if (warp[start + i].operand) mask |= 1u << i;
            for (unsigned i = 0; i < n; ++i) {
                auto& t = warp[start + i];
                const unsigned index = t.lane ^ ((word >> 32) & 1 ? i : 0);
                t.regs[dst] = ballot ? mask : index < n ? warp[start + index].operand
                                                        : inactive[(word >> 22) & 15];
            }
        }
    }
};

// Valhall v15 compute subset. Encodings follow Mesa's
// panfrost/compiler/bifrost/valhall/ISA.xml and bi_preload_reg().
template <typename Memory>
inline bool run_shader(Memory& transfer, size_t size, uint64_t code, uint64_t fau, unsigned fau_count,
                       uint32_t x, uint32_t y, uint32_t z, unsigned preload, unsigned registers,
                       unsigned wx, unsigned wy, unsigned wz, fp::Ftz ftz, ShaderCache& cache,
                       ShaderThread* thread = nullptr)
{
    if (size < 8 || (code & 7) || (fau & 7) || fau > size || fau_count > (size - fau) / 8 ||
        (preload & ~0xffu) || !registers || registers > 128 || !wx || !wy || !wz)
        return false;

    unsigned step = 0;
    uint32_t r[128];
    if (thread && (thread->resume || thread->interrupted)) {
        code = thread->resume;
        step = thread->steps;
        std::memcpy(r, thread->regs, sizeof(r));
        thread->resume = 0;
        thread->collective = 0;
        thread->interrupted = false;
    } else {
        // v15 packs local X/Y in r4. r0..2 and r5..7 hold global and group IDs.
        const uint32_t ids[] = { x, y, z, z % wz, (x % wx) | ((y % wy) << 16), x / wx, y / wy, z / wz };
        std::memset(r, 0, sizeof(r));
        for (unsigned i = 0; i < 8; ++i)
            if (preload & (1u << i)) r[i] = cache.graphics ? cache.graphics->preload[i] : ids[i];
    }

    auto uniform = [&](unsigned index, uint64_t& value) {
        if (index >= fau_count || index >= cache.uniforms.size()) return false;
        if (!cache.valid[index]) {
            if (!transfer(fau + index * 8, &cache.uniforms[index], 8, false, false)) return false;
            cache.valid[index] = true;
        }
        value = cache.uniforms[index];
        return true;
    };
    for (; step < 32768 && cache.remaining && code <= size - 8; ++step) {
        // Retire the entire previous instruction, including atomic DMA, before parking.
        if (thread && (cache.remaining == cache.yield_at || (cache.park && *cache.park))) {
            thread->save(r, code, step);
            thread->interrupted = true;
            return true;
        }
        --cache.remaining;
        auto& line = cache.lines[(code >> 3) % cache.lines.size()];
        if (line.pc != code) {
            if (!transfer(code, &line.word, sizeof(line.word), false, true)) return false;
            line.pc = code;
            line.op = v15::decode(line.word);
        }
        code += 8;
        using v15::Op;
        const uint64_t word = line.word;
        const Op op = line.op;
        const unsigned flow = (word >> 58) & 15;
        const unsigned page = word >> 62;
        const unsigned src_flags = (word >> 48) & 15;
        const unsigned dst = (word >> 40) & 0xff;
        const uint64_t fields = word & 0xffffffffffULL;
        const bool fragment_wait = cache.graphics && (flow == 12 || flow == 13);
        if (op == Op::Unknown || (flow > 10 && flow != 15 && !fragment_wait) ||
            dst >= registers) return false;

        // Each source has a low byte and a high bit in bits 48..51.
        auto special = [&](unsigned src, uint64_t& value) {
            if (page == 3 && src == 0xe2) {
                value = ((z % wz * wy + y % wy) * wx + x % wx) & 15;
                return true;
            }
            if (page == 3 && src == 0xe8 && cache.graphics && cache.graphics->shader_output) {
                value = cache.graphics->shader_output;
                return true;
            }
            if (cache.graphics && page == 0 && src == 0xea) {
                value = cache.graphics->atest_datum();
                return true;
            }
            if (cache.graphics && page == 0 && (src & 0xfe) == 0xec && cache.graphics->sample_positions) {
                value = cache.graphics->sample_positions;
                return true;
            }
            if (cache.graphics && page == 0 && src >= 0xf0) {
                value = cache.graphics->target[(src - 0xf0) / 2].blend;
                return true;
            }
            if (page != 1) return false;
            switch (src & 0xfe) {
            case 0xe2:
                if (!cache.tls) return false;
                value = cache.tls + ((z % wz * wy + y % wy) * wx + x % wx) * cache.stack_size;
                return true;
            case 0xe6: value = cache.wls; return value != 0;
            case 0xee: value = cache.srt & ~63ULL; return value != 0;
            default: return false;
            }
        };
        auto source = [&](unsigned index, uint32_t& value) {
            unsigned src = (word >> (8 * index)) & 0xff;
            if (!(src_flags & (1u << index))) {
                src &= 0x7f; // The discard hint does not change the register value.
                if (src >= registers) return false;
                value = r[src];
            } else if (src & 128) {
                if (src & 32) {
                    uint64_t data;
                    if (!special(src, data)) return false;
                    value = data >> ((src & 1) * 32);
                } else value = v15::immediates[src & 31];
            } else {
                src += page * 128;
                uint64_t data;
                if (!uniform(src / 2, data)) return false;
                value = data >> ((src & 1) * 32);
            }
            return true;
        };
        auto pair = [&](unsigned index, uint64_t& value) {
            const unsigned src = (word >> (8 * index)) & 255;
            const unsigned reg = src & 127;
            if (reg & 1) return false;
            if (src_flags & (1u << index)) {
                if ((src & 0xe0) == 0xe0) return special(src, value);
                return !(src & 128) && uniform(reg / 2 + page * 64, value);
            }
            if (reg + 1 >= registers) return false;
            value = r[reg] | (uint64_t(r[reg + 1]) << 32);
            return true;
        };
        auto widen = [](uint32_t& value, unsigned mode, bool sign) {
            if (!mode) return true;
            if (mode < 2 || mode > 7) return false;
            const unsigned bits = mode < 4 ? 16 : 8;
            value = (value >> (bits * (mode % (32 / bits)))) & ((1u << bits) - 1);
            if (sign && (value & (1u << (bits - 1)))) value |= UINT32_MAX << bits;
            return true;
        };
        auto compare = [](unsigned cond, uint32_t a, uint32_t b) {
            switch (cond) {
            case 0: return a == b;
            case 1: return a > b;
            case 2: return a >= b;
            case 3: return a != b;
            case 4: return a < b;
            default: return a <= b;
            }
        };
        uint32_t a, b, c = 0;
        switch (op) {
        case Op::MOV_i32:
            if (!source(0, r[dst])) return false;
            break;
        case Op::U16_TO_U32: case Op::S16_TO_S32:
        case Op::U8_TO_U32: case Op::S8_TO_S32: {
            const bool half = op == Op::U16_TO_U32 || op == Op::S16_TO_S32;
            const unsigned lane = (word >> 28) & 3;
            if ((half && lane > 1) || !source(0, a) ||
                !widen(a, (half ? 2 : 4) + lane, op == Op::S16_TO_S32 || op == Op::S8_TO_S32))
                return false;
            r[dst] = a;
            break;
        }
        case Op::IABS_s32:
            if (!source(0, a) || !widen(a, fields >> 36, true)) return false;
            r[dst] = int32_t(a) < 0 ? 0u - a : a;
            break;
        case Op::CLZ_u32: case Op::POPCOUNT_i32: case Op::BITREV_i32:
            if (!source(0, a)) return false;
            if (op == Op::CLZ_u32) r[dst] = a ? __builtin_clz(a) : 32;
            else if (op == Op::POPCOUNT_i32) r[dst] = __builtin_popcount(a);
            else {
                r[dst] = 0;
                for (unsigned bit = 0; bit < 32; ++bit, a >>= 1)
                    r[dst] = (r[dst] << 1) | (a & 1);
            }
            break;
        case Op::IADD_IMM_i32:
            if (!source(0, a)) return false;
            r[dst] = a + uint32_t(fields >> 8);
            break;
        case Op::IADD_u32: case Op::IADD_s32: case Op::ISUB_u32: case Op::ISUB_s32:
        case Op::IMUL_i32: case Op::IMUL_s32: case Op::IMULD_u64: {
            const bool sign = word & (1ULL << 51);
            if ((fields & (1u << 25)) || !source(0, a) || !source(1, b) ||
                !widen(a, fields >> 36, sign) || !widen(b, (fields >> 26) & 15, sign)) return false;
            if (op == Op::IMULD_u64) {
                if ((dst & 1) || dst + 1 >= registers) return false;
                const uint64_t product = uint64_t(a) * b;
                r[dst] = uint32_t(product);
                r[dst + 1] = product >> 32;
            } else if (op == Op::IMUL_i32 || op == Op::IMUL_s32) r[dst] = a * b;
            else if (op == Op::ISUB_u32 || op == Op::ISUB_s32) r[dst] = a - b;
            else r[dst] = a + b;
            break;
        }
        case Op::LSHIFT_AND_i32: case Op::RSHIFT_AND_i32: case Op::ARSHIFT_AND_i32:
        case Op::LSHIFT_OR_i32: case Op::RSHIFT_OR_i32: case Op::ARSHIFT_OR_i32:
        case Op::LSHIFT_XOR_i32: case Op::RSHIFT_XOR_i32: case Op::ARSHIFT_XOR_i32: {
            if (!source(0, a) || !source(1, b) || !source(2, c)) return false;
            const bool arithmetic = op == Op::ARSHIFT_AND_i32 || op == Op::ARSHIFT_OR_i32 ||
                                    op == Op::ARSHIFT_XOR_i32;
            if (!widen(a, fields >> 36, arithmetic)) return false;
            const unsigned shift = (b >> (8 * ((word >> 26) & 3))) & 31;
            if (op == Op::LSHIFT_AND_i32 || op == Op::LSHIFT_OR_i32 || op == Op::LSHIFT_XOR_i32)
                a <<= shift;
            else if (op == Op::RSHIFT_AND_i32 || op == Op::RSHIFT_OR_i32 || op == Op::RSHIFT_XOR_i32)
                a >>= shift;
            else a = uint32_t(int32_t(a) >> shift);
            if (word & (1ULL << 35)) c = ~c;
            if (op == Op::LSHIFT_AND_i32 || op == Op::RSHIFT_AND_i32 || op == Op::ARSHIFT_AND_i32)
                a &= c;
            else if (op == Op::LSHIFT_OR_i32 || op == Op::RSHIFT_OR_i32 || op == Op::ARSHIFT_OR_i32)
                a |= c;
            else a ^= c;
            r[dst] = (word & (1ULL << 34)) ? ~a : a;
            break;
        }
        case Op::IADD_u64: case Op::IADD_s64: case Op::ISUB_u64: case Op::ISUB_s64:
        case Op::SHADDX_s64: case Op::SHADDX_u64: case Op::SEG_ADD_u64: {
            // Only the unsigned add form without preserve_null.
            if (op == Op::SEG_ADD_u64 && (fields & 0xffc3e00000ULL)) return false;
            uint64_t lhs, rhs;
            const bool sign = word & (1ULL << 51);
            if ((dst & 1) || dst + 1 >= registers || !pair(0, lhs) || (fields & (1u << 25))) return false;
            const unsigned mode = (fields >> 26) & 15;
            if (mode) {
                if (!source(1, b) || (mode != 8 && !widen(b, mode, sign))) return false;
                rhs = sign ? uint64_t(int64_t(int32_t(b))) : b;
            } else if (!pair(1, rhs)) return false;
            if (op == Op::SHADDX_s64 || op == Op::SHADDX_u64) rhs <<= (word >> 21) & 7;
            const uint64_t result = (op == Op::ISUB_s64 || op == Op::ISUB_u64) ? lhs - rhs : lhs + rhs;
            r[dst] = uint32_t(result);
            r[dst + 1] = result >> 32;
            break;
        }
        case Op::ICMP_OR_u32: case Op::ICMP_OR_s32: case Op::ICMP_AND_u32: case Op::ICMP_AND_s32: {
            const unsigned cond = (word >> 33) & 7, type = (word >> 24) & 3;
            const uint32_t sign = fields & 0x80000000u;
            if (cond > 5 || type == 3 || !source(0, a) || !source(1, b) || !source(2, c) ||
                !widen(a, fields >> 36, sign) || !widen(b, (fields >> 26) & 15, sign)) return false;
            const bool result = compare(cond, a ^ sign, b ^ sign);
            const bool combined = (word & (1ULL << 51)) ? result && c : result || c;
            r[dst] = combined ? (type == 0 ? 1u : type == 1 ? 0x3f800000u : UINT32_MAX) : 0;
            break;
        }
        case Op::CSEL_s32: case Op::CSEL_u32: {
            const unsigned cond = (word >> 33) & 7;
            const uint32_t sign = op == Op::CSEL_s32 ? 0x80000000u : 0;
            if (cond > 5 || !source(0, a) || !source(1, b) ||
                !source(compare(cond, a ^ sign, b ^ sign) ? 2 : 3, r[dst])) return false;
            break;
        }
        case Op::MUX_i32:
            if (!source(0, a) || !source(1, b) || !source(2, c)) return false;
            switch ((word >> 34) & 3) {
            case 0: r[dst] = int32_t(c) < 0 ? a : b; break;
            case 1: r[dst] = !c ? a : b; break;
            case 2: r[dst] = !(c << 1) ? a : b; break;
            case 3: r[dst] = (a & c) | (b & ~c); break;
            }
            break;
        case Op::BRANCHZI:
        case Op::BRANCHZ: {
            const unsigned lane = fields >> 37;
            if (dst || lane > 2 || (fields & (1ULL << 35)) || !source(0, a)) return false;
            // Kraid v15 JUMP encodes only absolute indirect targets.
            if (op == Op::BRANCHZI && ((fields & 0x7ffe00000ULL) != 0x80000000 ||
                                       (src_flags & 4) || !source(1, b))) return false;
            if (lane) a = (a >> ((lane - 1) * 16)) & 0xffff;
            if ((!a) == bool(fields & (1ULL << 36))) {
                if (op == Op::BRANCHZI) {
                    // panvk_vX_blend.c places both shaders in one 4 GiB region.
                    const uint64_t target = ((code - 8) & ~0xffffffffULL) | b;
                    if ((b & 7) || target > size - 8) return false;
                    code = target;
                    break;
                }
                const int64_t offset = int64_t(((fields >> 8) & 0x7ffffff) ^ 0x4000000) - 0x4000000;
                const int64_t target = int64_t(code) + offset * 8;
                if (target < 0 || uint64_t(target) > size - 8) return false;
                code = uint64_t(target);
            }
            break;
        }
        case Op::S32_TO_F32: case Op::U32_TO_F32: {
            const bool sign = op == Op::S32_TO_F32;
            if (!source(0, a) || !widen(a, fields >> 36, sign)) return false;
            const double integer = sign ? double(int32_t(a)) : double(a);
            float result = float(integer);
            const unsigned mode = (fields >> 32) & 3;
            if (result < integer && (mode == 1 || (mode == 3 && integer < 0)))
                result = std::nextafter(result, INFINITY);
            if (result > integer && (mode == 2 || (mode == 3 && integer > 0)))
                result = std::nextafter(result, -INFINITY);
            std::memcpy(&r[dst], &result, sizeof(result));
            break;
        }
        case Op::FROUND_f32: case Op::F32_TO_S32: case Op::F32_TO_U32: {
            if (!source(0, a) || (fields & (15u << 26))) return false;
            a = fp::flush(a, false, ftz);
            if (fields & (1ULL << 39)) a &= 0x7fffffffu;
            if (fields & (1ULL << 38)) a ^= 0x80000000u;
            float value;
            std::memcpy(&value, &a, sizeof(value));
            switch ((fields >> 32) & 3) {
            case 0: value = std::nearbyint(value); break;
            case 1: value = std::ceil(value); break;
            case 2: value = std::floor(value); break;
            case 3: value = std::trunc(value); break;
            }
            if (op == Op::FROUND_f32) std::memcpy(&r[dst], &value, sizeof(value));
            else if (std::isnan(value)) r[dst] = 0;
            else if (op == Op::F32_TO_U32)
                r[dst] = value <= 0 ? 0 : value >= 0x1p32f ? UINT32_MAX : uint32_t(value);
            else
                r[dst] = value <= -0x1p31f ? 0x80000000u : value >= 0x1p31f ? 0x7fffffffu : uint32_t(int32_t(value));
            break;
        }
        case Op::MKVEC_v2i16:
            if (!source(0, a) || !source(1, b)) return false;
            r[dst] = ((a >> (16 * ((word >> 28) & 1))) & 0xffffu) |
                     ((b >> (16 * ((word >> 26) & 1))) << 16);
            break;
        case Op::FLUSH_f32: case Op::FLUSH_v2f16: {
            const bool half = op == Op::FLUSH_v2f16;
            const unsigned swz = (word >> 28) & 3, nan = (word >> 30) & 3;
            const unsigned mask = (word >> 53) & 3;
            if ((!half && swz) || !mask || nan == 3 || !source(0, a)) return false;
            const uint32_t sign = half ? 0x8000 : 0x80000000u;
            const uint32_t inf = half ? 0x7c00 : 0x7f800000;
            const uint32_t quiet = half ? 0x200 : 0x400000;
            uint32_t result = 0;
            for (unsigned i = 0; i < (half ? 2u : 1u); ++i) {
                uint32_t v = half ? (a >> (16 * ((swz >> i) & 1))) & 0xffff : a;
                if (word & (1ULL << 39)) v &= ~sign;
                if (word & (1ULL << 38)) v ^= sign;
                const uint32_t magnitude = v & ~sign;
                if (magnitude > inf) {
                    if (nan == 1) v = 0;
                    if (nan == 2) v |= quiet;
                } else if (magnitude == inf && (word & (1ULL << 33))) --v;
                else if (!(magnitude & inf) && (word & (1ULL << 32))) v &= sign;
                result |= v << (16 * i);
            }
            const uint32_t bits = mask == 3 ? UINT32_MAX : mask == 2 ? 0xffff0000 : 0xffff;
            r[dst] = (r[dst] & ~bits) | (result & bits);
            break;
        }
        case Op::F16_TO_F32:
        case Op::FMA_v2f16: case Op::FADD_v2f16: case Op::FMIN_v2f16: case Op::FMAX_v2f16:
        case Op::FADD_IMM_v2f16:
        case Op::FMA_f32: case Op::FADD_f32: case Op::FMIN_f32: case Op::FMAX_f32:
        case Op::FADD_IMM_f32: {
            const bool convert = op == Op::F16_TO_F32;
            const bool packed = op == Op::FMA_v2f16 || op == Op::FADD_v2f16 ||
                                op == Op::FMIN_v2f16 || op == Op::FMAX_v2f16 || op == Op::FADD_IMM_v2f16;
            const bool imm = op == Op::FADD_IMM_f32 || op == Op::FADD_IMM_v2f16;
            const bool fma = op == Op::FMA_f32 || op == Op::FMA_v2f16;
            const unsigned round = (fields >> 32) & 3;
            const unsigned mask = (word >> 53) & 3;
            // A scalar FADD/FMA writing h0 or h1 rounds directly to binary16.
            const bool narrow = mask != 3 && (op == Op::FADD_f32 || op == Op::FMA_f32);
            const bool half_add = narrow || op == Op::FMA_v2f16 || op == Op::FADD_v2f16;
            if (!mask || !source(0, a)) return false;
            if (imm) b = uint32_t(fields >> 8);
            else if (!convert && ((round && !half_add) || !source(1, b) ||
                                  (fma && !source(2, c)))) return false;
            auto operand = [&](uint32_t bits, unsigned index, unsigned lane, float& value) {
                const unsigned sel = (fields >> (28 - index * 2)) & 3;
                const bool half = packed || convert || (!imm && sel);
                if (half) {
                    if (!packed && !convert && sel == 3) return false;
                    const unsigned part = packed ? (imm ? lane : (sel >> lane) & 1)
                                                 : convert ? sel & 1 : sel - 1;
                    bits = (bits >> (16 * part)) & 0xffff;
                }
                if (!fp::unpack(bits, half, ftz, value)) return false;
                // Bit 38 selects the FMA type instead of negating its first source.
                if (!imm) value = fp::modify(value, (word >> (38 - 2 * index)) &
                                                   (fma && !index ? 2u : 3u));
                return true;
            };
            for (unsigned lane = 0; lane < (packed ? 2u : 1u); ++lane) {
                if (packed && !(mask & (1u << lane))) continue;
                float fa, fb = 0, fc = 0;
                if (!operand(a, 0, lane, fa) || (!convert && !operand(b, 1, lane, fb)) ||
                    (fma && !operand(c, 2, lane, fc))) return false;
                float result;
#if defined(__FLT16_MANT_DIG__)
                if (half_add)
                    result = fma ? fp::half_sum(double(fa) * fb, fc, round)
                                 : fp::half_sum(fa, fb, round);
                else
#endif
                    result = convert ? fa : fma ? std::fma(fa, fb, fc)
                        : (op == Op::FMIN_f32 || op == Op::FMIN_v2f16) ? std::fmin(fa, fb)
                        : (op == Op::FMAX_f32 || op == Op::FMAX_v2f16) ? std::fmax(fa, fb) : fa + fb;
                if (!imm) result = fp::clamp(result, (word >> 30) & 3);
                const uint32_t raw = fp::pack(result, packed || narrow, ftz);
                if (packed || narrow) {
                    const unsigned shift = (packed ? lane : mask - 1) * 16;
                    r[dst] = (r[dst] & ~(0xffffu << shift)) | (raw << shift);
                } else r[dst] = raw;
            }
            break;
        }
        case Op::LD_PKA_i8: case Op::LD_PKA_i16: case Op::LD_PKA_i24: case Op::LD_PKA_i32:
        case Op::LD_PKA_i48: case Op::LD_PKA_i64: case Op::LD_PKA_i96: case Op::LD_PKA_i128:
        case Op::LEA_PKA:
        case Op::LOAD_i8: case Op::LOAD_i16: case Op::LOAD_i24: case Op::LOAD_i32:
        case Op::LOAD_i48: case Op::LOAD_i64: case Op::LOAD_i96: case Op::LOAD_i128:
        case Op::STORE_i8: case Op::STORE_i16: case Op::STORE_i24: case Op::STORE_i32:
        case Op::STORE_i48: case Op::STORE_i64: case Op::STORE_i96: case Op::STORE_i128: {
            const bool write = op >= Op::STORE_i8 && op <= Op::STORE_i128;
            const unsigned bytes = (fields >> 32) & 7;
            const unsigned n = bytes == 1 ? 1 + ((fields >> 35) & 3) :
                               bytes == 2 ? 6 + ((fields >> 34) & 2) : bytes * 4;
            uint64_t addr;
            if (dst + (n + 3) / 4 > registers) return false;
            if (op == Op::LEA_PKA || (op >= Op::LD_PKA_i8 && op <= Op::LD_PKA_i128)) {
                // Mesa pan_res_handle(), v15 Resource and simple Buffer descriptors.
                if (!source(0, a) || !source(1, b)) return false;
                const unsigned table = b >> 24;
                const unsigned index = b & 0xffffff;
                if (table == 62) {
                    // Mesa pan_nir_load_va_desc uses a byte offset into the table itself.
                    if (op == Op::LEA_PKA ||
                        !image::resource(transfer, size, cache.srt, index, a, n, addr, &cache.images)) return false;
                } else {
                    uint64_t desc, buffer[4];
                    if (!image::resource(transfer, size, cache.srt, table, uint64_t(index) * 32,
                                         sizeof(buffer), desc, &cache.images) ||
                        !transfer(desc, buffer, sizeof(buffer), false, false) ||
                        uint32_t(buffer[0]) != 0x19 || a > (buffer[0] >> 32) ||
                        buffer[1] > size || a > size - buffer[1]) return false;
                    addr = buffer[1] + a;
                    if (op == Op::LEA_PKA) {
                        if ((dst & 1) || dst + 1 >= registers) return false;
                        r[dst] = uint32_t(addr);
                        r[dst + 1] = addr >> 32;
                        break;
                    }
                    if (n > (buffer[0] >> 32) - a) return false;
                }
            } else {
                uint64_t base;
                if (!pair(0, base) || base > size) return false;
                const int offset = int(((word >> 8) & 0xffff) ^ 0x8000) - 0x8000;
                addr = base + offset;
            }
            if (n > size || addr > size - n) return false;
            if (!transfer(addr, &r[dst], n, write, false)) return false;
            break;
        }
        case Op::LD_GCLK_U64: {
            const unsigned counter = (word >> 8) & 7;
            if (dst + 1 >= registers || counter < 6 || page || src_flags != 13 ||
                (fields & 0xf83ffff8ffULL) != 0xc0 || ((word >> 30) & 3) == 3) return false;
            const uint64_t ticks = counter == 6 ? cache.clock.cycles : cache.clock.timestamp;
            r[dst] = uint32_t(ticks);
            r[dst + 1] = ticks >> 32;
            break;
        }
        case Op::WMASK: case Op::CLPER_i32: case Op::BARRIER:
            if (!thread || cache.graphics || code > size - 8) return false;
            if (op == Op::BARRIER) {
                // v15 mandates a null source, no staging registers and slot7.wait.
                if (word != 0x273d0080c00000c0ULL) return false;
            } else {
                if ((word >> 36 & 15) > 3 || ((word >> 53) & 3) != 3 || flow == 15 ||
                    !source(0, thread->operand)) return false;
                if (op == Op::CLPER_i32) {
                    if ((word >> 32 & 15) > 1 || !source(1, b)) return false; // direct and XOR
                    thread->lane = (b >> (8 * ((word >> 28) & 3))) & 255;
                }
                thread->collective = word;
            }
            thread->save(r, code, step + 1);
            return true;
        case Op::NOP:
            break;
        default:
            if (execute_integer(op, word, r, dst, registers, source, pair) ||
                execute_float(op, word, r, dst, registers, source, pair, ftz) ||
                execute_atomic(op, word, r, dst, registers, source, pair, transfer, size) ||
                execute_image(op, word, r, dst, registers, source, pair, transfer, size, cache.srt, ftz, &cache.images) ||
                execute_graphics(op, word, r, dst, registers, source, pair, transfer, size,
                                 cache.srt, cache.graphics, ftz, &code)) break;
            return false;
        }
        if (flow == 15 || (cache.graphics && cache.graphics->discarded)) return true;
    }
    return false; // Missing END or instruction budget exhausted.
}

} // namespace tmex
