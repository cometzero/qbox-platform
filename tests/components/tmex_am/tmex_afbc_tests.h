// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <gtest/gtest.h>
#include <tmex_framebuffer.h>

namespace {

class TmexAfbc : public ::testing::Test {
protected:
    static constexpr uint64_t base = 0x7fff00000000ULL;
    std::vector<uint32_t> ram = std::vector<uint32_t>(256 * 1024 / 4);
    uint64_t denied = 0;
    std::vector<uint64_t> writes;
    uint32_t rt[16] {0x04000000, 0x86888c99, 0x2801};
    uint32_t tex[8] {0x2ec00022, 0x000f000f, 0x1688};
    uint32_t plane[8] {0x2811006a, 1152, 0, 0x7fff, 16, 16, 0, 0x000f000f};
    tmex::Afbc frame;

    void SetUp() override
    {
        rt[9] = 0x7fff;
        rt[10] = 16;
        rt[11] = 128;
    }

    uint64_t limit() const { return base + ram.size() * 4; }

    bool fetch(unsigned x, unsigned y, uint32_t* rgba, unsigned z = 0)
    {
        const uint32_t xyz[] {x, y, z};
        tmex::image::Pixel pixel;
        return pixel.decode(tex[0] >> 10, true) &&
               tmex::image::fetch(*this, limit(), pixel, tex, plane, xyz, rgba);
    }

    struct Clear {
        tmex::SamplePattern samples;
        float depth_clear = 1.f;
        std::vector<float> depth;
        std::vector<uint8_t> stencil;
        bool color_cleared = false;
        uint8_t clear_color[4] {};
        template <typename Memory>
        bool preload_frame(Memory&, const uint32_t*) { return false; }
        template <typename Memory, typename Pixel>
        bool rasterize(Memory&, unsigned, unsigned, Pixel&, const bool*) { return true; }
    };

public:
    bool operator()(uint64_t va, void* data, size_t n, bool write, bool exec)
    {
        if (exec || va == denied || !n) return false;
        if (va == 64 && !write && n == sizeof(rt)) {
            std::memcpy(data, rt, n);
            return true;
        }
        if (va < base || va >= limit() || n > limit() - va) return false;
        auto* address = reinterpret_cast<uint8_t*>(ram.data()) + (va - base);
        if (write) {
            writes.push_back(va);
            std::memcpy(address, data, n);
        } else std::memcpy(data, address, n);
        return true;
    }
};

TEST_F(TmexAfbc, FragmentClearPublishesSolidHeaderAndTextureCanSampleIt)
{
    rt[1] = 0x86888d99;
    rt[10] = 1024;
    rt[11] = 4096;
    plane[0] |= 1u << 19;
    plane[1] = 4096 + 64 * 1024;
    plane[4] = plane[5] = 1024;
    uint32_t r[56] {};
    r[29] = r[30] = tex[1];
    r[38] = 64;
    std::fill(rt + 12, rt + 16, 0xff0000ff);
    ram[1024] = 0x12345678;
    Clear empty;
    ASSERT_TRUE(tmex::Framebuffer::render(*this, r, 0x0e000000381c0000ULL, empty));
    ASSERT_EQ(writes.size(), 1u);
    EXPECT_EQ(writes[0], base);
    EXPECT_EQ(ram[0] | ram[1] | ram[3], 0u);
    EXPECT_EQ(ram[2], rt[12]);
    EXPECT_EQ(ram[1024], 0x12345678u);
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(15, 15, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(1.f));
    EXPECT_EQ(rgba[1] | rgba[2], 0u);
    EXPECT_EQ(rgba[3], tmex::fp::bits(1.f));
}

TEST_F(TmexAfbc, DepthStencilSparseGeometryAndInvalidReinitialization)
{
    for (unsigned bytes : {1u, 2u, 3u, 4u}) {
        EXPECT_TRUE(frame.init_zs(base, 32, 128, 12, 32, 32, bytes));
        EXPECT_TRUE(frame.init_zs(base, 1024, 4096, 13, 128, 128, bytes));
    }
    EXPECT_FALSE(frame.init_zs(base, 1024, 128, 13, 128, 128, 4));
    EXPECT_FALSE(frame.enabled());
    EXPECT_FALSE(frame.init_zs(base + 128, 1024, 4096, 13, 128, 128, 4));
    EXPECT_FALSE(frame.init_zs(base, 16, 128, 12, 32, 32, 4));
    EXPECT_FALSE(frame.init_zs(base, 32, 127, 12, 32, 32, 4));
    EXPECT_FALSE(frame.init_zs(base, 32, 128, 1, 32, 32, 4));
    EXPECT_FALSE(frame.init_zs(base, 1u << 27, 128, 12, 32, 32, 4));
    EXPECT_FALSE(frame.init_zs((1ULL << 48) - 128, 32, 128, 12, 32, 32, 1));
    for (unsigned bytes : {0u, 5u, 8u}) {
        ASSERT_TRUE(frame.init_zs(base, 32, 128, 12, 32, 32, 4));
        EXPECT_FALSE(frame.init_zs(base, 32, 128, 12, 32, 32, bytes));
        EXPECT_FALSE(frame.enabled());
    }
}

TEST_F(TmexAfbc, PackedDepthUsesThreeBytePixels)
{
    // pan_resource.c lowers AFBC Z24X8 to Z24_UNORM_PACKED. Derive
    // RGB8 from Cfg4 plain RGBA8 H00 by removing the opaque alpha
    // nibble (bits 12..15) in each subblock, preserving byte padding.
    const uint8_t encoded[] {
        0x44, 0xf4, 0xff, 0xff, 0x0f, 0, 0, 0, 0x0a, 0x83, 0xc2, 0xa0,
        0x30, 0x85, 0x29, 0x4c, 0x61, 0x0a, 0x53, 0x98, 0xc2, 0x14, 0xa6,
        0x30, 0x85, 0x29, 0x4c, 0x61, 0x0a, 0x03, 0xff, 0x0f, 0, 0, 0
    };
    plane[0] = (9u << 26) | 0x10006a;
    plane[1] = 128 + 256 * 3;
    ASSERT_TRUE(frame.init_zs(base, 16, 128, 12, 16, 16, 3));
    std::vector<uint8_t> pixels(256 * 3), mask(256, 1);
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x)
            std::memset(&pixels[((y + 4) * 16 + 4 + x) * 3], 4 * y + x, 3);
    ASSERT_TRUE(frame.store(*this, pixels.data(), mask.data()));
    EXPECT_EQ(ram[0], 128u);
    EXPECT_EQ(ram[1], 0x15eu);
    EXPECT_EQ(ram[2] | ram[3], 0u);
    EXPECT_EQ(std::memcmp(ram.data() + 32, encoded, sizeof(encoded)), 0);
    uint8_t raw[4] {0, 0, 0, 0x55};
    uint32_t xyz[3] {};
    auto sample = [&] { return tmex::Afbc::read(*this, limit(), plane, tex, xyz, 3, 3, raw); };
    EXPECT_FALSE(tmex::Afbc::read(*this, limit(), plane, tex, xyz, 4, 4, raw));
    std::fill(mask.begin(), mask.end(), 0);
    mask[69] = 1;
    pixels[69 * 3 + 1] = 91;
    ASSERT_TRUE(frame.store(*this, pixels.data(), mask.data()));
    for (unsigned p = 0; p < 256; ++p) {
        xyz[0] = p % 16;
        xyz[1] = p / 16;
        ASSERT_TRUE(sample());
        EXPECT_EQ(std::memcmp(raw, &pixels[3 * p], 3), 0);
        EXPECT_EQ(raw[3], 0x55);
    }
    plane[0] |= 1u << 19;
    plane[1] = 4096 + 64 * 256 * 3;
    plane[4] = plane[5] = 1024;
    ASSERT_TRUE(frame.init_zs(base, 1024, 4096, 13, 16, 16, 3));
    std::fill(mask.begin(), mask.end(), 1);
    for (unsigned i = 0; i < pixels.size(); ++i) pixels[i] = 1 + i % 3;
    ASSERT_TRUE(frame.store(*this, pixels.data(), mask.data()));
    EXPECT_EQ(ram[0] | ram[1] | ram[3], 0u);
    EXPECT_EQ(ram[2], 0x030201u);
    ASSERT_TRUE(sample());
    EXPECT_EQ(std::memcmp(raw, pixels.data(), 3), 0);
    ram[2] |= 1u << 24;
    EXPECT_FALSE(sample());
}

