// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "tmex_v15.h"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace tmex {
namespace fp {

inline uint32_t bits(float value)
{
    uint32_t raw;
    static_assert(sizeof(raw) == sizeof(value));
    std::memcpy(&raw, &value, sizeof(raw));
    return raw;
}

inline bool compare(unsigned condition, float a, float b)
{
    // Mesa compiler/kraid/ops.rs CmpOp::Total is a strict total-order
    // comparison. Unlike ordinary less-than, it distinguishes signed zeros.
    auto key = [](uint32_t x) { return x >> 31 ? ~x : x ^ 0x80000000u; };
    switch (condition) {
    case 0: return a == b;
    case 1: return a > b;
    case 2: return a >= b;
    case 3: return a != b;
    case 4: return a < b;
    case 5: return a <= b;
    case 6: return a < b || a > b;
    default: return key(bits(a)) < key(bits(b));
    }
}

// v15 Shader Program bits 18:17. Mesa selects DX11 for FP32-only flushing.
enum class Ftz { Preserve = 0, Dx11 = 1, Always = 2 };

inline uint32_t flush(uint32_t raw, bool half, fp::Ftz ftz)
{
    if (ftz == Ftz::Preserve || (half && ftz == Ftz::Dx11)) return raw;
    if (raw & (half ? 0x7c00u : 0x7f800000u)) return raw;
    return raw & (half ? 0x8000u : 0x80000000u);
}

inline bool unpack(uint32_t raw, bool half, fp::Ftz ftz, float& value)
{
    raw = flush(raw, half, ftz);
    if (!half) {
        std::memcpy(&value, &raw, sizeof(value));
        return true;
    }
#if defined(__FLT16_MANT_DIG__)
    const uint16_t h = raw;
    // Keep the signaling bit and payload for total-order comparisons. A
    // conversion through the host's _Float16 may quiet a signaling NaN.
    if ((h & 0x7c00u) == 0x7c00u) {
        const uint32_t special = ((h & 0x8000u) << 16) | 0x7f800000u | ((h & 0x3ffu) << 13);
        std::memcpy(&value, &special, sizeof(value));
        return true;
    }
    _Float16 v;
    static_assert(sizeof(h) == sizeof(v));
    std::memcpy(&v, &h, sizeof(h));
    value = float(v);
    return true;
#else
    return false;
#endif
}

inline uint32_t pack(float value, [[maybe_unused]] bool half, fp::Ftz ftz)
{
#if defined(__FLT16_MANT_DIG__)
    if (half) {
        const _Float16 v = static_cast<_Float16>(value);
        uint16_t raw;
        std::memcpy(&raw, &v, sizeof(raw));
        return flush(raw, true, ftz);
    }
#endif
    return flush(bits(value), false, ftz);
}

#if defined(__FLT16_MANT_DIG__)
// A binary16 product is exact in binary64. Near a binary16 midpoint the
// sum also fits, but directed modes must retain even a tiny lost addend.
inline float half_sum(double a, double b, unsigned mode)
{
    const double sum = a + b;
    _Float16 rounded = static_cast<_Float16>(sum);
    if (!mode || !std::isfinite(sum)) return float(rounded);
    if (sum == 0 && mode == 2 && (std::signbit(a) || std::signbit(b))) return -0.0f;
    const double delta = sum - a;
    const double residual = (a - (sum - delta)) + (b - delta);
    const double error = (sum - double(rounded)) + residual;
    if (error == 0) return float(rounded);
    const bool negative = std::signbit(sum);
    const bool away = mode == (negative ? 2u : 1u);
    const bool magnitude_too_small = std::signbit(error) == negative;
    if (away != magnitude_too_small) return float(rounded);
    uint16_t raw;
    std::memcpy(&raw, &rounded, sizeof(raw));
    raw = away ? raw + 1 : raw - 1;
    std::memcpy(&rounded, &raw, sizeof(raw));
    return float(rounded);
}
#endif

inline float modify(float value, unsigned flags)
{
    if (flags & 2) value = std::fabs(value);
    return flags & 1 ? -value : value;
}

// Mesa bifrost/Notes.txt and ISA.xml: sqrt reduction uses powers of four.
inline float fraction(float x, bool root, int& exponent)
{
    exponent = 0;
    if (!std::isfinite(x) || x == 0) return x;
    float m = std::frexp(x, &exponent);
    if (root) {
        if (exponent % 2) {
            m *= 0.5f;
            ++exponent;
        }
        exponent /= 2;
    }
    return m;
}

// Mesa Kraid OpFAddLScale and FrexpMode::Log use |m| in [0.75, 1.5).
// The add preserves non-normal inputs, including subnormals with FTZ off.
inline float log_fraction(float x, int& exponent)
{
    exponent = 0;
    if (!std::isnormal(x)) return x;
    float m = std::frexp(x, &exponent);
    if (std::fabs(m) < 0.75f) {
        m *= 2;
        --exponent;
    }
    return m;
}

inline float clamp(float value, unsigned mode)
{
    if ((mode & 1) && !(value > 0)) value = 0;
    if (mode & 2) value = std::fmin(1.0f, std::fmax(-1.0f, value));
    return value;
}

// Recover the rounding residual of a finite sum without changing the host
// thread's rounding mode. The second operand has already been log-reduced.
inline float add_log(float a, float b, unsigned round)
{
    const float sum = a + b;
    if (!round || !std::isfinite(sum)) return sum;
    if (sum == 0 && round == 2 && (std::signbit(a) || std::signbit(b))) return -0.0f;
    const float delta = sum - a;
    const float residual = (a - (sum - delta)) + (b - delta);
    if (residual > 0 && (round == 1 || (round == 3 && sum < 0)))
        return std::nextafter(sum, std::numeric_limits<float>::infinity());
    if (residual < 0 && (round == 2 || (round == 3 && sum > 0)))
        return std::nextafter(sum, -std::numeric_limits<float>::infinity());
    return sum;
}

// Public libpanthor.so nterp_softfloat.cpp sf32_fpclass compatibility
// convention. Classify the bits before a host conversion can quiet an sNaN.
inline uint32_t class_mask(uint32_t raw, bool half, unsigned modifiers)
{
    const unsigned sign = half ? 0x8000u : 0x80000000u;
    const unsigned infinity = half ? 0x7c00u : 0x7f800000u;
    const unsigned min_normal = half ? 0x400u : 0x800000u;
    const unsigned magnitude = raw & (sign - 1);
    if (magnitude > infinity) return (magnitude & (min_normal >> 1)) ? 2u : 1u;
    const bool negative = (!(modifiers & 2) && (raw & sign)) != bool(modifiers & 1);
    const unsigned category = !magnitude ? 0 : magnitude < min_normal ? 1 :
                              magnitude < infinity ? 2 : 3;
    return 1u << (negative ? 5 - category : 6 + category);
}

// Mesa Kraid fold_cases_fsincos: the index is in a biased FP32 operand.
// A zero in the table carries a sign determined by the quadrant.
inline float trig_table(uint32_t raw, bool cosine)
{
    if ((raw & 0x7f800000u) == 0x7f800000u) {
        float x;
        std::memcpy(&x, &raw, sizeof(x));
        return std::isnan(x) ? x : std::numeric_limits<float>::quiet_NaN();
    }
    if ((raw >> 23) != 127 + 19) return -0.0f;
    const unsigned index = raw & 63;
    if (index == (cosine ? 16u : 32u)) return 0.0f;
    if (index == (cosine ? 48u : 0u)) return -0.0f;
    const double angle = index * (0x1.921fb54442d18p+1 / 32.0);
    return float(cosine ? std::cos(angle) : std::sin(angle));
}

// Panfrost mali-isa-docs/Bifrost.adoc, Arc-tangent. The two instructions
// must use the same rotation. Approximate its coefficient by the nearest
// finite half-precision slope, without assuming the silicon table entries.
inline bool atan_stage(float y, float x, bool second, uint32_t& result)
{
#if defined(__FLT16_MANT_DIG__)
    x = std::fabs(x);
    y = std::fabs(y);
    int scale = 0;
    if (std::isinf(x) || std::isinf(y)) {
        scale = INT16_MIN;
        x = std::isinf(x) ? 1.0f : 0.0f;
        y = std::isinf(y) ? 1.0f : 0.0f;
    }
    const float slope = y == 0 ? 0 : x == 0 ? 65504.0f : std::fmin(65504.0f, y / x);
    const uint32_t hi = pack(slope, true, Ftz::Preserve);
    float a;
    unpack(hi, true, Ftz::Preserve, a);
    const float largest = std::fmax(x, y);
    if (largest > 0 && (largest < std::numeric_limits<float>::min() ||
                       double(largest) * (1.0 + a) > std::numeric_limits<float>::max()))
        scale = -std::ilogb(largest);
    result = second ? bits(std::atan(a)) : (hi << 16) | uint16_t(scale);
    return true;
#else
    return false;
#endif
}

// The v15 fields and reserved-zero masks follow Mesa compiler/kraid/isa-v15.xml.
// High/low table pairs use a rounded FP32 value and its residual, approximating
// the coefficients without a copy of the hardware ROM.
template <typename Source>
inline bool special(v15::Op op, uint64_t word, Source& source, fp::Ftz ftz, uint32_t& result)
{
    using v15::Op;
    auto operand = [&](unsigned i, float& value) {
        const unsigned widen = (word >> (28 - 2 * i)) & 3;
        uint32_t raw;
        if (widen == 3 || !source(i, raw)) return false;
        if (widen == 2) raw >>= 16;
        if (!unpack(raw, widen != 0, ftz, value)) return false;
        value = modify(value, word >> (38 - 2 * i));
        return true;
    };
    const unsigned mode = (word >> 30) & 3;
    float a, b, value;
    int exponent;
    uint32_t raw;
    switch (op) {
    case Op::FPCLASS_f32: case Op::FPCLASS_f16: {
        const bool half = op == Op::FPCLASS_f16;
        // Accept the pinned Mesa assembler's h11 spelling for lane 1.
        if ((word & (half ? 0x3fce00ff00ULL : 0x3ffe00ff00ULL)) || !source(0, raw)) return false;
        if (half && ((word >> 28) & 1)) raw >>= 16;
        result = class_mask(raw, half, word >> 38);
        return true;
    }
    case Op::FSIN_TABLE_u6: case Op::FCOS_TABLE_u6:
        if ((word & 0xfffe00ff00ULL) || !source(0, raw)) return false; // no offset LUT
        value = trig_table(raw, op == Op::FCOS_TABLE_u6);
        break;
    case Op::FSINCOS_OFFSET_u6:
        // Unscaled libpanthor.so sf32_fsincos_offset compatibility model.
        // The hardware offset LUT and its scaled form are not public.
        if ((word & 0xfffe00ff00ULL) || !source(0, raw) || !unpack(raw, false, ftz, a)) return false;
        value = std::isfinite(a) ? float(std::remainder(double(a), 0x1.921fb54442d18p+0))
                                 : std::numeric_limits<float>::quiet_NaN();
        break;
    case Op::FEXP_TABLE_u4: {
        if ((word & 0xfefe00ff00ULL) || !source(0, raw)) return false;
        const double entry = std::exp2(double(raw & 15) / 16.0);
        value = (word & (1ULL << 32)) ? float(entry - float(entry)) : float(entry);
        break;
    }
    case Op::FEXP_f32:
        // bi_fexp_32 supplies a signed 8.24 operand plus the unclipped
        // floating-point input scaled by 2^24 for special values.
        // The pinned Valhall assembler also permits a destination clamp.
        if ((word & 0xcf33e00000ULL) || !source(0, raw) || !operand(1, b)) return false;
        if (std::isnan(b)) value = b;
        else if (std::isinf(b) || (raw == 0x80000000u && b < -0x1p31f))
            value = std::exp2(b * 0x1p-24f);
        else value = float(std::exp2(double(int32_t(raw)) * 0x1p-24));
        value = clamp(value, mode);
        break;
    case Op::FADD_LSCALE_f32:
        if ((word & 0x0c03e00000ULL) || !operand(0, a) || !operand(1, b)) return false;
        value = clamp(add_log(a, log_fraction(b, exponent), (word >> 32) & 3), mode);
        break;
    case Op::FLOGD_f32:
        if ((word & 0x3fce00ff00ULL) || !operand(0, a)) return false;
        a = log_fraction(a, exponent);
        // bi_flog2_32 reconstructs log2(x) as FMA(d, m - 1, exponent).
        if (a == 1) value = 0x1.715476p+0f; // limit 1 / ln(2)
        else if (a == std::numeric_limits<float>::infinity()) value = a;
        else value = float(std::log2(double(a)) / (double(a) - 1.0));
        break;
    case Op::FLOG_TABLE_f32: {
        const unsigned log_mode = (word >> 31) & 3;
        const unsigned precision = (word >> 33) & 3;
        if ((word & 0x384e00ff00ULL) || log_mode > 2 || precision > 2 ||
            (!log_mode && precision) || !operand(0, a)) return false;
        // bi_lower_flog2_32 uses the same reduction factor for the reciprocal
        // and the log correction. Approximate the table at five fractional bits.
        if (!std::isnormal(a) || a < 0) return false;
        const double factor = std::round(32.0 / log_fraction(a, exponent)) / 32.0;
        const double entry = log_mode == 0 ? factor :
                             log_mode == 1 ? -std::log2(factor) : -std::log(factor);
        value = precision == 2 ? float(entry - float(entry)) : float(entry);
        break;
    }
    case Op::FATAN_ASSIST_f32:
        if ((word & 0xfffce00000ULL) || !operand(0, a) || !operand(1, b) ||
            std::isnan(a) || std::isnan(b)) return false;
        return atan_stage(a, b, (word >> 24) & 1, result);
    default: return false;
    }
    result = pack(value, false, ftz);
    return true;
}

} // namespace fp

