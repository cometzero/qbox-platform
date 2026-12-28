// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <gtest/gtest.h>
#include <tmex_integer.h>

namespace {

// Exercise the decoder with Mesa's v15 assembler output and QVP guest
// shaders. The fixture supplies only register and immediate operands.
class TmexInteger : public ::testing::Test
{
protected:
    uint32_t r[64] {};

    bool run(uint64_t word)
    {
        auto source = [&](unsigned index, uint32_t& value) {
            const unsigned src = (word >> (index * 8)) & 255;
            if ((word >> (48 + index)) & 1) {
                if ((src & 0xa0) != 0x80) return false;
                value = tmex::v15::immediates[src & 31];
            } else {
                if ((src & 127) >= 64) return false;
                value = r[src & 127];
            }
            return true;
        };
        auto pair = [&](unsigned index, uint64_t& value) {
            const unsigned src = (word >> (index * 8)) & 127;
            if (((word >> (48 + index)) & 1) || (src & 1) || src + 1 >= 64) return false;
            value = r[src] | (uint64_t(r[src + 1]) << 32);
            return true;
        };
        return tmex::execute_integer(tmex::v15::decode(word), word, r, (word >> 40) & 255,
                                     64, source, pair);
    }
};

TEST_F(TmexInteger, GuestHiloChar4)
{
    // OpenCL CTS hiloeo, 'char hi': convert .b23, then pack the low two
    // bytes of the STORE.i16 payload using .h11 and .h00 broadcasts.
    r[2] = 0x80ff3412;
    ASSERT_TRUE(run(0x006002e000520082ULL));
    EXPECT_EQ(r[2], 0x008000ffu);
    ASSERT_TRUE(run(0x016e033151c0ca02ULL));
    EXPECT_EQ(r[3], 0x80008000u);
    ASSERT_TRUE(run(0x016a02015183c082ULL));
    EXPECT_EQ(r[2], 0x80ff80ffu);
}

TEST_F(TmexInteger, ByteSelectAndAliasing)
{
    r[1] = 0x807eff42;
    ASSERT_TRUE(run(0x006000d000420001ULL)); // V2S8_TO_V2S16 .b13
    EXPECT_EQ(r[0], 0xff80ffffu);
    ASSERT_TRUE(run(0x017e07c0c0c0c000ULL)); // MKVEC.v2i8 r7, r0.b3, 0, 0
    EXPECT_EQ(r[7], 255u);
    r[4] = 0xa5;
    ASSERT_TRUE(run(0x017c0000c0c08081ULL)); // MKVEC with aliased B
    EXPECT_EQ(r[0], 0xff42u);
    ASSERT_TRUE(run(0x01780000c0808184ULL)); // MKVEC with aliased CD
    EXPECT_EQ(r[0], 0xff4242a5u);
}

TEST_F(TmexInteger, PartialWritesAndNoCarryBetweenLanes)
{
    // Mesa panfrost/compiler/bifrost/valhall/test/assembler-cases-v15.txt
    r[60] = 0x12345678;
    r[61] = 0xabcdef02;
    ASSERT_TRUE(run(0x00c63c100800c0bdULL)); // IADD.v2u16 r60.h1, r61^.h10, 0
    EXPECT_EQ(r[60], 0xef025678u);
    r[0] = 0x456789ab;
    r[1] = 0x13572468;
    ASSERT_TRUE(run(0x00a601100800c080ULL)); // IADD.v2u16 r1.h0, r0^.h10, 0
    EXPECT_EQ(r[1], 0x13574567u);
    r[2] = 0x00ffffff;
    ASSERT_TRUE(run(0x006a020013001482ULL)); // IADD_IMM.v2i16 r2, r2^, #0x130014
    EXPECT_EQ(r[2], 0x01120013u);
}

TEST_F(TmexInteger, SaturationAndPackedProducts)
{
    r[1] = 0x80007fff;
    r[2] = 0xffff0002;
    ASSERT_TRUE(run(0x00ec00200a000201ULL)); // IADD.v2s16.saturate
    EXPECT_EQ(r[0], 0x80007fffu);
    ASSERT_TRUE(run(0x00e400200a010201ULL)); // ISUB.v2u16.saturate
    EXPECT_EQ(r[0], 0x00007ffdu);
    ASSERT_TRUE(run(0x0060002000290001ULL)); // IABS.v2s16
    EXPECT_EQ(r[0], 0x80007fffu);
    ASSERT_TRUE(run(0x00e40020080a0201ULL)); // IMUL.v2i16
    EXPECT_EQ(r[0], 0x8000fffeu);
    r[1] = 0x01ff7080;
    r[2] = 0x02020202;
    ASSERT_TRUE(run(0x00fc0010020a0201ULL)); // IMUL.v4s8.saturate r0, r1.b3210, r2
    EXPECT_EQ(r[0], 0x807ffe02u);
    ASSERT_TRUE(run(0x00ec00a018000201ULL)); // IADD.v2s16 r0, r1.b13, r2.b02
    EXPECT_EQ(r[0], 0x00030072u);
}

TEST_F(TmexInteger, PackedLeadingZeros)
{
    r[1] = 0x00800100;
    ASSERT_TRUE(run(0x0060000020250001ULL));
    EXPECT_EQ(r[0], 0x00080007u);
    ASSERT_TRUE(run(0x0060000000260001ULL));
    EXPECT_EQ(r[0], 0x08000708u);
}

TEST_F(TmexInteger, DotProduct)
{
    r[1] = 0xff800201;
    r[2] = 0x02020202;
    r[3] = 252;
    ASSERT_TRUE(run(0x0178000100030201ULL)); // IDPADD.v4s8
    EXPECT_EQ(r[0], 0u);
    r[3] = UINT32_MAX - 10;
    ASSERT_TRUE(run(0x0178000103030201ULL)); // IDPADD.v4u8.saturate
    EXPECT_EQ(r[0], UINT32_MAX);
}

TEST_F(TmexInteger, PackedCompareAndMux)
{
    r[1] = 0x8000ffff;
    r[2] = 0x00010000;
    r[3] = 0x00001234;
    r[4] = 0x56789abc;
    ASSERT_TRUE(run(0x0270006804030201ULL)); // CSEL.v2s16.lt
    EXPECT_EQ(r[0], r[3]);
    ASSERT_TRUE(run(0x01e800244a030201ULL)); // ICMP_AND.v2u16.ge.m1
    EXPECT_EQ(r[0], 0xffffu);
    ASSERT_TRUE(run(0x01e602004ac0c082ULL)); // ICMP_OR.v2u16.eq.m1 r2, r2.h00, 0, 0
    EXPECT_EQ(r[2], UINT32_MAX);
    r[1] = 0xfedcba98;
    r[2] = 0x12345678;
    r[3] = 0xff0000ff;
    ASSERT_TRUE(run(0x0178001c9a030201ULL)); // MUX.v2i16.bit r0, r1.h10, r2, r3
    EXPECT_EQ(r[0], 0xba3456dcu);
    ASSERT_TRUE(run(0x0178002480030201ULL)); // MUX.v4i8.int_zero
    EXPECT_EQ(r[0], 0x12dcba78u);
}

TEST_F(TmexInteger, ChainedSignedCompare)
{
    // Mesa assembler's .gt.u1 low word and .gt.m1 high word pair.
    r[0] = UINT32_MAX;
    r[1] = 0x80000000;
    r[2] = 5;
    r[3] = r[1];
    ASSERT_TRUE(run(0x01f4000203c08280ULL));
    ASSERT_TRUE(run(0x01f0040282808381ULL));
    EXPECT_EQ(r[4], UINT32_MAX);
    r[3] = 0;
    ASSERT_TRUE(run(0x01f0040282808381ULL));
    EXPECT_EQ(r[4], 0u);
}

TEST_F(TmexInteger, PackedShiftCounts)
{
    r[1] = 0x8010ff08;
    r[2] = 0x07010402;
    r[3] = 0x00010000;
    ASSERT_TRUE(run(0x0168000342030201ULL)); // ARSHIFT_OR.v4i8, per-byte counts
    EXPECT_EQ(r[0], 0xff09ff02u);
    ASSERT_TRUE(run(0x0168002241030201ULL)); // LSHIFT_XOR.v2i16, .b02
    EXPECT_EQ(r[0], 0x0021fc20u);
    ASSERT_TRUE(run(0x0168002269030201ULL)); // .b01
    EXPECT_EQ(r[0], 0x0101fc20u);
}

TEST_F(TmexInteger, ShiftWordPair)
{
    r[0] = 0x00000001;
    r[1] = 0x80000000;
    r[2] = 0x0020213f;
    ASSERT_TRUE(run(0x028c000350c00200ULL)); // ARSHIFT_OR.i64 by 63
    EXPECT_EQ(r[0], UINT32_MAX);
    EXPECT_EQ(r[1], UINT32_MAX);
    r[4] = 0x12345678;
    r[5] = 0;
    ASSERT_TRUE(run(0x0288000254040200ULL)); // LSHIFT_XOR.i64 by 33
    EXPECT_EQ(r[0], 0x12345678u);
    EXPECT_EQ(r[1], 0xfffffffeu);
    ASSERT_TRUE(run(0x0288000018040200ULL)); // RSHIFT_AND.i64 by 32
    EXPECT_EQ(r[0], 0x12345678u);
    EXPECT_EQ(r[1], 0u);
}

TEST_F(TmexInteger, FaultsPreserveDestination)
{
    r[0] = 0xdeadbeef;
    r[1] = 0x12345678;
    EXPECT_FALSE(run(0x00ec00e018000201ULL)); // reserved halfword swizzle
    EXPECT_FALSE(run(0x00ec002018004001ULL)); // second register out of range
    EXPECT_FALSE(run(0x008c002018000201ULL)); // reserved destination width
    EXPECT_FALSE(run(0x0178002880030201ULL)); // reserved MUX.v4i8.fp_zero
    EXPECT_FALSE(run(0x01f0000283808381ULL)); // .u1 requires an unsigned low word
    EXPECT_FALSE(run(0x0168002245030201ULL)); // reserved count selection
    EXPECT_FALSE(run(0x0288000254050200ULL)); // odd source pair
    EXPECT_FALSE(run(0x0288010254040200ULL)); // odd destination pair
    EXPECT_FALSE(run(0x0288000254400200ULL)); // final source pair out of range
    EXPECT_FALSE(run(0x0060020000200001ULL)); // unrelated MOV
    EXPECT_EQ(r[0], 0xdeadbeefu);
    EXPECT_EQ(r[1], 0x12345678u);
}

} // namespace