TEST_F(TmexAfbc, CompressedStencilViewsSelectR8AndPackedHighByte)
{
    // Cfg4 R8 H00 and plain RGBA8 H13 captures contain 0..15 in
    // their first and last bytes respectively. Mesa pan_afbc.h maps
    // the stencil views to these same storage formats.
    const uint8_t s8[] {0xf4, 0x0f, 0, 0x0a, 0x53, 0x98, 0xc2, 0x14, 0xa6, 0x30, 0x0f, 0};
    const uint8_t x24s8[] {0xff, 0x4f, 0xff, 0, 0, 0, 0, 0xa0, 0x30, 0x85,
                           0x29, 0x4c, 0x61, 0x0a, 3, 0xff, 0xef, 0, 0, 0};
    for (bool packed : {false, true}) {
        const unsigned bytes = packed ? 4 : 1;
        const uint32_t mode = ((packed ? 15u : 14u) << 26) | 0x10006a;
        plane[0] = mode;
        plane[1] = 128 + 256 * bytes;
        rt[2] = 0x2803;
        ASSERT_TRUE(frame.init(rt, 16, 16, 4)); // Do not inherit split or YTR.
        ASSERT_TRUE(frame.init_zs(base, 16, 128, 12, 16, 16, bytes));
        std::vector<uint8_t> pixels(256 * bytes), mask(256, 1);
        for (unsigned y = 0; y < 16; ++y)
            for (unsigned x = 0; x < 16; ++x) {
                const bool first = x >= 4 && x < 8 && y >= 4 && y < 8;
                pixels[(y * 16 + x + 1) * bytes - 1] =
                    first ? (y - 4) * 4 + x - 4 : packed ? 255 : 0;
            }
        ASSERT_TRUE(frame.store(*this, pixels.data(), mask.data()));
        EXPECT_EQ(ram[0], 128u);
        EXPECT_EQ(ram[1], packed ? 0x14fu : 0x8au);
        EXPECT_EQ(ram[2] | ram[3], 0u);
        EXPECT_EQ(std::memcmp(ram.data() + 32, packed ? x24s8 : s8,
                              packed ? sizeof(x24s8) : sizeof(s8)), 0);
        uint8_t value;
        uint32_t xyz[3] {};
        auto sample = [&] { return tmex::Afbc::read_stencil(*this, limit(), plane, tex, xyz, value); };
        for (unsigned p = 0; p < 256; ++p) {
            xyz[0] = p % 16;
            xyz[1] = p / 16;
            ASSERT_TRUE(sample());
            EXPECT_EQ(value, pixels[(p + 1) * bytes - 1]);
        }
        value = 0x5a;
        for (unsigned bit : {8u, 16u, 17u}) {
            plane[0] = mode | (1u << bit);
            EXPECT_FALSE(sample());
        }
        plane[0] = (packed ? 10u : 0u) << 26 | 0x10006a;
        EXPECT_FALSE(sample());
        plane[0] = mode;
        denied = base;
        EXPECT_FALSE(sample());
        denied = 0;
        EXPECT_EQ(value, 0x5a);
    }
}

TEST_F(TmexAfbc, PackedAndFloatSolidRawAndPartialUpdates)
{
    struct Case { unsigned mode, tile, writeback, id, bytes, red; };
    const Case formats[] {
        {1, 16, 16, 199, 2, 0x3c00},
        {5, 4, 20, 186, 2, 0xf00f},
        {6, 6, 28, 65, 2, 0x801f},
        {8, 17, 17, 207, 4, 0x3c00},
        {11, 2, 24, 67, 4, 0xc00003ff},
        {12, 20, 20, 89, 4, 0x3c0},
    };
    rt[10] = plane[4] = plane[5] = 1024;
    rt[11] = 4096;
    plane[1] = ram.size() * 4;
    for (const auto& f : formats) {
        SCOPED_TRACE(f.mode);
        rt[0] = f.tile << 26;
        rt[1] = 0x86888d01 | (f.writeback << 3);
        rt[2] = f.mode << 10;
        plane[0] = (f.mode << 26) | 0x18006a;
        const unsigned order = f.tile >= 16 ? 16 : 0;
        tex[0] = (f.id << 22) | (order << 10) | 0x22;
        ASSERT_TRUE(frame.init(rt, 16, 16, f.bytes));
        std::vector<uint8_t> pixels(256 * f.bytes), mask(256, 1);
        for (unsigned i = 0; i < 256; ++i)
            std::memcpy(pixels.data() + i * f.bytes, &f.red, f.bytes);
        ASSERT_TRUE(frame.store(*this, pixels.data(), mask.data()));
        ASSERT_EQ(ram[0] | ram[1] | ram[3], 0u);
        ASSERT_EQ(ram[2], f.red);
        uint32_t v[4];
        ASSERT_TRUE(fetch(0, 0, v));
        EXPECT_EQ(v[0], tmex::fp::bits(1.f));
        EXPECT_EQ(v[1] | v[2], 0u);
        EXPECT_EQ(v[3], tmex::fp::bits(1.f));
        std::fill(mask.begin(), mask.end(), 0);
        mask[255] = 1;
        std::fill(pixels.begin(), pixels.end(), 0);
        ASSERT_TRUE(frame.store(*this, pixels.data(), mask.data()));
        ASSERT_EQ(ram[0], 4096u);
        ASSERT_TRUE(fetch(15, 15, v));
        EXPECT_EQ(v[0] | v[1] | v[2], 0u);
        ASSERT_TRUE(fetch(14, 15, v));
        EXPECT_EQ(v[0], tmex::fp::bits(1.f));
        ram[1] = 2; // A variable-length code has no supported decoder here.
        EXPECT_FALSE(fetch(4, 4, v));
    }
}

