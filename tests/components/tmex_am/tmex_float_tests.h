// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <cstring>
#include <gtest/gtest.h>
#include <tmex_shader.h>

namespace {

// Instruction words assembled with Mesa panfrost/compiler/bifrost/valhall/asm.py
// parse_asm(line, 15). Sources and destination may alias.
class TmexFloat : public ::testing::Test
{
protected:
    uint32_t r[8] {};

    float value() const
    {
        float f;
        std::memcpy(&f, &r[4], sizeof(f));
        return f;
    }

    bool run(uint64_t word, tmex::fp::Ftz ftz = tmex::fp::Ftz::Preserve)
    {
        auto source = [&](unsigned i, uint32_t& raw) {
            unsigned reg = (word >> (8 * i)) & 127;
            if (reg >= 8 || ((word >> (48 + i)) & 1)) return false;
            raw = r[reg];
            return true;
        };
        return tmex::execute_float(tmex::v15::decode(word), word, r, (word >> 40) & 255,
                                   8, source, source, ftz);
    }
};

TEST_F(TmexFloat, CompareAndAccumulate)
{
    const uint64_t cmp = 0x01e0040102020100ULL; // FCMP_OR.f32.eq.m1
    r[0] = 0x3f800000u; // 1
    r[1] = 0x40000000u; // 2
    const bool less[] = { false, false, false, true, true, true, true, true };
    for (unsigned cond = 0; cond < 8; ++cond) {
        ASSERT_TRUE(run(cmp | (uint64_t(cond) << 33)));
        EXPECT_EQ(r[4], less[cond] ? UINT32_MAX : 0);
    }
    ASSERT_TRUE(run(0x01e004cb01020100ULL)); // le.f1 -abs(a), b
    EXPECT_EQ(r[4], 0x3f800000u);
    r[2] = 1;
    ASSERT_TRUE(run(cmp));
    EXPECT_EQ(r[4], UINT32_MAX);
    ASSERT_TRUE(run(0x01e8040102020100ULL)); // FCMP_AND.f32.eq.m1
    EXPECT_EQ(r[4], 0u);
    r[0] = r[1];
    ASSERT_TRUE(run(0x01e8040102020100ULL));
    EXPECT_EQ(r[4], UINT32_MAX);
}

TEST_F(TmexFloat, OrderedAndUnordered)
{
    r[0] = 0x7fc00000; // Quiet NaN
    ASSERT_TRUE(run(0x01e0040700020100ULL)); // ne.i1
    EXPECT_EQ(r[4], 1u);
    ASSERT_TRUE(run(0x01e0040d00020100ULL)); // gtlt.i1
    EXPECT_EQ(r[4], 0u);
    r[0] = 0x80000000;
    ASSERT_TRUE(run(0x01e0040f02020100ULL)); // total.m1, -0 precedes +0
    EXPECT_EQ(r[4], UINT32_MAX);
    ASSERT_TRUE(run(0x01e0040902020100ULL)); // lt.m1, -0 == +0
    EXPECT_EQ(r[4], 0u);
    r[0] = 1; // Smallest positive subnormal
    ASSERT_TRUE(run(0x01e0040302020100ULL));
    EXPECT_EQ(r[4], UINT32_MAX);
    ASSERT_TRUE(run(0x01e0040302020100ULL, tmex::fp::Ftz::Always));
    EXPECT_EQ(r[4], 0u);
}

TEST_F(TmexFloat, SelectRawBits)
{
    r[0] = 0x3f800000;
    r[1] = 0x40000000;
    r[2] = 0x7f801234; // Preserve payload even when signaling.
    r[3] = 0x80000000;
    ASSERT_TRUE(run(0x0270048203020100ULL)); // CSEL.f32.gt
    EXPECT_EQ(r[4], r[3]);
    r[0] = 0x40400000;
    ASSERT_TRUE(run(0x0270048203020100ULL));
    EXPECT_EQ(r[4], r[2]);
    ASSERT_TRUE(run(0x0270008203020100ULL)); // Alias comparison source 0.
    EXPECT_EQ(r[0], r[2]);
}

#if defined(__FLT16_MANT_DIG__)
TEST(TmexV15, PackedHalfArithmetic)
{
    // FMA.v2f16 r3, r0.h01, r1.h01, r2.h01 followed by a yield.
    constexpr uint64_t fma = 0x016003402a020100ULL;
    auto check = [](uint64_t op, uint32_t a, uint32_t b, uint32_t c, uint32_t expected,
                    tmex::fp::Ftz ftz = tmex::fp::Ftz::Preserve) {
        const uint64_t code[] = {0, op, 0x273d0080c00000c0ULL, 0};
        auto fetch = [&](uint64_t addr, void* out, size_t len, bool store, bool) {
            if (store || addr > sizeof(code) || len > sizeof(code) - addr) return false;
            std::memcpy(out, reinterpret_cast<const char*>(code) + addr, len);
            return true;
        };
        tmex::ShaderCache cache;
        tmex::ShaderThread thread {};
        thread.resume = 8;
        thread.regs[0] = a;
        thread.regs[1] = b;
        thread.regs[2] = c;
        thread.regs[3] = 0xfacebeef;
        ASSERT_TRUE(tmex::run_shader(fetch, sizeof(code), 8, 0, 0, 0, 0, 0, 0, 32,
                                     1, 1, 1, ftz, cache, &thread));
        ASSERT_EQ(thread.resume, 24u);
        EXPECT_EQ(thread.regs[3], expected);
    };
    // Mesa lowers SPIR-V half-to-short rounding through FADD.f32.h0.
    check(0x00b203100000c080ULL, 0x44c7e000, 0, 0, 0xface663f);
    check(0x00d203100000c080ULL, 0xc5fc0000, 0, 0, 0xefe0beef);
    // vstore_half_rtz uses FADD.f32 with -0.0 and a half destination.
    check(0x00b203130000c081ULL, 0, 0x3f801fff, 0, 0xface3c00);
    check(0x00d203130000c081ULL, 0, 0xff7fffff, 0, 0xfbffbeef);
    check(0x00b203130000c081ULL, 0, 0x80000000, 0, 0xface8000);
    check(0x00b203110000c081ULL, 0, 0x3f800001, 0, 0xface3c01); // RTP
    check(0x00d203120000c081ULL, 0, 0xbf800001, 0, 0xbc01beef); // RTN
    check(0x0120030000020100ULL, 0x40000000, 0x3f800000, 0x3f800000, 0xface4200);
    // F16_TO_F32 preserves the smallest signed half subnormals in DX11 mode.
    check(0x00600300004b0080ULL, 1, 0, 0, 0x33800000, tmex::fp::Ftz::Dx11);
    check(0x00600300004b0080ULL, 0x8001, 0, 0, 0xb3800000, tmex::fp::Ftz::Dx11);
    check(0x00600300004b0080ULL, 0x8001, 0, 0, 0x80000000, tmex::fp::Ftz::Always);
    check(0x00600300004b0080ULL, 0x400, 0, 0, 0x38800000, tmex::fp::Ftz::Always);
    check(0x00f203100000c080ULL, 1, 0, 0, 0, tmex::fp::Ftz::Dx11);
    // The FP32 intermediate would round both lanes to an exact midpoint.
    const uint32_t expected[] = {0xea016a01, 0xea016a02, 0xea026a01, 0xea016a01};
    for (uint64_t mode = 0; mode < 4; ++mode)
        check(fma | (mode << 32), 0xea006a00, 0x3c013c01, 0x04008400, expected[mode]);
    check(fma, 0xea006a00, 0x3c013c01, 0, 0xea026a02);
    check(fma & ~(1ULL << 54), 0x6a00, 0x3c01, 0x8400, 0xface6a01);
    check(fma, 0x84000001, 0x38003c00, 0, 0x82000001);
    check(fma, 0x84000001, 0x38003c00, 0, 0x80000000, tmex::fp::Ftz::Always);
    check(fma | (1ULL << 32), 0x7bff0001, 0x40000001, 0x00007bff, 0x7c007c00);
    check(fma | (3ULL << 32), 0x7bfffbff, 0x40004000, 0, 0x7bfffbff);
    check(fma | (3ULL << 30), 0x7c00fc00, 0x00003c00, 0, 0);
    check(0x00f4030228000100ULL, 0x3c00bc00, 0xbc003c00, 0, 0x80008000); // FADD.rtn
}

TEST_F(TmexFloat, PackedCompareSwizzleAndMask)
{
    r[0] = 0x42003c00; // [1, 3]
    r[1] = 0x40004000; // [2, 2]
    ASSERT_TRUE(run(0x01e004036a020100ULL)); // FCMP_OR.v2f16.gt.m1
    EXPECT_EQ(r[4], 0xffff0000u);
    ASSERT_TRUE(run(0x01e0040326020100ULL)); // FCMP_OR.f32.gt.m1 r0.h1, r1.h0
    EXPECT_EQ(r[4], UINT32_MAX);
    r[1] = 0x3c004400; // [4, 1]
    r[2] = 0xffffffff;
    ASSERT_TRUE(run(0x01e8040565020100ULL)); // FCMP_AND.v2f16.ge.f1, B.h10
    EXPECT_EQ(r[4], 0x00003c00u);
    r[2] = 0xffff0000;
    ASSERT_TRUE(run(0x01e8040565020100ULL));
    EXPECT_EQ(r[4], 0u);
    r[4] = 0xfacebeef;
    ASSERT_TRUE(run(0x01a0040768020100ULL)); // FCMP_OR.v2f16.ne.i1 r4.h0
    EXPECT_EQ(r[4], 0xface0001u);
    r[2] = 0x11223344;
    r[3] = 0x55667788;
    ASSERT_TRUE(run(0x027004a403020100ULL)); // CSEL.v2f16.ge
    EXPECT_EQ(r[4], 0x11227788u);
    ASSERT_TRUE(run(0x025004a803020100ULL)); // CSEL.v2f16.lt r4.h1
    EXPECT_EQ(r[4], 0x55667788u);
    r[0] = 0x7e017c01; // [signaling NaN, quiet NaN]
    r[1] = 0x7c017e01;
    r[2] = 0;
    ASSERT_TRUE(run(0x01e0040f6a020100ULL)); // FCMP_OR.v2f16.total.m1
    EXPECT_EQ(r[4], 0x0000ffffu);
}

TEST_F(TmexFloat, HalfReciprocalAndScale)
{
    r[0] = 0x40004400; // [4, 2]
    r[4] = UINT32_MAX;
    ASSERT_TRUE(run(0x0060040031810000ULL)); // FRCP.f16 h11
    EXPECT_EQ(r[4], 0x3800u);
    ASSERT_TRUE(run(0x0060040001830000ULL)); // FRSQ.f16 h00
    EXPECT_EQ(r[4], 0x3800u);
    r[1] = 0x0001fffe;
    ASSERT_TRUE(run(0x00f4040000060100ULL)); // LDEXP.v2f16
    EXPECT_EQ(r[4], 0x44003c00u);
    r[0] = 0x80010001;
    r[1] = 0;
    ASSERT_TRUE(run(0x00f4040000060100ULL));
    EXPECT_EQ(r[4], r[0]);
    ASSERT_TRUE(run(0x00f4040000060100ULL, tmex::fp::Ftz::Always));
    EXPECT_EQ(r[4], 0x80000000u);
}
#endif

TEST_F(TmexFloat, ReciprocalAndRoot)
{
    r[0] = 0x40800000; // 4
    ASSERT_TRUE(run(0x006004c001800000ULL)); // FRCP.f32 -abs(4)
    EXPECT_EQ(r[4], 0xbe800000u);
    ASSERT_TRUE(run(0x0060040001820000ULL)); // FRSQ.f32
    EXPECT_EQ(r[4], 0x3f000000u);
    ASSERT_TRUE(run(0x00600400018e0000ULL)); // FRCP_APPROX.f32 of mantissa 0.5
    EXPECT_EQ(r[4], 0x40000000u);
    ASSERT_TRUE(run(0x00600400018f0000ULL)); // FRSQ_APPROX.f32 of sqrt mantissa 0.25
    EXPECT_EQ(r[4], 0x40000000u);
    r[0] = 0x80000000;
    ASSERT_TRUE(run(0x0060040001800000ULL));
    EXPECT_EQ(r[4], 0xff800000u);
    r[0] = 0xbf800000;
    ASSERT_TRUE(run(0x0060040001820000ULL));
    EXPECT_GT(r[4] & 0x7fffffffu, 0x7f800000u); // NaN
}

TEST_F(TmexFloat, FractionAndRescale)
{
    r[0] = 0x3d800000; // 1/16
    ASSERT_TRUE(run(0x0060040001220000ULL)); // FREXPE.f32
    EXPECT_EQ(r[4], uint32_t(-3));
    r[1] = r[4];
    ASSERT_TRUE(run(0x0060040001200000ULL)); // FREXPM.f32
    EXPECT_EQ(r[4], 0x3f000000u);
    r[0] = r[4];
    ASSERT_TRUE(run(0x00f0040000060100ULL)); // LDEXP.f32
    EXPECT_EQ(r[4], 0x3d800000u);
    r[0] = r[4];
    ASSERT_TRUE(run(0x0060040041220000ULL)); // FREXPE.f32.sqrt
    EXPECT_EQ(r[4], UINT32_MAX);
    ASSERT_TRUE(run(0x0060040041200000ULL)); // FREXPM.f32.sqrt
    EXPECT_EQ(r[4], 0x3e800000u);
    r[0] = 0x3f800000;
    r[1] = 0x40000000;
    r[2] = 0x40800000;
    r[3] = UINT32_MAX;
    ASSERT_TRUE(run(0x0260040003020100ULL)); // (1*2 + 4) / 2
    EXPECT_EQ(r[4], 0x40400000u);
    r[0] = 0;
    r[1] = 0x7f800000;
    ASSERT_TRUE(run(0x0260041503020100ULL)); // FMA_RSCALE.f32.n zero override
    EXPECT_EQ(r[4], 0x40000000u);
}

TEST_F(TmexFloat, FailClosed)
{
    r[4] = 0xdeadbeef;
    EXPECT_FALSE(run(0x01e0040303020100ULL)); // reserved result type
    EXPECT_FALSE(run(0x01e0040332020100ULL)); // invalid widen
    EXPECT_FALSE(run(0x01e0040302080100ULL)); // r8 unavailable
    EXPECT_FALSE(run(0x0270048208020100ULL)); // unavailable false value
    EXPECT_FALSE(run(0x0000040001820000ULL)); // no destination mask
    EXPECT_FALSE(run(0x00600400c1200000ULL)); // conflicting sqrt/log reductions
    EXPECT_FALSE(run(0x00600400118a0000ULL)); // FPCLASS.f32 has no half selector
    EXPECT_FALSE(run(0x0060040041840000ULL)); // offset sine table
    EXPECT_FALSE(run(0x0060040041860000ULL)); // scaled offset
    EXPECT_FALSE(run(0x00600400818d0000ULL)); // invalid exponential correction
    EXPECT_FALSE(run(0x00600402018c0000ULL)); // precision on reciprocal table
    EXPECT_FALSE(run(0x00600401818c0000ULL)); // reserved log mode
    EXPECT_FALSE(run(0x0060040031880000ULL)); // invalid FLOGD widen
    EXPECT_FALSE(run(0x00f0040000080800ULL)); // invalid FEXP FP operand
    EXPECT_FALSE(run(0x00f00400000e0108ULL)); // invalid atan y coordinate
    EXPECT_FALSE(run(0x00f0040100060100ULL)); // non-default round
    EXPECT_FALSE(run(0x0260040703020100ULL)); // unsupported .n_add
    EXPECT_EQ(r[4], 0xdeadbeefu);
}

TEST_F(TmexFloat, ClassificationMasks)
{
    // Public nterp class order: signaling/quiet NaNs followed by -inf to +inf.
    const uint32_t words[] = { 0x7f800001, 0xffc01234, 0xff800000, 0x80800000,
                               0x80000001, 0x80000000, 0, 1, 0x00800000, 0x7f800000 };
    const uint16_t halves[] = { 0x7c01, 0xfe01, 0xfc00, 0x8400, 0x8001, 0x8000,
                                0, 1, 0x0400, 0x7c00 };
    for (unsigned i = 0; i < 10; ++i) {
        r[0] = words[i];
        ASSERT_TRUE(run(0x00600400018a0000ULL));
        EXPECT_EQ(r[4], 1u << i);
        r[0] = uint32_t(halves[i]) << 16 | halves[9 - i];
        ASSERT_TRUE(run(0x00600400318b0000ULL));
        EXPECT_EQ(r[4], 1u << i);
        ASSERT_TRUE(run(0x00600400018b0000ULL));
        EXPECT_EQ(r[4], 1u << (9 - i));
    }
    r[0] = 0x3f800000;
    ASSERT_TRUE(run(0x006004c0018a0000ULL)); // -abs(+1)
    EXPECT_EQ(r[4], 1u << 3);
}

TEST_F(TmexFloat, TrigonometricTables)
{
    for (unsigned i = 0; i < 64; ++i) {
        r[0] = 0x49400000u | i; // Mesa bi_lower_fsincos_32 biased index
        const double angle = std::acos(-1.0) * i / 32;
        ASSERT_TRUE(run(0x0060040001840000ULL));
        if (i == 0 || i == 32) EXPECT_EQ(r[4], i ? 0u : 0x80000000u);
        else EXPECT_FLOAT_EQ(value(), float(std::sin(angle)));
        ASSERT_TRUE(run(0x0060040001850000ULL));
        if (i == 16 || i == 48) EXPECT_EQ(r[4], i == 16 ? 0u : 0x80000000u);
        else EXPECT_FLOAT_EQ(value(), float(std::cos(angle)));
    }
    r[0] = 0x3f800000u;
    ASSERT_TRUE(run(0x0060040001850000ULL)); // outside the valid bias range
    EXPECT_EQ(r[4], 0x80000000u);
    ASSERT_TRUE(run(0x0060040001860000ULL)); // simulator-compatible unscaled reduction
    EXPECT_FLOAT_EQ(value(), float(1.0 - std::acos(-1.0) / 2));
    r[0] = 0x7f800000u;
    ASSERT_TRUE(run(0x0060040001860000ULL));
    EXPECT_TRUE(std::isnan(value()));
    ASSERT_TRUE(run(0x0060040001840000ULL));
    EXPECT_TRUE(std::isnan(value()));
}

TEST_F(TmexFloat, ExponentialTablesAndFixedPoint)
{
    for (unsigned i = 0; i < 16; ++i) {
        r[0] = 0x49400000u | i;
        ASSERT_TRUE(run(0x00600400018d0000ULL));
        EXPECT_FLOAT_EQ(value(), std::exp2(i / 16.0f));
        const float high = value();
        ASSERT_TRUE(run(0x00600401018d0000ULL)); // .low residual
        EXPECT_NEAR(double(high) + value(), std::exp2(double(i) / 16), 2e-15);
    }
    r[0] = 0xfe800000u; // signed 8.24 value -1.5
    r[1] = 0;
    ASSERT_TRUE(run(0x00f0040000080100ULL));
    EXPECT_FLOAT_EQ(value(), std::exp2(-1.5f));
    r[1] = 0x7fc01000;
    ASSERT_TRUE(run(0x00f0040000080100ULL));
    EXPECT_TRUE(std::isnan(value()));
    r[1] = 0;
    r[0] = 0x80000000u;
    ASSERT_TRUE(run(0x00f0040000080100ULL));
    EXPECT_EQ(r[4], 0x00200000u);
    ASSERT_TRUE(run(0x00f0040000080100ULL, tmex::fp::Ftz::Always));
    EXPECT_EQ(r[4], 0u);
}

TEST_F(TmexFloat, LogReductionAndCorrections)
{
    for (float x : { 0.5f, 0.75f, 1.0f, 1.125f, 1.5f, 3.75f, 1024.0f }) {
        r[0] = tmex::fp::bits(x);
        ASSERT_TRUE(run(0x0060040081220000ULL));
        const int e = int32_t(r[4]);
        ASSERT_TRUE(run(0x0060040081200000ULL));
        const float m = value();
        EXPECT_GE(m, 0.75f);
        EXPECT_LT(m, 1.5f);
        EXPECT_FLOAT_EQ(std::ldexp(m, e), x);
        ASSERT_TRUE(run(0x00600400018c0000ULL)); // red
        const float factor = value();
        EXPECT_NEAR(factor * m, 1.0f, 0.024f);
        ASSERT_TRUE(run(0x00600400818c0000ULL)); // base2
        EXPECT_FLOAT_EQ(value(), -std::log2(factor));
        ASSERT_TRUE(run(0x00600402818c0000ULL)); // base2.high
        const float high = value();
        ASSERT_TRUE(run(0x00600404818c0000ULL)); // base2.low
        EXPECT_NEAR(double(high) + value(), -std::log2(double(factor)), 1e-15);
        ASSERT_TRUE(run(0x00600401018c0000ULL)); // natural
        EXPECT_FLOAT_EQ(value(), -std::log(factor));
    }
    r[0] = 0x3f800000;
    ASSERT_TRUE(run(0x0060040001880000ULL)); // removable singularity at one
    EXPECT_FLOAT_EQ(value(), 1.0f / std::log(2.0f));
    r[0] = 0x40400000;
    r[1] = 0xc0000000;
    ASSERT_TRUE(run(0x00f0046080090100ULL)); // clamp(-3 + reduced(abs(-2)))
    EXPECT_FLOAT_EQ(value(), -1.0f);
    r[0] = 0x33000000;
    r[1] = 0x3f800000;
    ASSERT_TRUE(run(0x00f0040100090100ULL)); // round positive
    EXPECT_EQ(r[4], 0x3f800001u);
    ASSERT_TRUE(run(0x00f0040200090100ULL)); // round negative
    EXPECT_EQ(r[4], 0x3f800000u);
}

#if defined(__FLT16_MANT_DIG__)
TEST_F(TmexFloat, AtanAssistPair)
{
    r[0] = 0xbf800000; // |y| = 1
    r[1] = 0x40000000; // |x| = 2
    ASSERT_TRUE(run(0x00f00400000e0100ULL));
    EXPECT_EQ(r[4], 0x38000000u); // half slope 0.5 and integer scale 0
    ASSERT_TRUE(run(0x00f00400010e0100ULL));
    EXPECT_FLOAT_EQ(value(), std::atan(0.5f));
    r[0] = r[1] = 0x7f800000;
    ASSERT_TRUE(run(0x00f00400000e0100ULL));
    EXPECT_EQ(r[4], 0x3c008000u); // dual-infinity override
    r[2] = r[4];
    ASSERT_TRUE(run(0x00f00400010e0100ULL));
    EXPECT_FLOAT_EQ(value(), float(std::acos(-1.0) / 4));
    ASSERT_TRUE(run(0x00f0040010060200ULL)); // LDEXP.f32.inf r4, r0, r2
    EXPECT_FLOAT_EQ(value(), 1.0f);
    r[0] = 0x80000000u;
    r[2] = 0x4000u;
    ASSERT_TRUE(run(0x00f0040020060200ULL)); // LDEXP.f32.inf0
    EXPECT_FLOAT_EQ(value(), -1.0f);
}
#endif

template <size_t N, size_t M>
auto float_shader_io(const uint64_t (&shader)[N], uint32_t (&output)[M])
{
    return [&](uint64_t addr, void* data, size_t bytes, bool store, bool execute) {
        if (execute) {
            if (store || bytes != 8 || addr >= sizeof(shader) || (addr & 7)) return false;
            std::memcpy(data, shader + addr / 8, bytes);
            return true;
        }
        if (addr < 4096 || bytes > sizeof(output) || addr - 4096 > sizeof(output) - bytes)
            return false;
        void* ptr = reinterpret_cast<uint8_t*>(output) + (addr - 4096);
        if (store) std::memcpy(ptr, data, bytes);
        else std::memcpy(data, ptr, bytes);
        return true;
    };
}

TEST(TmexFloatDispatch, ArithmeticAndAtomicStores)
{
    // Run a Mesa-assembled stream through the decoder, preload and DMA paths.
    const uint64_t shader[] {
        0x0270048203020302ULL, // CSEL.f32.gt r4, r2, r3, r2, r3
        0x01e0050302030304ULL, // FCMP_OR.f32.gt.m1 r5, r4, r3, r3
        0x0060060001800004ULL, // FRCP.f32 r6, r4
        0x0060070001820004ULL, // FRSQ.f32 r7, r4
        0x0328080100001000ULL, // ATOM1_RETURN.i32.slot0.ainc @r8, [r0:r1], offset:16
        0x0320089900001400ULL, // STORE.i32.slot0 @r8, [r0:r1], offset:20
        0x3f20049c00000000ULL, // STORE.i128.slot0.end @r4:r5:r6:r7, [r0:r1], offset:0
    };
    uint32_t output[6] {};
    auto transfer = float_shader_io(shader, output);
    tmex::ShaderCache cache;
    for (unsigned i = 0; i < 2048; ++i) {
        ASSERT_TRUE(tmex::run_shader(transfer, 8192, 0, 0, 0, 4096, 0, 0x40800000,
                                     7, 16, 1, 1, 1, tmex::fp::Ftz::Preserve, cache));
        ASSERT_EQ(output[0], 0x40800000u);
        ASSERT_EQ(output[1], UINT32_MAX);
        ASSERT_EQ(output[2], 0x3e800000u);
        ASSERT_EQ(output[3], 0x3f000000u);
        ASSERT_EQ(output[4], i + 1);
        ASSERT_EQ(output[5], i);
    }
}

TEST(TmexFloatDispatch, MesaLog2AndExp2)
{
    // Mesa bi_flog2_32 / bi_fexp_32, with x in r2 and log2(base) = 1.
    const uint64_t shader[] {
        0x0060040081220002ULL, // FREXPE.f32.log r4, r2
        0x0060040000490004ULL, // S32_TO_F32 r4, r4
        0x0060050001880002ULL, // FLOGD.f32 r5, r2
        0x00f10640000902d0ULL, // FADD_LSCALE.f32 r6, 0x3f800000.neg, r2
        0x0160040000040605ULL, // FMA.f32 r4, r5, r6, r4
        0x006c070000001803ULL, // IADD_IMM.i32 r7, r3, #24
        0x0266050007c0d002ULL, // FMA_RSCALE.f32 r5, r2, 0x3f800000, 0x0, r7
        0x00600600004c0005ULL, // F32_TO_S32 r6, r5
        0x00f0050000080506ULL, // FEXP.f32 r5, r6, r5
        0x3f20048a00000000ULL, // STORE.i64.slot0.end @r4:r5, [r0:r1], offset:0
    };
    uint32_t output[2] {};
    auto transfer = float_shader_io(shader, output);
    tmex::ShaderCache cache;
    for (int i = -1200; i <= 1200; ++i) {
        const float x = i * 0.125f;
        ASSERT_TRUE(tmex::run_shader(transfer, 8192, 0, 0, 0, 4096, 0, tmex::fp::bits(x),
                                     7, 16, 1, 1, 1, tmex::fp::Ftz::Preserve, cache));
        float values[2];
        std::memcpy(values, output, sizeof(values));
        if (x < 0) ASSERT_TRUE(std::isnan(values[0]));
        else ASSERT_FLOAT_EQ(values[0], std::log2(x));
        ASSERT_FLOAT_EQ(values[1], std::exp2(x));
    }
}

} // namespace