// Functional arithmetic using the host's round-to-nearest operations. The
// estimate instructions use a reduced argument, without modeling SFU tables.
template <typename Source, typename Pair>
inline bool execute_float(v15::Op op, uint64_t word, uint32_t* r, unsigned dst,
                          unsigned registers, Source& source, Pair&, fp::Ftz ftz)
{
    using v15::Op;
    unsigned count;
    switch (op) {
    case Op::FCMP_OR_f32: case Op::FCMP_AND_f32:
    case Op::FCMP_OR_v2f16: case Op::FCMP_AND_v2f16:
        count = 3;
        break;
    case Op::CSEL_f32: case Op::CSEL_v2f16: case Op::FMA_RSCALE_f32:
        count = 4;
        break;
    case Op::LDEXP_f32: case Op::LDEXP_v2f16:
        if (((word >> 32) & 7) || ((word >> 28) & 3) == 3) return false;
        count = 2;
        break;
    case Op::FRCP_f32: case Op::FRCP_f16: case Op::FRCP_APPROX_f32:
    case Op::FRSQ_f32: case Op::FRSQ_f16: case Op::FRSQ_APPROX_f32:
    case Op::FREXPM_f32: case Op::FREXPE_f32:
        count = 1;
        break;
    default: count = 0; break;
    }

    const unsigned mask = (word >> 53) & 3;
    if (!mask || registers > 128 || dst >= registers) return false;
    const uint32_t write = (mask & 1 ? 0xffffu : 0) | (mask & 2 ? 0xffff0000u : 0);
    uint32_t result = 0;
    if (!count) {
        if (!fp::special(op, word, source, ftz, result)) return false;
        r[dst] = (r[dst] & ~write) | (result & write);
        return true;
    }
    uint32_t src[4] {};
    for (unsigned i = 0; i < count; ++i)
        if (!source(i, src[i])) return false;

    const bool cmp = count == 3;
    const bool sel = op == Op::CSEL_f32 || op == Op::CSEL_v2f16;
    const bool packed = op == Op::FCMP_OR_v2f16 || op == Op::FCMP_AND_v2f16 ||
                        op == Op::CSEL_v2f16 || op == Op::LDEXP_v2f16;
    const bool scalar16 = op == Op::FRCP_f16 || op == Op::FRSQ_f16;
    const unsigned type = (word >> 24) & 3;
    if (cmp && type == 3) return false; // u1 is reserved for integer compare chains.
    const uint32_t lane_mask = packed ? 0xffffu : UINT32_MAX;
    for (unsigned lane = 0; lane < (packed ? 2u : 1u); ++lane) {
        const unsigned shift = 16 * lane;
        auto part = [&](unsigned i) { return (src[i] >> shift) & lane_mask; };
        auto operand = [&](unsigned i, float& value) {
            uint32_t raw = part(i);
            bool half = packed;
            if (cmp || count == 1) {
                const unsigned swz = (word >> (28 - 2 * i)) & 3;
                if (packed || scalar16) {
                    half = true;
                    raw = src[i] >> (16 * ((swz >> lane) & 1));
                } else if (swz) {
                    if (swz == 3) return false;
                    half = true;
                    raw = src[i] >> (16 * (swz - 1));
                }
            }
            if (!fp::unpack(raw, half, ftz, value)) return false;
            if (!sel) value = fp::modify(value, word >> (38 - 2 * i));
            return true;
        };
        float a, b;
        if (!operand(0, a)) return false;
        if (sel || cmp) {
            if (!operand(1, b)) return false;
            const bool test = fp::compare((word >> 33) & 7, a, b);
            if (sel) {
                result |= part(test ? 2 : 3) << shift;
            } else {
                const bool both = op == Op::FCMP_AND_f32 || op == Op::FCMP_AND_v2f16;
                const bool flag = both ? test && part(2) : test || part(2);
                const uint32_t one = packed ? 0x3c00u : 0x3f800000u;
                if (flag) result |= (type == 0 ? 1u : type == 1 ? one : lane_mask) << shift;
            }
        } else if (op == Op::FMA_RSCALE_f32) {
            const unsigned mode = (word >> 32) & 7;
            float c;
            if (mode == 4 || mode == 7 || !operand(1, b) ||
                !fp::unpack(src[2], false, ftz, c)) return false;
            if (word & (1ULL << 35)) c = -c;
            const bool zero = a == 0 || b == 0;
            const float sum = mode == 5 && zero ? c :
                              mode == 6 && zero ? a + c : std::fma(a, b, c);
            float v = std::ldexp(sum, int32_t(src[3]));
            if (mode < 4) v = fp::clamp(v, mode);
            result = fp::pack(v, false, ftz);
        } else if (count == 2) {
            // ATAN_ASSIST carries the signed scale in the low half. Its
            // infinity sentinel normalizes both arguments before rotation.
            const unsigned inf = (word >> 28) & 3;
            const int exponent = packed || inf ? int16_t(part(1)) : int32_t(src[1]);
            float scaled;
            if (!std::isnan(a) && inf && exponent < -16384)
                scaled = std::copysign(std::isinf(a) ? 1.0f : 0.0f, a);
            else if (!std::isnan(a) && inf == 2 && exponent >= 16384)
                scaled = std::copysign(a == 0 ? 1.0f : std::numeric_limits<float>::infinity(), a);
            else scaled = std::ldexp(a, exponent);
            result |= fp::pack(scaled, packed, ftz) << shift;
        } else {
            int exponent;
            if (op == Op::FREXPE_f32 || op == Op::FREXPM_f32) {
                const unsigned mode = (word >> 30) & 3;
                if (mode == 3) return false;
                const float m = mode == 2 ? fp::log_fraction(a, exponent)
                                          : fp::fraction(a, mode == 1, exponent);
                if ((word >> 34) & 1) exponent = -exponent;
                result = op == Op::FREXPE_f32 ? uint32_t(exponent) : fp::bits(m);
            } else {
                const bool root = op == Op::FRSQ_f16 || op == Op::FRSQ_f32 ||
                                  op == Op::FRSQ_APPROX_f32;
                if (op == Op::FRSQ_APPROX_f32 || op == Op::FRCP_APPROX_f32)
                    a = fp::fraction(a, root, exponent);
                const float v = root ? 1.0f / std::sqrt(a) : 1.0f / a;
                // bi_lower_swizzle.c: scalar f16 SFU clears the upper half.
                result = fp::pack(v, scalar16, ftz);
            }
        }
    }
    r[dst] = (r[dst] & ~write) | (result & write);
    return true;
}

} // namespace tmex