TEST_F(TmexAfbc, SrgbOpaqueAndAlphaViewsFilterInLinearSpace)
{
    tex[0] = (187u << 22) | (1u << 30) | (20u << 10) | 0x22; // BGR1, sRGB
    tex[1] = plane[7] = 0x000f001f;
    plane[4] = plane[5] = 32;
    ram[2] = 0x071080ff;
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(0, 0, rgba));
    float out[4];
    std::memcpy(out, rgba, sizeof(out));
    EXPECT_NEAR(out[0], 0.0051815f, 1e-6f);
    EXPECT_NEAR(out[1], 0.2158605f, 1e-6f);
    EXPECT_EQ(out[2], 1.f);
    EXPECT_EQ(out[3], 1.f);
    tex[0] &= ~(16u << 10); // BGRA
    ASSERT_TRUE(fetch(0, 0, rgba));
    EXPECT_EQ(rgba[3], tmex::fp::bits(7.f / 255));
    ram[2] = 0xff000000;
    ram[6] = 0xffffffff;
    const uint32_t uv[] {tmex::fp::bits(16.f), tmex::fp::bits(1.5f), 0};
    const unsigned extent[] {32, 16, 1};
    const uint32_t sampler[8] {0x00099901}; // linear, no coordinate normalization
    tmex::image::Pixel p;
    EXPECT_FALSE(p.decode(tex[0] >> 10)); // Not a storage format.
    ASSERT_TRUE(p.decode(tex[0] >> 10, true));
    ASSERT_TRUE(tmex::image::sample(*this, limit(), p, tex, plane, sampler, extent,
                                    uv, 2, -1, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(0.5f));
    EXPECT_EQ(rgba[3], tmex::fp::bits(1.f));
}

TEST_F(TmexAfbc, RawSubblocksAndPartialUpdatesPreservePixels)
{
    ASSERT_TRUE(frame.init(rt, 16, 16, 4));
    std::vector<uint32_t> pixels(256, 0xff010203);
    std::vector<uint8_t> mask(256, 1);
    auto store = [&] {
        return frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data());
    };
    ASSERT_TRUE(store());
    std::fill(mask.begin(), mask.end(), 0);
    ASSERT_TRUE(store());
    // Untiled AB24 lacks AFBC_FORMAT_MOD_SC. A uniform clear needs
    // a body, unlike the tiled target used in the previous clear test.
    ASSERT_EQ(writes.size(), 2u);
    EXPECT_EQ(writes[0], base + 128);
    EXPECT_EQ(writes[1], base);
    EXPECT_EQ(ram[0], 128u);
    EXPECT_NE(ram[1] & 63, 0u);
    // Repeat the incompressible 4x4 from the Cfg4 gradient probe.
    // This forces a real raw payload instead of a compressed constant.
    for (unsigned i = 0; i < 256; ++i) {
        const unsigned p = (i & 3) + ((i >> 2) & 12);
        pixels[i] = ((p * 13 + 7) % 251) | (((p * 79 + 4) % 241) << 8) |
                    (((p * 103 + 7) % 239) << 16) | (((p * 87 + 3) % 233) << 24);
    }
    std::fill(mask.begin(), mask.end(), 1);
    pixels[0] = 0xff556677;
    ASSERT_TRUE(store());
    ASSERT_EQ(writes.size(), 4u);
    EXPECT_EQ(writes[2], base + 128);
    EXPECT_EQ(writes[3], base);
    EXPECT_EQ(ram[0], 128u);
    // Only subblocks 0, 2 and 3 differ from their predecessors.
    EXPECT_EQ(ram[1], 0x00041001u);
    EXPECT_EQ(ram[2] | ram[3], 0u);
    EXPECT_EQ(ram[32 + 16], pixels[0]);
    EXPECT_EQ(ram[32 + 17], pixels[1]);
    EXPECT_EQ(ram[32 + 48], 0u);
    std::fill(mask.begin(), mask.end(), 0);
    mask[255] = 1;
    pixels[255] = 0xff123456;
    ASSERT_TRUE(store());
    EXPECT_EQ(ram[2], 0x10000000u); // subblock 10
    EXPECT_EQ(ram[3], 0x00000004u); // subblock 11
    EXPECT_EQ(ram[32 + 16], pixels[0]);
    EXPECT_EQ(ram[32 + 3 * 16 + 15], pixels[255]);
    for (unsigned i = 0; i < 256; ++i) {
        uint32_t rgba[4];
        ASSERT_TRUE(fetch(i % 16, i / 16, rgba));
        for (unsigned c = 0; c < 4; ++c)
            EXPECT_EQ(rgba[c], tmex::fp::bits(float((pixels[i] >> (8 * c)) & 255) / 255.f));
    }
}

TEST_F(TmexAfbc, VariableLengthsLocateOnlyRawSubblocksAndTheirCopies)
{
    // Constructed directly from the size fields in Arm US10430099B2,
    // figures 6-7. Subblocks 0,1 have 7-byte payloads as in Mesa's
    // Weston AFBCP dump. 2..4 are copies of 1. Slots 5 and 10 are raw
    // and begin at byte offsets 14 and 78, not rounded individually.
    ram[0] = 128;
    ram[1] = 0x400001c7;
    ram[2] = 0x10000000;
    ram[3] = 0;
    plane[1] = 128 + 144;
    auto* body = reinterpret_cast<uint8_t*>(ram.data()) + 128;
    body[14] = 255;
    body[78 + 1] = 255;
    uint32_t rgba[4];
    EXPECT_FALSE(fetch(4, 4, rgba)); // subblock 0
    EXPECT_FALSE(fetch(0, 0, rgba)); // subblock 2 copies compressed data
    ASSERT_TRUE(fetch(12, 0, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(1.f));
    ASSERT_TRUE(fetch(12, 4, rgba)); // subblock 6 copies 5
    EXPECT_EQ(rgba[0], tmex::fp::bits(1.f));
    ASSERT_TRUE(fetch(4, 8, rgba)); // 15 copies through to 10
    EXPECT_EQ(rgba[1], tmex::fp::bits(1.f));
    --plane[1]; // alignment applies to the complete payload
    EXPECT_FALSE(fetch(12, 0, rgba));
    plane[1] = 1152;
    ram[1] = 0x40000000; // zero initial size with nonzero payload pointer
    EXPECT_FALSE(fetch(12, 0, rgba));
}

TEST_F(TmexAfbc, PreserveUnknownSubblocksWithoutDecodingOrAliasingThem)
{
    ASSERT_TRUE(frame.init(rt, 16, 16, 4));
    std::vector<uint32_t> pixels(256, 0xff00ff00);
    std::vector<uint8_t> mask(256, 0);
    auto store = [&] {
        return frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data());
    };
    // A seven-byte subblock followed by fifteen copies, as in Mesa's
    // AFBCP header dump. The payload is deliberately opaque test data.
    const uint8_t original[] = { 0x21, 0x4a, 0x7c, 0x25, 0xea, 0x37, 0xb5 };
    auto* data = reinterpret_cast<uint8_t*>(ram.data()) + 128;
    ram[0] = 128;
    ram[1] = 7;
    std::memcpy(data, original, sizeof(original));
    mask[4 * 16 + 4] = 1;
    EXPECT_FALSE(store()); // One pixel would require the compressed neighbors.
    EXPECT_TRUE(writes.empty());
    for (unsigned y = 4; y < 8; ++y)
        for (unsigned x = 4; x < 8; ++x) mask[y * 16 + x] = 1;
    ASSERT_TRUE(store());
    // Overwriting subblock 0 makes the former copy in 1 the owner.
    EXPECT_EQ(ram[1], 6u | (7u << 6));
    EXPECT_EQ(ram[2] | ram[3], 0u);
    EXPECT_EQ(std::memcmp(data + (ram[1] & 63), original, sizeof(original)), 0);
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(4, 4, rgba));
    EXPECT_EQ(rgba[1], tmex::fp::bits(1.f));
    EXPECT_FALSE(fetch(0, 0, rgba));
    std::fill(mask.begin(), mask.end(), 0);
    mask[5 * 16 + 5] = 1;
    pixels[5 * 16 + 5] = 0xffff0000;
    ASSERT_TRUE(store());
    EXPECT_EQ(std::memcmp(data + (ram[1] & 63), original, sizeof(original)), 0);
    ASSERT_TRUE(fetch(5, 5, rgba));
    EXPECT_EQ(rgba[2], tmex::fp::bits(1.f));
    mask[0] = 1;
    EXPECT_FALSE(store()); // The last unresolved copy still needs a decoder.
    EXPECT_EQ(writes.size(), 4u);
    EXPECT_EQ(std::memcmp(data + (ram[1] & 63), original, sizeof(original)), 0);
}

