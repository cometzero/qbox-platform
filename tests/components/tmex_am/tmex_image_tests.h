// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <cstring>
#include <gtest/gtest.h>
#include <tmex_image.h>

namespace {

class TmexImage : public ::testing::Test
{
protected:
    // SRT tables 1-2 (textures), 3 (sampler), one descriptor each. Keep
    // descriptors and the image above 4 GiB to catch address truncation.
    static constexpr uint64_t base = 0x100000000ULL;
    uint64_t srt = base + 4, handles = 0x10001800;
    uint64_t resource[2] { (1ULL << 56) | (base + 64), 32 };
    uint64_t secondary[2] { (1ULL << 56) | (base + 192), 32 };
    uint64_t sampler[2] { (1ULL << 56) | (base + 96), 32 };
    uint32_t tex[8] { 0x2ec00022, 0x00020003, 0x688, 0, 128, 1 };
    uint32_t sam[8] { 0x1c099901 };
    uint32_t plane[8] { 0x0200021a, 96, 256, 1, 32, 0, 0, 0x00020003 };
    uint32_t other_tex[8] { 0x2ec00022, 0x00020003, 0x688, 0, 160, 1 };
    uint32_t other_plane[8] { 0x0200021a, 96, 512, 1, 32, 0, 0, 0x00020003 };
    uint32_t data[1024] {}, r[64] {};
    unsigned stores = 0, descriptor_reads = 0, pixel_reads = 0;
    uint64_t denied_address = UINT64_MAX;
    bool readonly = false;