TEST_F(TmexAfbc, RepackUnalignedExtentsAcrossBothHeaderWordBoundaries)
{
    ASSERT_TRUE(frame.init(rt, 16, 16, 4));
    // Lengths 7, 15, 17 and 31 in entries 0,5,10,15. Every other
    // subblock copies the previous one. Only entry 2 is overwritten.
    ram[0] = 128;
    ram[1] = 7u | (15u << 30);
    ram[2] = (15u >> 2) | (17u << 28);
    ram[3] = (17u >> 4) | (31u << 26);
    uint8_t src[70];
    for (unsigned i = 0; i < sizeof(src); ++i) src[i] = uint8_t(i + 1);
    auto* data = reinterpret_cast<uint8_t*>(ram.data()) + 128;
    std::memcpy(data, src, sizeof(src));
    std::vector<uint32_t> pixels(256, 0xff0000ff);
    std::vector<uint8_t> mask(256, 0);
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x) mask[y * 16 + x] = 1;
    ASSERT_TRUE(frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data()));
    EXPECT_EQ(ram[1], 7u | (6u << 12) | (7u << 18) | (15u << 30));
    EXPECT_EQ(ram[2], (15u >> 2) | (17u << 28));
    EXPECT_EQ(ram[3], (17u >> 4) | (31u << 26));
    EXPECT_EQ(std::memcmp(data, src, 7), 0);
    const uint8_t red[] {0xff, 0xef, 0x3f, 0xff, 0x01, 0x02};
    EXPECT_EQ(std::memcmp(data + 7, red, sizeof(red)), 0);
    EXPECT_EQ(std::memcmp(data + 13, src, sizeof(src)), 0);
    for (unsigned i = 83; i < 96; ++i) EXPECT_EQ(data[i], 0);
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(0, 0, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(1.f));
    EXPECT_FALSE(fetch(4, 0, rgba));
}

TEST_F(TmexAfbc, Cfg4YtrCompressedRedAcceptsSinglePixelChanges)
{
    // Cfg4 AB24 0x51, red with a blue pixel at (0,0). The first
    // six-byte red subblock is copied at 1. Entry 2 is a 34-byte
    // delta tree followed by another red literal and twelve copies.
    const uint8_t red[] {0xff, 0xef, 0x3f, 0xff, 0x01, 0x02};
    const uint8_t blue_dot[34] {
        0x8f, 0xe7, 0xa8, 0xa9, 0x3f, 0x00, 0x01, 0xf2, 0xff, 0xff,
        0x0f, 0x00, 0x00, 0xe0, 0xff, 0xff, 0xbf, 0x24, 0x49, 0x12
    };
    auto* data = reinterpret_cast<uint8_t*>(ram.data()) + 128;
    ram[0] = 128;
    ram[1] = 0x001a2006;
    std::memcpy(data, red, sizeof(red));
    std::memcpy(data + 6, blue_dot, sizeof(blue_dot));
    std::memcpy(data + 40, red, sizeof(red));
    uint32_t rgba[4];
    for (unsigned p = 0; p < 256; ++p) {
        ASSERT_TRUE(fetch(p % 16, p / 16, rgba));
        EXPECT_EQ(rgba[0], tmex::fp::bits(p ? 1.f : 0.f));
        EXPECT_EQ(rgba[1], 0u);
        EXPECT_EQ(rgba[2], tmex::fp::bits(p ? 0.f : 1.f));
        EXPECT_EQ(rgba[3], tmex::fp::bits(1.f));
    }
    ASSERT_TRUE(frame.init(rt, 16, 16, 4));
    uint32_t pixels[256] {0xff0000ff};
    uint8_t mask[256] {1};
    auto store = [&] { return frame.store(*this, reinterpret_cast<uint8_t*>(pixels), mask); };
    ASSERT_TRUE(store());
    EXPECT_EQ(ram[1], 6u);
    EXPECT_EQ(std::memcmp(data, red, 6), 0);
    pixels[0] = 0xffff0000;
    ASSERT_TRUE(store());
    EXPECT_EQ(ram[1], 0x001a2006u);
    EXPECT_EQ(ram[2] | ram[3], 0u);
    EXPECT_EQ(std::memcmp(data, red, 6), 0);
    EXPECT_EQ(std::memcmp(data + 6, blue_dot, 34), 0);
    EXPECT_EQ(std::memcmp(data + 40, red, 6), 0);
}

TEST_F(TmexAfbc, Cfg4OneBitAndExplicitAlphaGradients)
{
    // Independent 4x4 Cfg4 AB24 payloads. Entries 1..15 copy entry 0.
    const uint8_t bitmap[] {0xf0, 0xef, 0x55, 0, 0, 1, 0xaa, 0xaa, 2};
    const uint8_t alpha[] {0xff, 0x4f, 0xff, 0, 0, 1, 2, 0x80, 0xc2, 0x14, 0xa6,
                           0x30, 0x85, 0x29, 0x0c};
    const uint8_t plain[] {0x44, 0xe4, 0xff, 0xff, 0xff, 0, 0, 0, 0xa0, 0x30,
                           0x28, 0x0c, 0x0a, 0x53, 0x98, 0xc2, 0x14, 0xa6, 0x30, 0x85,
                           0x29, 0x4c, 0x61, 0x0a, 0x53, 0x98, 0xc2, 0x14, 0xa6, 0x30};
    struct Example { const uint8_t* payload; unsigned n; };
    const Example cases[] {{bitmap, sizeof(bitmap)}, {alpha, sizeof(alpha)}, {plain, sizeof(plain)}};
    auto* data = reinterpret_cast<uint8_t*>(ram.data()) + 128;
    for (const auto& e : cases) {
        if (e.payload == plain) {
            rt[2] &= ~1u;
            plane[0] &= ~(1u << 16);
        }
        ASSERT_TRUE(frame.init(rt, 16, 16, 4));
        ram[0] = 128;
        ram[1] = e.n;
        std::memcpy(data, e.payload, e.n);
        uint32_t pixels[256];
        uint8_t mask[256];
        for (unsigned p = 0; p < 256; ++p) {
            const unsigned i = (p & 3) + ((p >> 2) & 12);
            pixels[p] = e.payload == alpha ? i << 24 :
                        0xff000000u | (e.payload == bitmap ? i & 1 : i) * 0x010101u;
            mask[p] = 1;
            uint32_t rgba[4];
            ASSERT_TRUE(fetch(p % 16, p / 16, rgba));
            for (unsigned c = 0; c < 4; ++c)
                EXPECT_EQ(rgba[c], tmex::fp::bits(float((pixels[p] >> (8 * c)) & 255) / 255.f));
        }
        std::memset(data, 0xcc, e.n);
        ASSERT_TRUE(frame.store(*this, reinterpret_cast<uint8_t*>(pixels), mask));
        EXPECT_EQ(ram[1], e.n);
        EXPECT_EQ(ram[2] | ram[3], 0u);
        EXPECT_EQ(std::memcmp(data, e.payload, e.n), 0);
    }
}

TEST_F(TmexAfbc, Cfg4Rgb565FourByteConstants)
{
    // RG16 0x41 and 0x51. Each entry was an independent full-BO clear.
    rt[0] = 5u << 26;
    rt[1] = 0x880a8ca9;
    tex[0] = 0x10005022;
    struct Example { uint16_t color; uint32_t plain, ytr; };
    const Example cases[] {
        {0xf800, 0x03e003ff, 0xbf007fff},
        {0x07e0, 0x001f83ff, 0x0205ffff},
        {0x001f, 0x00007fff, 0x817c7fff},
        {0x42b1, 0x010ac7ff, 0x66f10fff},
        {0x10c5, 0x004317ff, 0x78fc4fff},
    };
    std::vector<uint8_t> mask(256, 1);
    for (unsigned ytr : {0u, 1u}) {
        plane[0] = 0x1010006a | (ytr << 16);
        rt[2] = 0x1000 | ytr;
        ASSERT_TRUE(frame.init(rt, 16, 16, 2));
        for (const auto& e : cases) {
            std::vector<uint16_t> pixels(256, e.color);
            ASSERT_TRUE(frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data()));
            EXPECT_EQ(ram[1], 4u);
            EXPECT_EQ(ram[2] | ram[3], 0u);
            EXPECT_EQ(ram[32], ytr ? e.ytr : e.plain);
            uint32_t rgba[4];
            ASSERT_TRUE(fetch(0, 0, rgba));
            EXPECT_EQ(rgba[0], tmex::fp::bits(float(e.color >> 11) / 31));
            EXPECT_EQ(rgba[1], tmex::fp::bits(float((e.color >> 5) & 63) / 63));
            EXPECT_EQ(rgba[2], tmex::fp::bits(float(e.color & 31) / 31));
        }
    }
}

TEST_F(TmexAfbc, RejectInvalidCompressedFieldsAndShortBodies)
{
    uint32_t rgba[4];
    ram[0] = 128;
    ram[1] = 6;
    auto* body = reinterpret_cast<uint8_t*>(ram.data()) + 128;
    const uint8_t red[] {0xff, 0xef, 0x3f, 0xff, 1, 2};
    std::memcpy(body, red, 6);
    ASSERT_TRUE(fetch(4, 4, rgba));
    denied = base + 128;
    EXPECT_FALSE(fetch(4, 4, rgba)); // DMA failure
    denied = 0;
    body[5] |= 0x80;
    EXPECT_FALSE(fetch(4, 4, rgba)); // nonzero tail
    body[5] = 2;
    body[2] = 255;
    EXPECT_FALSE(fetch(4, 4, rgba)); // invalid reconstructed red
    body[0] = 0xf9;
    EXPECT_FALSE(fetch(4, 4, rgba)); // nine bits in an eight-bit channel
    body[0] = 0xf0;
    EXPECT_FALSE(fetch(4, 4, rgba)); // negative quadrant width
    body[0] = 0xf4;
    body[2] = 0xff;
    EXPECT_FALSE(fetch(4, 4, rgba)); // truncated tree
    std::memcpy(body, red, 6);
    ram[1] = 7;
    EXPECT_FALSE(fetch(4, 4, rgba)); // one byte beyond the exact encoded length
    const uint8_t impossible[] {0xf0, 0xef, 1, 0, 0, 1, 0x3e};
    std::memcpy(body, impossible, sizeof(impossible));
    EXPECT_FALSE(fetch(4, 4, rgba)); // one-bit children all above the minimum
}

TEST_F(TmexAfbc, Cfg4WideRgbaGradientUsesIndependentSplitHalves)
{
    rt[2] |= 6;
    tex[1] = plane[7] = 0x0007001f;
    plane[0] |= (1u << 17) | (1u << 8);
    plane[5] = 32;
    ASSERT_TRUE(frame.init(rt, 32, 8, 4));
    uint32_t pixels[256];
    uint8_t mask[256];
    for (unsigned i = 0; i < 256; ++i) {
        const unsigned red = i / 128 * 8 + (i % 32) / 4;
        pixels[i] = 0xff000000 | ((red * 255 + 15) / 31);
        mask[i] = 1;
    }
    ASSERT_TRUE(frame.store(*this, reinterpret_cast<uint8_t*>(pixels), mask));
    EXPECT_EQ(ram[1], 0x86186186u);
    EXPECT_EQ(ram[2], 0x61861861u);
    EXPECT_EQ(ram[3], 0x18618618u);
    const uint8_t second[] {0xff, 0xef, 0x10, 0x42, 1, 2};
    EXPECT_EQ(std::memcmp(ram.data() + 32 + 128, second, 6), 0);
    for (unsigned i = 0; i < 256; ++i) {
        uint32_t rgba[4];
        ASSERT_TRUE(fetch(i % 32, i / 32, rgba));
        EXPECT_EQ(rgba[0], tmex::fp::bits(float(pixels[i] & 255) / 255));
    }
    plane[1] = 128 + 512 + 47;
    uint32_t rgba[4];
    EXPECT_FALSE(fetch(0, 4, rgba));
}