    bool run(uint64_t word, tmex::image::DescriptorCache* cache = nullptr)
    {
        auto source = [&](unsigned i, uint32_t& value) {
            const unsigned src = (word >> (8 * i)) & 255;
            if (src == 0xc0) value = 0;
            else if ((src & 127) < 64) value = r[src & 127];
            else return false;
            return true;
        };
        auto pair = [&](unsigned i, uint64_t& value) {
            if (i) return false;
            unsigned reg = word & 127;
            if (word & (1ULL << 48)) value = handles;
            else if (reg < 63) value = r[reg] | (uint64_t(r[reg + 1]) << 32);
            else return false;
            return true;
        };
        auto transfer = [&](uint64_t addr, void* p, size_t n, bool store, bool exec) {
            if (exec || addr < base) return false;
            addr -= base;
            if (!store) {
                if (addr < 256 || n == 32) ++descriptor_reads; // plane arrays can follow texels
                else ++pixel_reads;
            }
            if (addr == denied_address) return false;
            if (!store && n == 16 && (addr == 16 || addr == 32 || addr == 48))
                std::memcpy(p, addr == 16 ? secondary : addr == 32 ? resource : sampler, n);
            else if (!store && n == 32 && (addr == 64 || addr == 96 || addr == 128))
                std::memcpy(p, addr == 64 ? tex : addr == 96 ? sam : plane, n);
            else if (!store && n == 32 && (addr == 160 || addr == 192))
                std::memcpy(p, addr == 160 ? other_plane : other_tex, n);
            else if (addr >= 256 && n <= sizeof(data) && addr - 256 <= sizeof(data) - n) {
                auto* location = reinterpret_cast<uint8_t*>(data) + (addr - 256);
                if (store) {
                    if (readonly) return false;
                    ++stores;
                    std::memcpy(location, p, n);
                } else std::memcpy(p, location, n);
            } else return false;
            return true;
        };
        return tmex::execute_image(tmex::v15::decode(word), word, r, (word >> 40) & 255, 64,
                                   source, pair, transfer, base + 256 + sizeof(data), srt, tmex::fp::Ftz::Preserve, cache);
    }
};

TEST_F(TmexImage, MesaStoreAndFetch)
{
    // Panfrost valhall/test/assembler-cases-v15.txt, LEA_TEX_IMM + ST_CVT.
    r[60] = 0x00010002;
    ASSERT_TRUE(run(0x0386042b0002c0bcULL));
    EXPECT_EQ(r[4], 296u);
    EXPECT_EQ(r[5], 1u);
    EXPECT_EQ(r[6], 187u << 12);
    r[0] = 0xbf800000; // -1
    r[1] = 0x3f000000; // 0.5
    r[2] = 0x3f800000; // 1
    r[3] = 0x40000000; // 2
    ASSERT_TRUE(run(0x3f12008c32860084ULL));
    EXPECT_EQ(stores, 1u);
    EXPECT_EQ(data[10], 0xffff8000u);
    ASSERT_TRUE(run(0x0312000c32060004ULL)); // LD_CVT
    EXPECT_EQ(r[0], 0u);
    EXPECT_EQ(r[1], 0x3f008081u);
    EXPECT_EQ(r[3], 0x3f800000u);
    r[60] = 2;
    r[61] = 1;
    data[10] = 0x0000ffff;
    tex[0] |= 4 << 10; // BGRA
    ASSERT_TRUE(run(0x03693c5a1f000000ULL)); // TEX_FETCH
    EXPECT_EQ(r[0], 0u);
    EXPECT_EQ(r[1], 0x3f800000u);
    EXPECT_EQ(r[2], 0x3f800000u);
    EXPECT_EQ(r[3], 0u);
    handles = 0x0200000003000000ULL;
    ASSERT_TRUE(run(0x03693c4a15080100ULL)); // wide indices, .rb
    EXPECT_EQ(r[8], 0u);
    EXPECT_EQ(r[9], 0x3f800000u);
}

TEST_F(TmexImage, Nearest3dAndPaddedRows)
{
    tex[0] = (191u << 22) | 0x32;
    tex[7] = 1;
    plane[0] = 0x0400021a;
    plane[1] = 1024;
    plane[4] = 96;
    plane[6] = 512;
    r[60] = 0x40800000; // clamp x=4 to 3
    r[61] = 0x3fc00000; // y=1.5
    r[62] = 0x3f800000; // z=1
    data[164] = 0x3f123456;
    ASSERT_TRUE(run(0x03513c5b2f000000ULL));
    EXPECT_EQ(r[0], 0x3f123456u);
    sam[0] |= 1u << 25; // normalized coordinates
    r[60] = 0x3f400000;
    r[61] = 0x3f000000;
    r[62] = 0x3f000000;
    r[0] = 0;
    ASSERT_TRUE(run(0x03513c5b2f000000ULL));
    EXPECT_EQ(r[0], 0x3f123456u);
    sam[0] &= ~(1u << 28); // linear magnification at LOD 0
    ASSERT_TRUE(run(0x03513c5b2f000000ULL));
    EXPECT_FALSE(run(0x03513c5b2f002000ULL)); // implicit LOD needs derivatives
    sam[0] |= 1u << 28;
    r[60] = 0x7fc00000;
    EXPECT_FALSE(run(0x03513c5b2f000000ULL));
}

TEST_F(TmexImage, IndirectTiledUnorm16)
{
    tex[0] = (188u << 22) | 0x22;
    tex[1] = plane[7] = 0x000f001f;
    tex[2] |= 0x1000;
    plane[0] = 0x0300011a;
    plane[1] = plane[4] = 4096;
    r[60] = 0x00020011; // tile 1, local (1,2), U index 13
    r[10] = 0x02000000;
    ASSERT_TRUE(run(0x03c8042b000a093cULL)); // LEA_TEX
    EXPECT_EQ(r[4], 256u + (256 + 13) * 8);
    r[1] = 0x3f000000;
    r[2] = 0x3f800000;
    ASSERT_TRUE(run(0x3f12008c32860084ULL));
    EXPECT_EQ(data[538], 0x80000000u);
    EXPECT_EQ(data[539], 65535u);
    r[2] = 0;
    ASSERT_TRUE(run(0x03c8000c320a093cULL)); // LD_TEX
    EXPECT_EQ(r[1], 0x3f000080u);
    EXPECT_EQ(r[2], 0x3f800000u);
    ASSERT_TRUE(run(0x0386000c3202c0bcULL)); // LD_TEX_IMM
}

TEST_F(TmexImage, OpenCLImageInstructions)
{
    // Mesa/Rusticl test_basic readimage and writeimage, remapped to table 2.
    r[0] = 0x3fc00000; // x=1.5
    r[1] = 0x40200000; // y=2.5
    r[4] = handles;
    data[17] = 0x8000ff00;
    ASSERT_TRUE(run(0x0b50005a5f040084ULL)); // TEX_SINGLE, handles alias output
    EXPECT_EQ(r[4], 0u);
    EXPECT_EQ(r[5], 0x3f800000u);
    EXPECT_EQ(r[6], 0u);
    EXPECT_EQ(r[7], 0x3f008081u);
    r[0] = 0x00020002; // x=2, y=2
    r[1] = 0;
    ASSERT_TRUE(run(0x0384082b80028180ULL)); // LEA_TEX_IMM
    r[0] = r[8];
    r[1] = r[9];
    ASSERT_TRUE(run(0x3f120484308a0080ULL)); // ST_CVT.v4.auto
    EXPECT_EQ(data[18], data[17]);
}

TEST_F(TmexImage, AfbcSolidAndRawTextureInstructions)
{
    tex[2] |= 0x1000;
    plane[0] = 0x2811006a; // RGBA8, YTR, prefetch, 16x16
    plane[1] = 128 + 1024;
    plane[4] = plane[5] = 16;
    data[2] = 0x8000ff00;
    r[0] = 0x3fc00000; // 1.5
    r[1] = 0x40200000; // 2.5
    r[4] = handles;
    tmex::image::DescriptorCache cache;
    ASSERT_TRUE(run(0x0b50005a5f040084ULL, &cache)); // TEX_SINGLE
    EXPECT_EQ(r[4], 0u);
    EXPECT_EQ(r[5], 0x3f800000u);
    EXPECT_EQ(r[7], 0x3f008081u);
    // Header contents must not be cached as part of the plane descriptor.
    data[0] = 128;
    data[1] = 0x41041041;
    data[2] = 0x10410410;
    data[3] = 0x04104104;
    data[32 + 2 * 16 + 9] = 0xff0000ff; // (1,2) in subblock 2
    r[60] = 0x20001;
    ASSERT_TRUE(run(0x0386000c3202c0bcULL, &cache)); // LD_TEX_IMM
    EXPECT_EQ(r[0], 0x3f800000u);
    EXPECT_EQ(r[1], 0u);
    EXPECT_EQ(r[2], 0u);
    EXPECT_EQ(r[3], 0x3f800000u);
    EXPECT_FALSE(run(0x0386042b0002c0bcULL)); // No writable LEA_TEX for AFBC.
    denied_address = 256;
    EXPECT_FALSE(run(0x0386000c3202c0bcULL, &cache));
    EXPECT_EQ(stores, 0u);
}

TEST_F(TmexImage, PackedNormalizedSwizzlesAndUnsignedFloatLimits)
{
    tmex::image::Pixel view {};
    uint32_t values[4] {}, word = 0x4321;
    auto* p = reinterpret_cast<uint8_t*>(&word);
    for (unsigned order : {0u, 4u, 8u, 12u}) {
        SCOPED_TRACE(order);
        ASSERT_TRUE(view.decode((186u << 12) | order, true));
        ASSERT_TRUE(view.convert(p, values, false));
        EXPECT_EQ(values[0], tmex::fp::bits((1 + ((order & 4) ? 2 : 0) + (order >> 3)) / 15.f));
        EXPECT_EQ(values[3], tmex::fp::bits((order & 8 ? 1 : 4) / 15.f));
        ASSERT_TRUE(view.convert(p, values, true));
        EXPECT_EQ(word, 0x4321u);
    }
    word = (3u << 30) | (1022u << 20) | (513u << 10) | 1;
    ASSERT_TRUE(view.decode((67u << 12) | 4, true));
    ASSERT_TRUE(view.convert(p, values, false));
    EXPECT_EQ(values[0], tmex::fp::bits(1022.f / 1023));
    EXPECT_EQ(values[1], tmex::fp::bits(513.f / 1023));
    EXPECT_EQ(values[2], tmex::fp::bits(1.f / 1023));
    ASSERT_TRUE(view.decode((65u << 12) | 16, true));
    word = 31;
    ASSERT_TRUE(view.convert(p, values, false));
    EXPECT_EQ(values[3], tmex::fp::bits(1.f));
    EXPECT_FALSE(view.convert(p, values, true));
    for (unsigned m : {5u, 6u}) {
        const unsigned inf = 31u << m;
        for (unsigned v = 0; v <= inf; ++v) {
            const float f = view.unpack_ufloat(v, m);
            ASSERT_EQ(view.pack_ufloat(f, m), v);
        }
        EXPECT_EQ(view.unpack_ufloat(1, m), std::ldexp(1.f, -14 - int(m)));
        EXPECT_EQ(view.pack_ufloat(-INFINITY, m), 0u);
        EXPECT_EQ(view.pack_ufloat(65536.f, m), inf - 1);
        EXPECT_EQ(view.pack_ufloat(INFINITY, m), inf);
        EXPECT_TRUE(std::isnan(view.unpack_ufloat(view.pack_ufloat(NAN, m), m)));
    }
}

TEST_F(TmexImage, BlitFetchRgb565WithStagedOffsets)
{
    // Mesa's glReadPixels blit FS. Use its exact TEX_FETCH and BGR1
    // format with a small linear-header AFBC surface in SRT table 2.
    constexpr uint64_t fetch = 0x2368025b5f020886ULL;
    tex[0] = 0x10005022;
    tex[2] = 0x1688;
    plane[0] = 0x1011006a;
    plane[1] = 128 + 512;
    plane[4] = plane[5] = 16;
    data[0] = 128;
    data[1] = 0x41041041;
    data[2] = 0x10410410;
    data[3] = 0x04104104;
    data[32 + 2 * 8 + 4] = 0xf81f07e0; // (0,2) green, (1,2) magenta
    r[6] = handles;
    r[2] = 1;
    r[3] = 2;
    r[4] = 0; // explicit lod 0
    ASSERT_TRUE(run(fetch));
    EXPECT_EQ(r[2], 0x3f800000u);
    EXPECT_EQ(r[3], 0u);
    EXPECT_EQ(r[4], 0x3f800000u);
    EXPECT_EQ(r[5], 0x3f800000u);
    r[2] = r[3] = 1;
    r[4] = 0x01ff; // x - 1, y + 1
    ASSERT_TRUE(run(fetch));
    EXPECT_EQ(r[2], 0u);
    EXPECT_EQ(r[3], 0x3f800000u);
    EXPECT_EQ(r[4], 0u);
    r[2] = r[3] = 0;
    for (uint32_t bad : {0xffu, 0x10000u, 0x1000000u}) {
        r[4] = bad; // underflow, sample index, mip level
        EXPECT_FALSE(run(fetch));
        EXPECT_EQ(r[4], bad);
    }
    EXPECT_FALSE(run(fetch - (1ULL << 32))); // missing offset register
    EXPECT_EQ(stores, 0u);
}

TEST_F(TmexImage, FetchSignedCompactOffsets)
{
    data[10] = 0xff0000ff;
    r[60] = 1;
    r[61] = 2;
    handles |= 0xf1ULL << 32; // x + 1, y - 1
    ASSERT_TRUE(run(0x03693c5a1f000000ULL));
    EXPECT_EQ(r[0], 0x3f800000u);
    EXPECT_EQ(r[1], 0u);
    EXPECT_EQ(r[2], 0u);
    EXPECT_EQ(r[3], 0x3f800000u);
    handles |= 1ULL << 44; // array index
    EXPECT_FALSE(run(0x03693c5a1f000000ULL));
}

TEST_F(TmexImage, ArrayPlaneAndSampleAreIndependent)
{
    tex[6] = 1;
    tex[3] = 2u << 13;
    other_plane[1] = 4 * 96;
    other_plane[6] = 96;
    // Layer 1, sample 3, pixel (2,1). Plane 0 is deliberately incomplete.
    constexpr unsigned index = 64 + 3 * 24 + 10;
    data[index] = 0xff00ff00;
    r[60] = 2;
    r[61] = 1;
    handles |= 0x1300ULL << 32;
    ASSERT_TRUE(run(0x03693c5a1f000000ULL));
    EXPECT_EQ(r[1], 0x3f800000u);
    handles = 0x10001800;
    r[62] = 1;
    r[63] = 3 << 16;
    r[1] = 0;
    ASSERT_TRUE(run(0x03693c5c1f000c00ULL)); // S,T,layer,packed offsets
    EXPECT_EQ(r[1], 0x3f800000u);
    r[62] = 2;
    EXPECT_FALSE(run(0x03693c5c1f000c00ULL)); // layer
    r[62] = 1;
    r[63] = 4 << 16;
    EXPECT_FALSE(run(0x03693c5c1f000c00ULL)); // sample
    r[60] = 0x00010002;
    r[61] = 0x00010003;
    ASSERT_TRUE(run(0x0386042b00023dbcULL)); // LEA_TEX_IMM
    EXPECT_EQ(r[4], 256u + 4 * index);
    r[0] = 0x3f800000;
    r[1] = 0;
    ASSERT_TRUE(run(0x3f12008c32860084ULL));
    EXPECT_EQ(data[index], 0xff0000ffu);
    r[0] = 0;
    ASSERT_TRUE(run(0x0386000c32023dbcULL)); // LD_TEX_IMM
    EXPECT_EQ(r[0], 0x3f800000u);
    r[61] = 0x00010004;
    EXPECT_FALSE(run(0x0386042b00023dbcULL));
    r[61] = 0x00020003;
    EXPECT_FALSE(run(0x0386000c32023dbcULL));
    EXPECT_EQ(stores, 1u);
    EXPECT_EQ(pixel_reads, 3u);
}

TEST_F(TmexImage, ArrayLayerDoesNotParticipateInFiltering)
{
    tex[6] = 1;
    data[0] = 0x000000ff;
    data[64] = 0x0000ff00;
    sam[0] &= ~(3u << 27);
    r[60] = r[61] = 0x3f000000;
    for (float index : {-2.f, 0.25f, 0.75f, 4.f}) {
        r[62] = tmex::fp::bits(index);
        ASSERT_TRUE(run(0x03513c5b1f000400ULL));
        EXPECT_EQ(r[0], index < 0.5f ? 0x3f800000u : 0u);
        EXPECT_EQ(r[1], index < 0.5f ? 0u : 0x3f800000u);
    }
    r[62] = 0x7fc00000;
    EXPECT_FALSE(run(0x03513c5b1f000400ULL));
    denied_address = 160;
    handles |= 1ULL << 44;
    EXPECT_FALSE(run(0x03513c5a1f000000ULL)); // plane DMA failed
    EXPECT_EQ(pixel_reads, 4u);
}

TEST_F(TmexImage, ArrayFetchSelectsLevelWithinLayer)
{
    tex[2] |= 1u << 16;
    tex[3] = 1u << 24;
    tex[4] = 1024;
    tex[6] = 1;
    // Only the fourth descriptor, layer 1 level 1, is mapped to a plane.
    other_plane[7] = 1; // 4x3 -> 2x1
    std::memcpy(data + 192 + 3 * 8, other_plane, sizeof(other_plane));
    data[65] = 0xff00ff00;
    r[60] = 1;
    handles |= 0x01001000ULL << 32;
    ASSERT_TRUE(run(0x03693c5a1f000000ULL));
    EXPECT_EQ(r[1], 0x3f800000u);
    handles = 0x10001800;
    r[62] = 1;
    r[63] = 1u << 24;
    r[1] = 0;
    ASSERT_TRUE(run(0x03693c5c1f000c00ULL));
    EXPECT_EQ(r[1], 0x3f800000u);
    r[60] = 2;
    EXPECT_FALSE(run(0x03693c5c1f000c00ULL)); // fits base but not selected level
    r[60] = 1;
    r[63] = 2u << 24;
    EXPECT_FALSE(run(0x03693c5c1f000c00ULL)); // level outside the view
    r[63] = 1u << 24;
    tex[3] |= 1u << 13;
    EXPECT_FALSE(run(0x03693c5c1f000c00ULL)); // multisample with mip levels
    EXPECT_EQ(pixel_reads, 2u);
}

TEST_F(TmexImage, ExplicitLodNearestAndTrilinear)
{
    constexpr uint64_t sample = 0x03513c5b1f008000ULL;
    tex[2] |= 1u << 16;
    tex[3] = 1u << 24;
    other_plane[7] = 1;
    data[0] = 0xff0000ff;
    data[64] = 0xff00ff00;
    sam[0] |= 1u << 25;
    sam[1] = 1u << 24;
    for (int fixed : {-256, 0, 128, 129, 256, 512}) {
        r[62] = uint16_t(fixed);
        ASSERT_TRUE(run(sample));
        EXPECT_EQ(r[0], fixed <= 128 ? 0x3f800000u : 0u);
        EXPECT_EQ(r[1], fixed > 128 ? 0x3f800000u : 0u);
    }
    sam[0] |= 3u << 30;
    r[62] = 64;
    ASSERT_TRUE(run(sample));
    EXPECT_EQ(r[0], 0x3f400000u);
    EXPECT_EQ(r[1], 0x3e800000u);
    denied_address = 160;
    r[0] = 0xabcdef;
    EXPECT_FALSE(run(sample));
    EXPECT_EQ(r[0], 0xabcdefu); // failed second read does not commit first
    sam[1] = 0;
    ASSERT_TRUE(run(sample));
    EXPECT_EQ(r[0], 0x3f800000u);
    EXPECT_FALSE(run(0x03513c5a1f002000ULL)); // implicit LOD
}

TEST_F(TmexImage, FetchIndividualSamplesOfATiledColorAttachment)
{
    // v15 4x Generic Plane. At (0,1) the U-interleaved index is 3 in
    // every layer. Each sample contains a different one-hot RGBA value.
    tex[2] |= 0x1000;
    tex[3] = 2u << 13;
    plane[0] = 0x0200011a;
    plane[1] = 4096;
    plane[4] = plane[6] = 1024;
    r[60] = 0;
    r[61] = 1;
    tmex::image::DescriptorCache cache;
    for (unsigned s = 0; s < 4; ++s) {
        data[3 + 256 * s] = 255u << (8 * s);
        handles = 0x10001800ULL | (uint64_t(s) << 40);
        ASSERT_TRUE(run(0x03693c5a1f000000ULL, &cache));
        for (unsigned c = 0; c < 4; ++c) {
            EXPECT_EQ(r[c], c == s ? 0x3f800000u : 0u);
        }
    }
    r[6] = 0x10001800;
    r[2] = r[3] = 1;
    r[4] = 0x000200ff; // staged sample 2, x - 1
    ASSERT_TRUE(run(0x2368025b5f020886ULL, &cache));
    EXPECT_EQ(r[2], 0u);
    EXPECT_EQ(r[4], 0x3f800000u);
    EXPECT_EQ(pixel_reads, 5u);
    EXPECT_EQ(stores, 0u);
}

TEST_F(TmexImage, FetchStencilReadsOnlyTheSelectedSample)
{
    // Mesa's S8 GRBA interchange paired with X24S8 or S8 clumps.
    constexpr uint64_t fetch = 0x03693c5a1f000000ULL;
    tex[0] = 0x17400822;
    tex[2] = 0x1000;
    tex[3] = 2u << 13;
    r[61] = 1;
    for (unsigned bytes : {4u, 1u}) {
        plane[0] = bytes == 4 ? 0x1400011a : 0x1600011a;
        plane[1] = 1024 * bytes;
        plane[4] = plane[6] = 256 * bytes;
        for (unsigned s = 0; s < 4; ++s) {
            reinterpret_cast<uint8_t*>(data)[(4 + 256 * s) * bytes - 1] = 0xa0 + s;
            handles = 0x10001800ULL | (uint64_t(s) << 40);
            ASSERT_TRUE(run(fetch));
            EXPECT_EQ(r[0], 0xa0 + s);
        }
        --plane[1];
        EXPECT_FALSE(run(fetch));
    }
    plane[0] = 0x0000011a; // RAW8 is not an S8 clump
    plane[1] = 1024;
    EXPECT_FALSE(run(fetch));
    EXPECT_EQ(pixel_reads, 8u);
}

TEST_F(TmexImage, FetchHighestSampleAndRejectInvalidLayerGeometry)
{
    constexpr uint64_t fetch = 0x03693c5a1f000000ULL;
    r[60] = 2;
    r[61] = 1;
    plane[6] = 96;
    for (unsigned log2 = 1; log2 <= 4; ++log2) {
        const unsigned last = (1u << log2) - 1;
        tex[3] = log2 << 13;
        plane[1] = (last + 1) * plane[6];
        data[last * 24 + 10] = 0xff00ffff;
        handles = 0x10001800ULL | (uint64_t(last) << 40);
        ASSERT_TRUE(run(fetch));
        EXPECT_EQ(r[0], 0x3f800000u);
        EXPECT_EQ(r[3], 0x3f800000u);
        handles += 1ULL << 40;
        EXPECT_FALSE(run(fetch));
    }
    handles = 0x10001800;
    plane[6] = 64;
    EXPECT_FALSE(run(fetch)); // overlapping slices
    plane[6] = 96;
    plane[1] = 15 * 96 + 79;
    EXPECT_FALSE(run(fetch)); // truncated last sample, even when reading sample 0
    plane[1] = 32 * 96;
    tex[3] = 5u << 13;
    EXPECT_FALSE(run(fetch)); // 32 samples
    tex[3] = 1u << 13;
    EXPECT_FALSE(run(0x03513c5a1f000000ULL)); // ordinary filtered sample
    EXPECT_EQ(pixel_reads, 4u);
}

TEST_F(TmexImage, SingleChannelUnsignedImage)
{
    // Khronos test_basic image_r8, CL_R + CL_UNSIGNED_INT8, row padding.
    const uint32_t format = (131u << 12) | 16; // R8UI.RGB1
    tex[0] = (format << 10) | 0x22;
    plane[0] = 0x21a;
    plane[1] = 24;
    plane[4] = 8;
    r[60] = r[61] = tmex::fp::bits(1.5f);
    data[2] = 0xaabbccdd;
    ASSERT_TRUE(run(0x03513c5a1f000000ULL));
    EXPECT_EQ(r[0], 0xccu);
    EXPECT_EQ(r[1], 0u);
    EXPECT_EQ(r[2], 0u);
    EXPECT_EQ(r[3], 1u);
    r[60] = 0x10001;
    ASSERT_TRUE(run(0x0386042b0002c0bcULL));
    r[0] = 0x13;
    ASSERT_TRUE(run(0x3f12008106860084ULL)); // ST_CVT.u32
    EXPECT_EQ(data[2], 0xaabb13ddu);
    r[0] = 0;
    r[1] = 0xfeed;
    ASSERT_TRUE(run(0x0312000106060004ULL)); // LD_CVT.u32
    EXPECT_EQ(r[0], 0x13u);
    EXPECT_EQ(r[1], 0xfeedu);
}

TEST_F(TmexImage, CubeFaceSelectionAndSample)
{
    const float s[] = { -3, 3, 1, 1, 1, -1 };
    const float t[] = { -2, -2, 3, -3, -2, -2 };
    for (unsigned face = 0; face < 6; ++face) {
        for (unsigned i = 0; i < 3; ++i) r[i] = tmex::fp::bits(float(i + 1));
        r[face / 2] = tmex::fp::bits(face & 1 ? -4.f : 4.f);
        ASSERT_TRUE(run(0x0178030300020100ULL)); // CUBEFACE1
        ASSERT_TRUE(run(0x0178040340020100ULL)); // CUBEFACE2_V9
        ASSERT_TRUE(run(0x01780503c0040002ULL)); // CUBE_SSEL (z,x,face)
        ASSERT_TRUE(run(0x01780603c1040201ULL)); // CUBE_TSEL (y,z,face)
        EXPECT_EQ(r[3], tmex::fp::bits(4));
        EXPECT_EQ(r[4], face << 29);
        EXPECT_EQ(r[5], tmex::fp::bits(s[face]));
        EXPECT_EQ(r[6], tmex::fp::bits(t[face]));
    }
    r[4] = 6u << 29;
    EXPECT_FALSE(run(0x01780503c0040002ULL));
    tex[0] &= ~0x70u;
    tex[1] = other_plane[7] = 0x00030003;
    other_plane[1] = 128;
    sam[0] |= 1u << 25;
    r[60] = (1u << 29) | (tmex::fp::bits(.25f) & 0x1fffffffu);
    r[61] = tmex::fp::bits(.125f);
    data[65] = 0x000000ff;
    ASSERT_TRUE(run(0x03513c5a3f000000ULL)); // -X face, x=1, y=0
    EXPECT_EQ(r[0], tmex::fp::bits(1));
}

TEST_F(TmexImage, GatherAndBilinearFiltering)
{
    data[0] = 0x100;
    data[1] = 0x2ff;
    data[8] = 0x300;
    data[9] = 0x4ff;
    r[60] = r[61] = tmex::fp::bits(1);
    ASSERT_TRUE(run(0x03713c5a1f004000ULL)); // TEX_GATHER.gather4_g
    const float order[] = { 3, 4, 2, 1 };
    for (unsigned i = 0; i < 4; ++i) EXPECT_EQ(r[i], tmex::fp::bits(order[i] / 255.f));
    sam[0] &= ~(3u << 27); // LINEAR min + mag
    ASSERT_TRUE(run(0x03513c5a1f000000ULL));
    EXPECT_EQ(r[0], tmex::fp::bits(.5f));
    r[60] = tmex::fp::bits(.75f);
    ASSERT_TRUE(run(0x03513c5a1f000000ULL));
    EXPECT_EQ(r[0], tmex::fp::bits(.25f));
    tex[0] = (155u << 22) | 0x22; // integer filtering is not supported
    EXPECT_FALSE(run(0x03513c5a1f000000ULL));
}

TEST_F(TmexImage, RepeatMirrorAndBorder)
{
    constexpr uint64_t sample = 0x03513c5a1f000000ULL;
    data[1] = 0x000000ff;
    data[3] = 0x0000ff00;
    sam[0] = 0x1e089901; // normalized repeat S
    r[60] = tmex::fp::bits(-.25f);
    ASSERT_TRUE(run(sample));
    EXPECT_EQ(r[1], tmex::fp::bits(1));
    sam[0] = 0x1e0c9901; // normalized mirrored repeat S
    ASSERT_TRUE(run(sample));
    EXPECT_EQ(r[0], tmex::fp::bits(1));
    sam[0] = 0x1c0b9901; // unnormalized clamp to border S
    sam[4] = tmex::fp::bits(.75f);
    ASSERT_TRUE(run(sample));
    EXPECT_EQ(r[0], tmex::fp::bits(.75f));
    r[60] = 0;
    sam[0] &= ~(3u << 27);
    ASSERT_TRUE(run(sample));
    EXPECT_EQ(r[0], tmex::fp::bits(.375f));
}

TEST_F(TmexImage, BorderRespectsImageChannels)
{
    r[60] = tmex::fp::bits(-2.f);
    sam[0] = 0x1c0b9901;
    sam[4] = 7;
    sam[5] = 8;
    for (unsigned channels : {1u, 2u, 4u}) {
        tex[0] = ((195u + 8 * (channels - 1)) << 22) | (channels < 4 ? 16u << 10 : 0) | 0x22;
        ASSERT_TRUE(run(0x03513c5a1f000000ULL));
        EXPECT_EQ(r[0], 7u);
        EXPECT_EQ(r[1], channels == 1 ? 0u : 8u);
        EXPECT_EQ(r[3], channels == 4 ? 0u : 1u);
    }
    EXPECT_EQ(pixel_reads, 0u);
}

TEST_F(TmexImage, DualTextureAtomicResult)
{
    handles |= 0x08001800ULL << 32; // table 1 + sampler table 3
    data[0] = 0xff0000ff;
    data[64] = 0x00ffff00;
    const uint64_t dual = 0x03493c7a1f000000ULL;
    ASSERT_TRUE(run(dual));
    for (unsigned i = 0; i < 8; ++i)
        EXPECT_EQ(r[i], tmex::fp::bits((i == 0 || i == 3 || i == 5 || i == 6) ? 1.f : 0.f));
#if defined(__FLT16_MANT_DIG__)
    ASSERT_TRUE(run(0x03413c6a1f000000ULL)); // 32-bit primary + packed 16-bit secondary
    EXPECT_EQ(r[4], 0x3c000000u);
    EXPECT_EQ(r[5], 0x00003c00u);
#endif
    other_plane[1] = 1; // bad second descriptor
    r[0] = r[4] = 0xdeadbeef;
    EXPECT_FALSE(run(dual));
    EXPECT_EQ(r[0], 0xdeadbeefu);
    EXPECT_EQ(r[4], 0xdeadbeefu);
}

TEST_F(TmexImage, PerDispatchMetadataCache)
{
    constexpr uint64_t sample = 0x03513c5a1f000000ULL;
    tmex::image::DescriptorCache dispatch;
    for (unsigned i = 0; i < 256; ++i) {
        data[0] = i;
        ASSERT_TRUE(run(sample, &dispatch));
        EXPECT_EQ(r[0], tmex::fp::bits(i / 255.f));
    }
    EXPECT_EQ(descriptor_reads, 5u); // 2 resources, sampler, texture, plane
    EXPECT_EQ(pixel_reads, 256u);
    denied_address = 256;
    EXPECT_FALSE(run(sample, &dispatch)); // a later DMA failure is observable
    EXPECT_EQ(pixel_reads, 257u);
    denied_address = 128;
    tmex::image::DescriptorCache next;
    EXPECT_FALSE(run(sample, &next)); // new dispatch must reload plane
    EXPECT_EQ(descriptor_reads, 10u);
    denied_address = UINT64_MAX;
    plane[2] = 512;
    data[64] = 0xff00;
    ASSERT_TRUE(run(sample, &next)); // previously failed read did not populate the cache
    EXPECT_EQ(descriptor_reads, 11u);
    EXPECT_EQ(r[0], 0u);
    EXPECT_EQ(r[1], tmex::fp::bits(1));
}

TEST_F(TmexImage, MetadataTagCollision)
{
    tmex::image::DescriptorCache::Line<uint32_t, 8> slot;
    uint32_t words[8] {};
    unsigned reads = 0;
    auto access = [&](uint64_t va, void* p, size_t n, bool store, bool exec) {
        ++reads;
        if (store || exec || n != 32) return false;
        std::memcpy(p, &va, sizeof(va));
        return va != 128;
    };
    ASSERT_TRUE(tmex::image::metadata(access, base, words, &slot));
    EXPECT_EQ(words[1], 1u);
    EXPECT_FALSE(tmex::image::metadata(access, 128, words, &slot));
    ASSERT_TRUE(tmex::image::metadata(access, base, words, &slot));
    EXPECT_EQ(words[1], 1u);
    ASSERT_TRUE(tmex::image::metadata(access, 2 * base, words, &slot));
    EXPECT_EQ(words[1], 2u);
    EXPECT_EQ(reads, 3u);
}

TEST_F(TmexImage, ExplicitDerivativeLod)
{
    sam[0] |= 1u << 25;
    r[60] = tmex::fp::bits(.5f); // dSdx * 4 = 2
    r[63] = tmex::fp::bits(.25f); // dTdy * 3 = .75
    ASSERT_TRUE(run(0x03613c441100e000ULL)); // TEX_GRADIENT.r
    EXPECT_EQ(r[0], 0x100u);
    r[60] = tmex::fp::bits(.125f);
    r[63] = 0;
    ASSERT_TRUE(run(0x03613c441100e000ULL));
    EXPECT_EQ(r[0], 0xff00u);
    EXPECT_FALSE(run(0x03613c4c1300e000ULL)); // opaque descriptor fields
    EXPECT_FALSE(run(0x03613c4211004000ULL)); // implicit quad derivatives
}

TEST_F(TmexImage, SignedAndUnsignedIntegerConversion)
{
    r[4] = 256;
    r[5] = 1;
    r[6] = 219 << 12; // RGBA8I
    r[0] = -128;
    r[1] = -1;
    r[2] = 0;
    r[3] = 127;
    ASSERT_TRUE(run(0x3f12008c34860084ULL));
    EXPECT_EQ(data[0], 0x7f00ff80u);
    r[0] = r[1] = 0;
    ASSERT_TRUE(run(0x0312000c34060004ULL));
    EXPECT_EQ(r[0], 0xffffff80u);
    EXPECT_EQ(r[1], UINT32_MAX);
    r[6] = 156 << 12; // RGBA16UI
    r[0] = 65535;
    r[1] = 0xabcd;
    ASSERT_TRUE(run(0x3f12008c36860084ULL));
    EXPECT_EQ(data[0], 0xabcdffffu);
    EXPECT_EQ(data[1], 0x007f0000u);
    EXPECT_FALSE(run(0x0312000c34060004ULL)); // register format mismatch
    ASSERT_TRUE(run(0x0312000c36060004ULL));
    EXPECT_EQ(r[1], 0xabcdu);
}

TEST_F(TmexImage, SignedNormalizedAndHalfFloat)
{
    r[4] = 256;
    r[5] = 1;
    r[6] = 123 << 12; // RGBA8 SNORM
    data[0] = 0x7f008180;
    ASSERT_TRUE(run(0x0312000c32060004ULL));
    EXPECT_EQ(r[0], 0xbf800000u);
    EXPECT_EQ(r[1], 0xbf800000u);
    EXPECT_EQ(r[3], 0x3f800000u);
    r[1] = 0xbf000000; // -0.5 * 127 rounds to -64
    ASSERT_TRUE(run(0x3f12008c32860084ULL));
    EXPECT_EQ(data[0], 0x7f00c081u);
    r[6] = 223 << 12; // RGBA16F
#if defined(__FLT16_MANT_DIG__)
    ASSERT_TRUE(run(0x3f12008c32860084ULL));
    EXPECT_EQ(data[0], 0xb800bc00u);
    EXPECT_EQ(data[1], 0x3c000000u);
    r[1] = 0;
    ASSERT_TRUE(run(0x0312000c32060004ULL));
    EXPECT_EQ(r[1], 0xbf000000u);
#else
    EXPECT_FALSE(run(0x3f12008c32860084ULL));
#endif
}

TEST_F(TmexImage, RejectInvalidPixelSizeBeforeDma)
{
    tmex::image::Pixel pixel {};
    uint32_t values[4] {};
    auto transfer = [](uint64_t, void*, size_t, bool, bool) {
        ADD_FAILURE() << "unexpected pixel DMA";
        return false;
    };
    for (auto n : {0u, 17u, 64u}) {
        pixel.bytes = n;
        EXPECT_FALSE(pixel.access(transfer, 64, 0, values, false));
        EXPECT_FALSE(pixel.access(transfer, 64, 0, values, true));
    }
}

TEST_F(TmexImage, RejectInvalidWithoutStore)
{
    r[60] = 0x00020003;
    ASSERT_TRUE(run(0x0386042b0002c0bcULL));
    readonly = true;
    EXPECT_FALSE(run(0x3f12008c32860084ULL));
    readonly = false;
    r[6] |= 1u << 22; // Raw
    EXPECT_FALSE(run(0x3f12008c32860084ULL));
    const uint64_t lea = 0x0386042b0002c0bcULL;
    r[60]++;
    EXPECT_FALSE(run(lea));
    r[60]--;
    plane[1] = 79; // last byte of texel outside plane
    EXPECT_FALSE(run(lea));
    plane[1] = 96;
    r[60] = 0;
    plane[4] = 12;
    EXPECT_FALSE(run(lea)); // row shorter than image width
    plane[4] = 32;
    plane[0] = 0x0200081a; // unsupported interleaving
    EXPECT_FALSE(run(lea));
    plane[0] = 0x0200021a;
    resource[1] = 31;
    EXPECT_FALSE(run(lea));
    resource[1] = 32;
    EXPECT_FALSE(run(lea | (1ULL << 20))); // index one
    EXPECT_FALSE(run(lea | (63ULL << 40))); // staging register overflow
    r[60] = 0;
    r[61] = 0;
    EXPECT_FALSE(run(0x03693c5a1f3f0000ULL)); // output register overflow
    EXPECT_FALSE(run(0x03693c5a1f000400ULL)); // missing array register
    EXPECT_FALSE(run(0x03693c1a1f000000ULL)); // 16-bit register width
    srt = base + 2;
    EXPECT_FALSE(run(lea));
    EXPECT_EQ(stores, 0u);
}

} // namespace