TEST_F(TmexAfbc, Cfg4SingleAndDualChannelTextureReads)
{
    // R8 and GR88, gradient 0..15 in each channel inside the first
    // 4x4. A zero-valued constant follows and covers the remaining area.
    const uint8_t red[] {0xf4, 0x0f, 0, 0x0a, 0x53, 0x98, 0xc2, 0x14,
                         0xa6, 0x30, 0x0f, 0};
    const uint8_t rg[] {0x44, 0xff, 0xff, 0, 0, 0xa0, 0x30, 0x28, 0x4c, 0x61,
                        0x0a, 0x53, 0x98, 0xc2, 0x14, 0xa6, 0x30, 0x85, 0x29,
                        0x0c, 0xff, 0, 0};
    ram[0] = 128;
    for (bool dual : {false, true}) {
        ram[1] = dual ? 0xd4 : 0x8a;
        plane[0] = dual ? 0x0c10006a : 0x0010006a;
        tex[0] = ((dual ? 171u : 163u) << 22) | (16u << 10) | 0x22;
        // Encode the same gradient and compare both independent views.
        const unsigned bytes = dual ? 2 : 1;
        rt[1] = dual ? 0x86888c89 : 0x86888c81;
        rt[2] = dual ? 3 << 10 : 0;
        ASSERT_TRUE(frame.init(rt, 16, 16, bytes));
        std::vector<uint8_t> pixels(256 * bytes), mask(256, 1);
        for (unsigned i = 0; i < 16; ++i) {
            const unsigned pos = (4 + i / 4) * 16 + 4 + i % 4;
            std::fill_n(pixels.data() + pos * bytes, bytes, i);
        }
        ASSERT_TRUE(frame.store(*this, pixels.data(), mask.data()));
        EXPECT_EQ(ram[0], 128u);
        EXPECT_EQ(ram[1], dual ? 0xd4u : 0x8au);
        EXPECT_EQ(std::memcmp(ram.data() + 32, dual ? rg : red,
                              dual ? sizeof(rg) : sizeof(red)), 0);
        for (unsigned i = 0; i < 16; ++i) {
            uint32_t rgba[4];
            ASSERT_TRUE(fetch(4 + i % 4, 4 + i / 4, rgba));
            EXPECT_EQ(rgba[0], tmex::fp::bits(float(i) / 255));
            EXPECT_EQ(rgba[1], dual ? rgba[0] : 0u);
            EXPECT_EQ(rgba[2], 0u);
            EXPECT_EQ(rgba[3], tmex::fp::bits(1.f));
            ASSERT_TRUE(fetch(i, 0, rgba));
            EXPECT_EQ(rgba[0] | rgba[1], 0u);
        }
    }
}


TEST_F(TmexAfbc, Rgb565RepeatPatternUsesOneRawSubblock)
{
    rt[0] = 5u << 26;
    rt[1] = 0x880a8ca9;
    rt[2] = 4 << 10;
    plane[0] = 0x1010006a;
    plane[1] = 128 + 32;
    tex[0] = 0x10005022;
    std::vector<uint16_t> pixels(256);
    std::vector<uint8_t> mask(256, 1);
    for (unsigned i = 0; i < 256; ++i)
        pixels[i] = (i & 3) | ((i / 16 & 3) << 11);
    ram[40] = 0x12345678;
    ASSERT_TRUE(frame.init(rt, 16, 16, 2));
    ASSERT_TRUE(frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data()));
    EXPECT_EQ(ram[0], 128u);
    EXPECT_EQ(ram[1], 1u);
    EXPECT_EQ(ram[2] | ram[3], 0u);
    EXPECT_EQ(ram[32], 0x00010000u);
    EXPECT_EQ(ram[39], 0x18031802u);
    EXPECT_EQ(ram[40], 0x12345678u);
    uint32_t rgba[4];
    for (unsigned i = 0; i < 256; ++i) {
        ASSERT_TRUE(fetch(i % 16, i / 16, rgba));
        EXPECT_EQ(rgba[0], tmex::fp::bits(float(i / 16 & 3) / 31));
        EXPECT_EQ(rgba[2], tmex::fp::bits(float(i & 3) / 31));
    }
    --plane[1];
    EXPECT_FALSE(fetch(0, 0, rgba));
}

TEST_F(TmexAfbc, SplitFullRawHalvesMeetAtSlotMidpoint)
{
    rt[2] |= 2;
    plane[0] |= 1u << 17;
    ASSERT_TRUE(frame.init(rt, 16, 16, 4));
    std::vector<uint32_t> pixels(256, 0xff000000);
    std::vector<uint8_t> mask(256, 1);
    pixels[7 * 16 + 11] = 0xff0000ff; // last sample of subblock 7
    pixels[8 * 16 + 8] = 0xffff0000; // first sample of subblock 8
    ASSERT_TRUE(frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data()));
    EXPECT_EQ(ram[32 + 127], 0xff0000ffu);
    EXPECT_EQ(ram[32 + 128], 0xffff0000u);
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(11, 7, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(1.f));
    ASSERT_TRUE(fetch(8, 8, rgba));
    EXPECT_EQ(rgba[2], tmex::fp::bits(1.f));
    ram[1] = 0x41041042;
    EXPECT_FALSE(fetch(8, 8, rgba));
}

TEST_F(TmexAfbc, WideSplitTiledRgbaSolidAndPartial)
{
    rt[1] = 0x86888d99;
    rt[2] |= 6;
    rt[10] = 1024;
    rt[11] = 4096;
    tex[1] = plane[7] = 0x000f003f; // 64x16, four 32x8 blocks
    plane[0] |= (1u << 19) | (1u << 17) | (1u << 8);
    plane[1] = 4096 + 64 * 1024;
    plane[4] = plane[5] = 1024;
    ASSERT_TRUE(frame.init(rt, 64, 16, 4));
    std::vector<uint32_t> pixels(64 * 16);
    std::vector<uint8_t> mask(pixels.size(), 1);
    for (unsigned i = 0; i < pixels.size(); ++i)
        pixels[i] = 0xff000000 | ((i % 64) >= 32 ? 0xff : 0) | (i >= 512 ? 0xff00 : 0);
    ASSERT_TRUE(frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data()));
    EXPECT_EQ(writes.size(), 4u);
    EXPECT_EQ(ram[2], 0xff000000u);
    EXPECT_EQ(ram[6], 0xff0000ffu);
    EXPECT_EQ(ram[10], 0xff00ff00u);
    EXPECT_EQ(ram[14], 0xff00ffffu);
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(32, 8, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(1.f));
    EXPECT_EQ(rgba[1], tmex::fp::bits(1.f));
    pixels[0] = 0xffffffffu;
    std::fill(mask.begin(), mask.end(), 0);
    mask[0] = 1;
    ASSERT_TRUE(frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data()));
    EXPECT_EQ(writes.size(), 6u);
    EXPECT_EQ(ram[0], 4096u);
    ASSERT_TRUE(fetch(0, 0, rgba));
    EXPECT_EQ(rgba[2], tmex::fp::bits(1.f));
    ASSERT_TRUE(fetch(1, 0, rgba));
    EXPECT_EQ(rgba[2], 0u);
    ASSERT_TRUE(fetch(0, 4, rgba));
    EXPECT_EQ(rgba[2], 0u);
    ram[2] &= ~(63u << 16); // copy across the split boundary
    EXPECT_FALSE(fetch(0, 4, rgba));
    plane[0] &= ~(1u << 17);
    EXPECT_FALSE(fetch(32, 8, rgba)); // 32x8 RGBA requires split.
}

TEST_F(TmexAfbc, WideRgb565RestartsAtSecondRow)
{
    rt[0] = 5u << 26;
    rt[1] = 0x880a8ca9;
    rt[2] = (4 << 10) | 4;
    rt[10] = 32;
    tex[0] = 0x10005022;
    tex[1] = plane[7] = 0x00070020; // 33x8, padded to 64x16
    plane[0] = 0x1010016a;
    plane[1] = 128 + 4 * 512;
    plane[4] = 32;
    plane[5] = 64;
    ASSERT_TRUE(frame.init(rt, 33, 8, 2));
    std::vector<uint16_t> pixels(33 * 8, 0xf800);
    for (unsigned y = 0; y < 8; ++y) pixels[y * 33 + 32] = 0x001f;
    std::vector<uint8_t> mask(pixels.size(), 1);
    auto store = [&] {
        return frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data());
    };
    ASSERT_TRUE(store());
    EXPECT_EQ(ram[0], 128u);
    EXPECT_EQ(ram[4], 128u + 512);
    EXPECT_EQ(ram[1], 4u);
    EXPECT_EQ(ram[2], 4u << 16);
    EXPECT_EQ(ram[5], 4u);
    EXPECT_EQ(ram[6], 4u << 16);
    EXPECT_EQ(ram[32], 0x03e003ffu);
    EXPECT_EQ(ram[33], 0x03e003ffu);
    EXPECT_EQ(ram[32 + 128], 0x00007fffu);
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(31, 7, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(1.f));
    ASSERT_TRUE(fetch(32, 7, rgba));
    EXPECT_EQ(rgba[2], tmex::fp::bits(1.f));
    std::fill(mask.begin(), mask.end(), 0);
    mask[0] = 1;
    pixels[0] = 0xffff;
    EXPECT_FALSE(store()); // Unmeasured wide RGB565 subblock order.
    EXPECT_EQ(writes.size(), 4u);
    plane[5] = 32;
    EXPECT_FALSE(fetch(0, 0, rgba)); // missing padded header row
    plane[5] = 64;
    ram[1] |= 1u << 6;
    EXPECT_FALSE(fetch(0, 0, rgba)); // requires physical order
    ram[1] = 4;
    plane[0] |= 1u << 17;
    EXPECT_FALSE(fetch(0, 0, rgba));
    rt[2] |= 2;
    EXPECT_FALSE(frame.init(rt, 33, 8, 2)); // 32x8 RGB565 forbids split
}

TEST_F(TmexAfbc, TiledHeadersUseMortonOrderAndClipPartialGroups)
{
    // Two 128x128 header groups across and down. Only 9x9 blocks visible.
    rt[1] = 0x86888d99;
    rt[10] = 2048;
    rt[11] = 4096;
    tex[1] = plane[7] = 0x00800080;
    plane[0] |= 1u << 19;
    plane[1] = ram.size() * 4;
    plane[4] = 2048;
    plane[5] = 4096;
    ASSERT_TRUE(frame.init(rt, 129, 129, 4));
    std::vector<uint32_t> color(129 * 129);
    std::vector<uint8_t> mask(color.size(), 1);
    for (unsigned i = 0; i < color.size(); ++i)
        color[i] = 0xff000000 | (i % 129) / 16 | ((i / 129) / 16 << 8);
    ASSERT_TRUE(frame.store(*this, reinterpret_cast<uint8_t*>(color.data()), mask.data()));
    EXPECT_EQ(writes.size(), 81u);
    EXPECT_EQ(ram[9 * 4 + 2], 0xff000201u); // (1,2)
    EXPECT_EQ(ram[64 * 4 + 2], 0xff000008u);
    EXPECT_EQ(ram[128 * 4 + 2], 0xff000800u);
    EXPECT_EQ(ram[192 * 4 + 2], 0xff000808u);
    EXPECT_EQ(ram[193 * 4 + 2], 0u);
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(128, 128, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(8.f / 255));
    EXPECT_EQ(rgba[1], rgba[0]);
    EXPECT_FALSE(fetch(129, 128, rgba));
}

TEST_F(TmexAfbc, Rgb565UncompressedAndComponentOrder)
{
    rt[0] = 5u << 26;
    rt[1] = 0x880a8ca9;
    rt[2] = 4 << 10;
    plane[0] = 0x1010006a;
    plane[1] = 128 + 512;
    tex[0] = (64u << 22) | (20 << 10) | 0x22;
    ASSERT_TRUE(frame.init(rt, 16, 16, 2));
    std::vector<uint16_t> pixels(256, 0x10c5);
    std::vector<uint8_t> mask(256, 1);
    pixels[255] = 0xf800;
    ASSERT_TRUE(frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data()));
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(0, 0, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(2.f / 31));
    EXPECT_EQ(rgba[1], tmex::fp::bits(6.f / 63));
    EXPECT_EQ(rgba[2], tmex::fp::bits(5.f / 31));
    ASSERT_TRUE(fetch(15, 15, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(1.f));
    EXPECT_EQ(rgba[1] | rgba[2], 0u);
    EXPECT_EQ(rgba[3], tmex::fp::bits(1.f));
}

TEST_F(TmexAfbc, Cfg4TiledRgb565SolidHeaderAndPartialWrite)
{
    rt[0] = 0x14000000;
    rt[1] = 0x880a8da9;
    rt[2] = 0x1000;
    rt[10] = 1024;
    rt[11] = 4096;
    plane[0] = 0x1018006a;
    plane[1] = 4096 + 64 * 512;
    plane[4] = plane[5] = 1024;
    tex[0] = 0x10005022;
    // FVP Cfg4 RG16 0x341, block 1 of the red background in the
    // scissored glClear test. Relocate the header to block 0.
    ram[2] = 0xf800;
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(0, 0, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(1.f));
    EXPECT_EQ(rgba[1] | rgba[2], 0u);
    ram[2] |= 1u << 16;
    EXPECT_FALSE(fetch(0, 0, rgba));
    ram[2] = 0xf800;
    ASSERT_TRUE(frame.init(rt, 16, 16, 2));
    std::vector<uint16_t> pixels(256, 0x001f);
    std::vector<uint8_t> mask(256, 0);
    mask[0] = 1;
    auto store = [&] {
        return frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data());
    };
    ASSERT_TRUE(store());
    EXPECT_EQ(ram[0], 4096u);
    ASSERT_TRUE(fetch(0, 0, rgba));
    EXPECT_EQ(rgba[2], tmex::fp::bits(1.f));
    ASSERT_TRUE(fetch(1, 0, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(1.f));
    std::fill(mask.begin(), mask.end(), 1);
    ASSERT_TRUE(store());
    EXPECT_EQ(ram[0] | ram[1] | ram[3], 0u);
    EXPECT_EQ(ram[2], 0x001fu);
    EXPECT_EQ(writes.size(), 3u);
}

TEST_F(TmexAfbc, CubePbufferTiledRgb565Layout)
{
    // AFBC-enabled Mesa opengl-cube-demo SR38 on QVP, with relocated base.
    // 50x38 visible blocks, padded to a 56x40 array of 16-byte headers.
    uint32_t r[56] {};
    r[29] = r[30] = tex[1] = plane[7] = 0x0257031f;
    r[38] = 64;
    rt[0] = 0x14000000;
    rt[1] = 0x880a8da9;
    rt[2] = 0x1001;
    rt[10] = 0x1c00;
    rt[11] = 0x9000;
    std::fill(rt + 12, rt + 16, 0x0a018040);
    plane[0] = 0x1019006a;
    plane[1] = rt[11] + 56 * 40 * 512;
    plane[4] = rt[10];
    plane[5] = 56 * 40 * 16;
    tex[0] = (64u << 22) | (20 << 10) | 0x22;
    ram.resize(plane[1] / 4);
    Clear empty;
    ASSERT_TRUE(tmex::Framebuffer::render(*this, r, 0x0e000000381c0000ULL, empty));
    EXPECT_EQ(writes.size(), 50 * 38u);
    EXPECT_EQ(ram[0] | ram[1] | ram[3], 0u);
    EXPECT_EQ(ram[2], 0x10c5u);
    // (49,37) is the last visible block, at (1,5) within tile (6,4).
    const unsigned index = 4 * 448 + 6 * 64 + 35;
    EXPECT_EQ(ram[index * 4 + 2], 0x10c5u);
    EXPECT_EQ(ram[(index + 1) * 4], 0u);
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(799, 599, rgba));
    EXPECT_EQ(rgba[0], tmex::fp::bits(2.f / 31));
    EXPECT_EQ(rgba[1], tmex::fp::bits(6.f / 63));
    EXPECT_EQ(rgba[2], tmex::fp::bits(5.f / 31));
}

TEST_F(TmexAfbc, RawTextureChannelWidthsAndWideHeaderGroups)
{
    // Independent raw memory, no render pass. Narrow images have 8x8
    // Morton groups, while RGBA16 has 4x4 groups.
    struct Case {
        unsigned mode, id, channels, bytes;
    };
    const Case formats[] = {
        {0, 163, 1, 1}, {1, 164, 1, 2}, {3, 171, 2, 2}, {8, 172, 2, 4},
        {10, 187, 4, 4}, {17, 188, 4, 8},
    };
    for (const auto& f : formats) {
        SCOPED_TRACE(f.id);
        tex[0] = (f.id << 22) | (f.channels == 4 ? 0 : 16 << 10) | 0x22;
        tex[1] = plane[7] = 0x007f00ff; // 256 x 128
        plane[0] = (f.mode << 26) | 0x18006a;
        plane[1] = 4096 + f.bytes * 256;
        plane[4] = f.bytes == 8 ? 1024 : 2048;
        plane[5] = 2048;
        const unsigned index = f.bytes == 8 ? 80 : 48; // (4,4)
        auto* header = ram.data() + index * 4;
        header[0] = 4096;
        header[1] = 0x41041041;
        header[2] = 0x10410410;
        header[3] = 0x04104104;
        std::memset(ram.data() + 1024, 0xff, f.bytes);
        uint32_t rgba[4];
        ASSERT_TRUE(fetch(68, 68, rgba));
        for (unsigned c = 0; c < 4; ++c)
            EXPECT_EQ(rgba[c], c < f.channels || c == 3 ? tmex::fp::bits(1.f) : 0u);
        --plane[1];
        EXPECT_FALSE(fetch(68, 68, rgba));
    }
}

TEST_F(TmexAfbc, SliceStrideAndExplicitRawPayloadOffset)
{
    tex[7] = 1;
    plane[6] = 1280;
    plane[1] = plane[6] * 2;
    auto* second = ram.data() + 1280 / 4;
    second[0] = 256;
    second[1] = 0x41041041;
    second[2] = 0x10410410;
    second[3] = 0x04104104;
    second[64] = 0xff00ff00; // first subblock at (4,4)
    uint32_t rgba[4];
    ASSERT_TRUE(fetch(4, 4, rgba, 1));
    EXPECT_EQ(rgba[1], tmex::fp::bits(1.f));
    ASSERT_TRUE(fetch(4, 4, rgba, 0));
    EXPECT_EQ(rgba[1], 0u);
    EXPECT_FALSE(fetch(4, 4, rgba, 2));
    --plane[1];
    EXPECT_FALSE(fetch(4, 4, rgba, 1));
}

TEST_F(TmexAfbc, InvalidInputsAndFailedDmaNeverPublishAHeader)
{
    ASSERT_TRUE(frame.init(rt, 16, 16, 4));
    std::vector<uint32_t> pixels(256);
    std::vector<uint8_t> mask(256, 1);
    pixels[0] = 1;
    auto store = [&] {
        return frame.store(*this, reinterpret_cast<uint8_t*>(pixels.data()), mask.data());
    };
    denied = base + 128;
    EXPECT_FALSE(store());
    EXPECT_TRUE(writes.empty());
    denied = 0;
    mask[4 * 16 + 4] = 0; // Keep one sample from compressed subblock 0.
    ram[0] = 128;
    ram[1] = 0x41041042; // variable-length compressed subblock
    ram[2] = 0x10410410;
    ram[3] = 0x04104104;
    EXPECT_FALSE(store());
    uint32_t rgba[4];
    EXPECT_FALSE(fetch(4, 4, rgba));
    ram[1] = 0x41041041;
    for (unsigned offset : {16u, 129u, 144u, 0xfffffff0u}) {
        ram[0] = offset;
        EXPECT_FALSE(fetch(0, 0, rgba));
    }
    ram[0] = 128;
    plane[0] |= 2u << 8; // 64x4 is not an RGB superblock size.
    EXPECT_FALSE(fetch(0, 0, rgba));
    for (unsigned bit : {2u, 4u, 6u}) {
        rt[2] |= 1u << bit;
        EXPECT_FALSE(frame.init(rt, 16, 16, 4));
        rt[2] &= ~(1u << bit);
    }
    rt[11] = 64;
    EXPECT_FALSE(frame.init(rt, 16, 16, 4));
    rt[11] = 128;
    rt[10] = 15;
    EXPECT_FALSE(frame.init(rt, 16, 16, 4));
    EXPECT_FALSE(frame.enabled());
    EXPECT_FALSE(store());
    EXPECT_TRUE(writes.empty());
}

} // namespace
