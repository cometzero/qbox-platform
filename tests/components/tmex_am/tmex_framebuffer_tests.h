// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <gtest/gtest.h>
#include <tmex_framebuffer.h>
#include <tmex_mmu.h>
#include <utility>

namespace {

class TmexFramebuffer : public ::testing::Test
{
protected:
    static constexpr uint64_t run = 0x0e000000381c0000ULL;
    static constexpr uint64_t gpu = 1ULL << 32;
    static constexpr uint32_t untouched = 0xaaaaaaaa;
    uint32_t r[56] {}, rt[16] {}, zs[16] {};
    uint32_t positions[16] {0x00200060, 0x006000e0, 0x00a00020, 0x00e000a0};
    std::vector<uint32_t> memory = std::vector<uint32_t>(2048, untouched);
    bool fault_read = false, fault_write = false;
    unsigned writes = 0;

    struct Tiler {
        bool color_cleared = false, fail = false;
        tmex::SamplePattern samples;
        float depth_clear = 1.f;
        std::vector<float> depth;
        std::vector<uint8_t> stencil;
        uint8_t clear_color[4] {};
        unsigned width = 0, height = 0;
        struct Point {
            unsigned x, y;
            uint32_t rgba;
            uint32_t format = 187u << 12;
            unsigned sample = 0;
        };
        std::vector<Point> points;

        template <typename Memory>
        bool preload_frame(Memory&, const uint32_t*) { return false; }

        template <typename Memory, typename Pixel>
        bool rasterize(Memory&, unsigned w, unsigned h, Pixel pixel, const bool*)
        {
            width = w;
            height = h;
            for (const auto& p : points) {
                tmex::GraphicsState::Target t;
                t.format = p.format;
                t.sample = p.sample;
                std::memcpy(t.color, &p.rgba, 4);
                if (!pixel(p.x, p.y, t)) return false;
            }
            return !fail;
        }
    } tiler;

    void SetUp() override
    {
        r[29] = r[30] = 0x00020004; // 5 x 3, inclusive maximum
        r[38] = 64;
        r[39] = 1;
        rt[0] = 1u << 26; // R8G8B8A8
        rt[1] = 0x86888299; // clear, RGBA, linear, dither, RGBA8, write
        rt[8] = 256;
        rt[9] = 1;
        rt[10] = 64;
        std::fill(rt + 12, rt + 16, 0x44332211);
    }

    bool render(uint64_t word = run)
    {
        auto access = [&](uint64_t va, void* data, size_t size, bool store, bool exec) {
            if (exec || !size || va < gpu) return false;
            const uint64_t offset = va - gpu;
            if (!store) {
                if (offset == 192 && size == sizeof(zs) && !fault_read) {
                    std::memcpy(data, zs, size);
                    return true;
                }
                if (offset == 128 && size <= sizeof(positions) && !fault_read) {
                    std::memcpy(data, positions, size);
                    return true;
                }
                if (offset != 64 || size != sizeof(rt) || fault_read) return false;
                std::memcpy(data, rt, size);
                return true;
            }
            if (fault_write || offset >= memory.size() * 4 || size > memory.size() * 4 - offset ||
                (!(r[34] & (1u << 22)) && (rt[1] & 0xff) != 0x81 && ((offset | size) & 1)))
                return false;
            ++writes;
            std::memcpy(reinterpret_cast<uint8_t*>(memory.data()) + offset, data, size);
            return true;
        };
        return tmex::Framebuffer::render(access, r, word, tiler);
    }

    void depth4x()
    {
        r[33] = 0x12;
        r[34] = 1u << 18;
        r[35] = tmex::fp::bits(.75f);
        r[40] = 192;
        r[41] = 1;
        r[44] = 128;
        r[45] = 1;
        rt[1] |= 1u << 12;
        zs[0] = 0x80000321; // D16, linear, layered, clear
        zs[8] = 1024;
        zs[9] = 1;
        zs[10] = 64;
        zs[11] = 256;
    }
};

TEST_F(TmexFramebuffer, LinearClearAndDrawRespectInclusiveBoundsAndStride)
{
    r[28] = 0x00010001;
    r[29] = 0x00020003;
    tiler.points = {{0, 1, 0}, {3, 2, 0xff112233}};
    ASSERT_TRUE(render());
    EXPECT_EQ(tiler.width, 5u);
    EXPECT_EQ(tiler.height, 3u);
    EXPECT_TRUE(tiler.color_cleared);
    EXPECT_EQ(tiler.clear_color[2], 0x33);
    EXPECT_EQ(writes, 2u);
    for (unsigned y = 0; y < 3; ++y) {
        for (unsigned x = 0; x < 16; ++x) {
            const uint32_t expected = x == 3 && y == 2 ? 0xff112233 :
                                      y && x >= 1 && x <= 3 ? rt[12] : untouched;
            EXPECT_EQ(memory[64 + y * 16 + x], expected);
        }
    }
}

TEST_F(TmexFramebuffer, TiledReadbackAcrossTileRowsAndPartialTiles)
{
    r[29] = r[30] = 0x00100011; // 18 x 17
    rt[1] = 0x860a8199; // BGRA, U-interleaved
    rt[10] = 2112; // two 16x16 tiles and 64 bytes padding
    tiler.points = {{0, 1, 0x12345678}, {17, 16, 0x01020304}};
    ASSERT_TRUE(render());
    EXPECT_EQ(memory[64 + 3], 0x12785634u); // (0 XOR 1, 1)
    EXPECT_EQ(memory[64 + 528 + 256 + 1], 0x01040302u);
    // Cross-check the target with the texture unit for all visible pixels.
    const uint32_t plane[8] {0x0200011a, 4160, 256, 1, 2112, 0, 0, r[30]};
    const uint32_t tex[8] {0, r[30], 0x1000};
    auto expected = std::vector<uint32_t>(memory.size(), untouched);
    for (unsigned y = 0; y < 17; ++y) {
        for (unsigned x = 0; x < 18; ++x) {
            uint64_t address;
            const uint32_t xyz[] {x, y, 0};
            ASSERT_TRUE(tmex::image::resolve(plane, 4, xyz, tex, gpu + memory.size() * 4, address));
            expected[(address - gpu) / 4] = x == 0 && y == 1 ? 0x12785634 :
                                            x == 17 && y == 16 ? 0x01040302 : 0x44112233;
        }
    }
    EXPECT_EQ(memory, expected);
}

TEST_F(TmexFramebuffer, ClearOnlyOpenglReadPixels)
{
    // Mesa 26.2 opengl-readpixels-api-test capture on Apollo QVP. Relocate
    // the GPU addresses and retain the original clear, stride and flags.
    r[29] = r[30] = 0x00ff00ff;
    r[32] = 0x7000;
    r[33] = 0x10001800;
    r[34] = 0x10000;
    rt[1] = 0x860a8199;
    rt[10] = 0x4000;
    rt[11] = 0x40000;
    std::fill(rt + 12, rt + 16, 0xff0000ff);
    memory.resize(64 + 256 * 256, untouched);
    ASSERT_TRUE(render());
    EXPECT_EQ(writes, 16u);
    EXPECT_EQ(std::count(memory.begin() + 64, memory.end(), 0xffff0000u), 256 * 256);
}

TEST_F(TmexFramebuffer, LayeredPackedAndFloatTilesRetainTheirPrecision)
{
    struct Case { unsigned format, writeback, bytes, view, clear, packed, draw, expected; };
    const Case formats[] {
        {4, 20, 2, 187u << 12, 0x40302010, 0x4321, 0xff0080ff, 0xf08f},
        {6, 28, 2, 187u << 12, 0x80008020, 0x8021, 0x7fff0080, 0x7c10},
        {2, 24, 4, 67u << 12, 0x80100801, 0x80100801, 0x7ffff802, 0x7ffff802},
        {16, 16, 2, (199u << 12) | 16, 0xbc00bc00, 0xbc00, 0x3c01, 0x3c01},
        {17, 17, 4, (207u << 12) | 16, 0x80013c00, 0x80013c00, 0xc0004000, 0xc0004000},
        {20, 20, 4, (89u << 12) | 16, 0x3c0, 0x3c0, 0x40000400, 0x40000400},
    };
    r[33] = 0x12;
    r[44] = 128;
    r[45] = 1;
    rt[11] = 192;
    for (const auto& f : formats) {
        SCOPED_TRACE(f.format);
        std::fill(memory.begin(), memory.end(), untouched);
        rt[0] = f.format << 26;
        rt[1] = 0x86883201 | (f.writeback << 3);
        std::fill(rt + 12, rt + 16, f.clear);
        tiler.points = {{4, 1, f.draw, f.view, 2}};
        ASSERT_TRUE(render());
        for (unsigned s = 0; s < 4; ++s) {
            const auto* row = reinterpret_cast<const uint8_t*>(memory.data()) + 256 + 192 * s + 64;
            for (unsigned x = 0; x < 5; ++x) {
                uint32_t v = 0;
                std::memcpy(&v, row + x * f.bytes, f.bytes);
                EXPECT_EQ(v, s == 2 && x == 4 ? f.expected : f.packed);
            }
            EXPECT_EQ(row[5 * f.bytes], 0xaa);
        }
        const unsigned before = writes;
        rt[1] ^= 1 << 3;
        EXPECT_FALSE(render());
        EXPECT_EQ(writes, before);
    }
}

TEST_F(TmexFramebuffer, CubeRgb565TileClearAndShaderWriteback)
{
    // RTD captured from opengl-cube-demo with a glReadPixels flush. The
    // pbuffer selected RGB565. Its last row of tiles is only half visible.
    r[29] = r[30] = 0x0257031f;
    r[32] = 0x7000;
    r[33] = 0x10001800;
    r[34] = 0x10000;
    rt[0] = 0x14000000;
    rt[1] = 0x880a81a9;
    rt[10] = 0x6400;
    rt[11] = 0xed800;
    std::fill(rt + 12, rt + 16, 0x0a018040);
    memory.resize(64 + rt[11] / 4, untouched);
    tiler.points = {{400, 300, 0xff262626}, {799, 599, 0xff0000ff}};
    ASSERT_TRUE(render());
    EXPECT_EQ(writes, 87u);
    const uint32_t plane[8] {0x0100011a, rt[11], 256, 1, rt[10], 0, 0, r[30]};
    const uint32_t tex[8] {0, r[30], 0x1000};
    auto check = [&](unsigned x, unsigned y, uint16_t expected) {
        uint64_t address;
        const uint32_t xyz[] {x, y, 0};
        ASSERT_TRUE(tmex::image::resolve(plane, 2, xyz, tex, gpu + memory.size() * 4, address));
        uint16_t value;
        std::memcpy(&value, reinterpret_cast<uint8_t*>(memory.data()) + (address - gpu), 2);
        EXPECT_EQ(value, expected);
    };
    check(0, 0, 0x10c5); // (2,6,5)
    check(400, 300, 0x2925); // (5,9,5)
    check(799, 599, 0xf800);
    EXPECT_EQ(std::count(memory.begin() + 64, memory.end(), untouched), 800 * 8 / 2);
}

TEST_F(TmexFramebuffer, NarrowLayeredAndLinearColor)
{
    for (unsigned bytes : {1u, 2u}) {
        rt[1] = bytes == 1 ? 0x86888281 : 0x86888289;
        for (bool layered : {false, true}) {
            r[33] = layered ? 0x12 : 0;
            r[44] = 128;
            r[45] = 1;
            rt[1] |= layered ? 3u << 12 : 0;
            rt[11] = 192;
            const unsigned layer = layered ? 3 : 0;
            tiler.points = {{4, 1, 0xff987654, 187u << 12, layer}};
            std::fill(memory.begin(), memory.end(), untouched);
            ASSERT_TRUE(render());
            const auto* dst = reinterpret_cast<const uint8_t*>(memory.data()) + 256;
            for (unsigned s = 0; s <= layer; ++s) {
                for (unsigned y = 0; y < 3; ++y) {
                    const auto* row = dst + 192 * s + 64 * y;
                    for (unsigned x = 0; x < 5; ++x) {
                        const bool draw = s == layer && y == 1 && x == 4;
                        EXPECT_EQ(row[x * bytes], draw ? 0x54 : 0x11);
                        if (bytes == 2) { EXPECT_EQ(row[x * bytes + 1], draw ? 0x76 : 0x22); }
                    }
                    EXPECT_EQ(row[5 * bytes], 0xaa);
                }
            }
        }
    }
}

TEST_F(TmexFramebuffer, OddLinearRgb565WidthHonorsPadding)
{
    rt[0] = 0x14000000;
    rt[1] = 0x880a82a9;
    std::fill(rt + 12, rt + 16, 0);
    tiler.points = {{4, 0, 0xff00ff00}, {0, 1, 0xffff0000}, {4, 2, 0xff0000ff}};
    ASSERT_TRUE(render());
    EXPECT_EQ(memory[66], 0xaaaa07e0u);
    EXPECT_EQ(memory[80], 0x0000001fu);
    EXPECT_EQ(memory[98], 0xaaaaf800u);
}

TEST_F(TmexFramebuffer, ReadbackThroughNonContiguousGpuPages)
{
    tmex::Mmu mmu;
    mmu.ttbr = 0x1000;
    std::vector<uint8_t> ram(0x9000);
    auto put = [&](unsigned offset, uint64_t entry) {
        std::memcpy(ram.data() + offset, &entry, 8);
    };
    put(0x1000, 0x2003);
    put(0x2000, 0x3003);
    put(0x3000, 0x4003);
    put(0x4000, 0x8e43);
    put(0x4008, 0x6e43);
    auto bus = [&](uint64_t pa, uint8_t* data, size_t length, bool store) {
        if (pa >= ram.size() || length > ram.size() - pa) return false;
        if (store) std::memcpy(ram.data() + pa, data, length);
        else std::memcpy(data, ram.data() + pa, length);
        return true;
    };
    auto access = [&](uint64_t va, void* data, size_t length, bool store, bool exec) {
        return mmu.transfer(bus, va, static_cast<uint8_t*>(data), length, store, exec);
    };
    r[39] = rt[9] = 0;
    rt[8] = 0xfc0;
    rt[10] = 128;
    r[29] = r[30] = 31;
    ASSERT_TRUE(access(64, rt, sizeof(rt), true, false));
    tiler.points = {{15, 0, 0xff00ff00}, {16, 0, 0xff0000ff}};
    ASSERT_TRUE(tmex::Framebuffer::render(access, r, run, tiler));
    uint32_t result[32] {};
    ASSERT_TRUE(access(rt[8], result, sizeof(result), false, false));
    EXPECT_EQ(result[14], rt[12]);
    EXPECT_EQ(result[15], 0xff00ff00u);
    EXPECT_EQ(result[16], 0xff0000ffu);
    EXPECT_EQ(result[17], rt[12]);
    EXPECT_EQ(ram[0x8ffd], 255);
    EXPECT_EQ(ram[0x6000], 255);
    put(0x4008, 0x6ec3); // Second page becomes read-only.
    EXPECT_FALSE(tmex::Framebuffer::render(access, r, run, tiler));
    EXPECT_EQ(mmu.fault, 0x3cbu);
    EXPECT_EQ(mmu.fault_va, 4096u);
}

TEST_F(TmexFramebuffer, SparseDrawPreservesUncoveredPixels)
{
    rt[1] = 0x06888299;
    tiler.points = {{1, 0, 0x01020304}, {1, 0, 0x05060708}, {3, 0, 0xffffffff}};
    ASSERT_TRUE(render());
    EXPECT_FALSE(tiler.color_cleared);
    EXPECT_EQ(writes, 2u);
    EXPECT_EQ(memory[65], 0x05060708u);
    EXPECT_EQ(memory[67], 0xffffffffu);
    EXPECT_EQ(std::count(memory.begin(), memory.end(), untouched), int(memory.size() - 2));
}

TEST_F(TmexFramebuffer, SrgbEncodesOnlyLinearShaderRgb)
{
    rt[1] |= 1u << 14;
    rt[12] = 0xffbcbcbcu;
    tiler.points = {{0, 0, 0x808000ff}};
    ASSERT_TRUE(render());
    EXPECT_EQ(memory[64], 0x80bc00ffu);
    EXPECT_EQ(memory[65], rt[12]);
    EXPECT_EQ(tiler.clear_color[0], 128); // linear sample used by resolve
    EXPECT_EQ(tiler.clear_color[3], 255);
}

TEST_F(TmexFramebuffer, Rotated4xSampleTableAndAverageWriteback)
{
    // v15 fragment state captured from msaa-readback on Apollo QVP.
    r[29] = r[30] = 0x000f000f;
    r[32] = 0x7000;
    r[33] = 0x20001612;
    r[34] = 0x10000;
    r[44] = 128;
    r[45] = 1;
    rt[1] = 0x86889199;
    rt[10] = rt[11] = 1024;
    tiler.points = {{0, 0, 0xff000080}};
    ASSERT_TRUE(render());
    ASSERT_EQ(tiler.samples.count, 4u);
    EXPECT_FALSE(tiler.samples.layered);
    EXPECT_EQ(tiler.samples.positions[0].x, 96u);
    EXPECT_EQ(tiler.samples.positions[0].y, 32u);
    EXPECT_EQ(tiler.samples.positions[3].x, 160u);
    EXPECT_EQ(tiler.samples.positions[3].y, 224u);
    EXPECT_EQ(memory[64], 0xff000080u);
}

TEST_F(TmexFramebuffer, LayeredSamplesUseSurfaceStrideAndSeparateDirtyBits)
{
    r[33] = 0x12;
    r[44] = 128;
    r[45] = 1;
    rt[1] = 0x0688b299; // no clear, separate sample layers
    rt[11] = 256;
    tiler.points = {{3, 1, 0xff0000ff, 187u << 12, 1}, {3, 1, 0xffff0000, 187u << 12, 3}};
    ASSERT_TRUE(render());
    EXPECT_EQ(writes, 2u);
    EXPECT_EQ(memory[64 + 19], untouched);
    EXPECT_EQ(memory[64 + 64 + 19], 0xff0000ffu);
    EXPECT_EQ(memory[64 + 128 + 19], untouched);
    EXPECT_EQ(memory[64 + 192 + 19], 0xffff0000u);
    rt[11] = 128; // overlapping layers
    EXPECT_FALSE(render());
}

TEST_F(TmexFramebuffer, LayeredD16SampleWritebackHonorsBoundsAndStride)
{
    depth4x();
    r[28] = 0x10001;
    for (unsigned i = 0; i < 15; ++i)
        tiler.depth.insert(tiler.depth.end(), {.25f, .5f, .75f, 1.f});
    ASSERT_TRUE(render());
    EXPECT_EQ(tiler.samples.depth_unorm_max, 0xffffu);
    EXPECT_EQ(tiler.depth_clear, .75f);
    const uint16_t expected[] = {0x4000, 0x8000, 0xbfff, 0xffff};
    for (unsigned s = 0; s < 4; ++s) {
        for (unsigned y = 0; y < 4; ++y) {
            for (unsigned x = 0; x < 32; ++x) {
                uint16_t value;
                const size_t offset = 1024 + s * 256 + y * 64 + x * 2;
                std::memcpy(&value, reinterpret_cast<uint8_t*>(memory.data()) + offset, 2);
                EXPECT_EQ(value, x && x < 5 && y && y < 3 ? expected[s] : 0xaaaa);
            }
        }
    }
}

TEST_F(TmexFramebuffer, LayeredTiledD24X8RoundTripAndFullScale)
{
    depth4x();
    zs[0] = 0x80000314;
    zs[10] = zs[11] = 1024;
    r[34] = 5u << 16;
    r[35] = tmex::fp::bits(1.f);
    ASSERT_TRUE(render());
    ASSERT_EQ(tiler.samples.depth_unorm_max, 0xffffffu);
    EXPECT_EQ(tiler.samples.depth_value(1.f), 1.f);
    for (unsigned s = 0; s < 4; ++s)
        EXPECT_EQ(memory[256 + 256 * s + 3], 0xffffffu);
    for (unsigned i = 0; i < 15; ++i)
        tiler.depth.insert(tiler.depth.end(), {.25f, .5f, .75f, 1.f});
    ASSERT_TRUE(render());
    const uint32_t expected[] = {0x400000, 0x800000, 0xbfffff, 0xffffff};
    for (unsigned s = 0; s < 4; ++s) {
        EXPECT_EQ(memory[256 + 256 * s + 3], expected[s]);
        EXPECT_EQ(memory[256 + 256 * s + 255], untouched);
    }
    for (unsigned unsupported : {0x80000312u, 0x800003c4u}) {
        zs[0] = unsupported; // packed D24, AFBC
        EXPECT_FALSE(render());
    }
}

TEST_F(TmexFramebuffer, AfbcDepthAndStencilUseIndependentTextureViews)
{
    // Render and sample via the same backing memory. D16 uses RG8,
    // D24 uses RGB8, D24S8 and D32F use RGBA8, and separate S8 uses R8.
    memory.resize(256 * 1024 / 4);
    auto dma = [&](uint64_t va, void* data, size_t n, bool write, bool exec) {
        if (exec || va < gpu || va - gpu > memory.size() * 4 ||
            n > memory.size() * 4 - (va - gpu)) return false;
        auto* p = reinterpret_cast<uint8_t*>(memory.data()) + (va - gpu);
        if (!write && va == gpu + 64 && n == sizeof(rt)) std::memcpy(data, rt, n);
        else if (!write && va == gpu + 192 && n == sizeof(zs)) std::memcpy(data, zs, n);
        else if (va < gpu + 8192) return false;
        else if (write) std::memcpy(p, data, n);
        else std::memcpy(data, p, n);
        return true;
    };
    rt[1] &= ~(1u << 31); // do not store color
    r[40] = 192;
    r[41] = 1;
    for (unsigned side : {32u, 128u}) {
        const bool tiled = side == 128;
        const unsigned block = tiled ? 13 : 12;
        const unsigned stride = tiled ? 1024 : 32;
        const unsigned body = tiled ? 4096 : 128;
        r[29] = r[30] = (side - 1) * 0x10001;
        rt[10] = side * 4;
        zs[8] = 8192;
        zs[12] = 131072;
        zs[9] = zs[13] = 1;
        zs[10] = zs[14] = stride;
        zs[11] = zs[15] = body;
        for (unsigned format : {1u, 2u, 5u, 14u}) {
            SCOPED_TRACE(side);
            SCOPED_TRACE(format);
            const bool d16 = format == 1, d24 = format == 2;
            const bool packed = format == 5, split = format == 14;
            r[34] = (d16 ? 0x40000 : split ? 0x460000 : 0x50000) | 0xa5;
            r[35] = tmex::fp::bits(.5f);
            zs[0] = 0x80000000 | (block << 4) | format;
            if (split) zs[0] |= (block << 20) | (1 << 16);
            tiler.depth.assign(side * side, .25f);
            tiler.stencil.assign(packed || split ? side * side : 0, 0xa5);
            tiler.depth[side * 16 + 15] = .75f;
            if (packed || split) tiler.stencil[side * 16 + 15] = 0xb4;
            ASSERT_TRUE(tmex::Framebuffer::render(dma, r, run, tiler));

            uint32_t tex[8] {0, r[30], 0x1000};
            uint32_t plane[8] {0, 0, zs[8], 1, stride, tiled ? 1024u : 64u, 0, r[30]};
            auto check = [&](unsigned x, unsigned y, bool stencil) {
                const unsigned mode = stencil ? (packed ? 15 : 14) : d16 ? 3 : d24 ? 9 : 10;
                const unsigned bytes = stencil && split ? 1 : d16 ? 2 : d24 ? 3 : 4;
                tex[0] = 0x22 | (stencil ? 0x17400800 : d16 ? 0x12c00000 :
                                          split ? 0x13000000 : 0x13400000);
                plane[0] = (mode << 26) | (tiled ? 0x18006a : 0x10006a);
                plane[1] = body + side * side * bytes;
                plane[2] = stencil && split ? zs[12] : zs[8];
                tmex::image::Pixel view {};
                ASSERT_TRUE(view.decode(tex[0] >> 10, true));
                uint32_t v[4] {}, xyz[3] {x, y, 0};
                auto fetch = [&] {
                    return tmex::image::fetch(dma, gpu + memory.size() * 4, view, tex, plane, xyz, v);
                };
                ASSERT_TRUE(fetch());
                const unsigned p = y * side + x;
                if (stencil) EXPECT_EQ(v[0], tiler.stencil[p]);
                else EXPECT_EQ(v[0], tmex::fp::bits(tiler.samples.depth_value(tiler.depth[p])));
                for (unsigned bad : {1u << 8, 1u << 16, 1u << 17, 1u << 27}) {
                    plane[0] ^= bad;
                    EXPECT_FALSE(fetch());
                    plane[0] ^= bad;
                }
            };
            for (unsigned x : {0u, 15u, 16u, side - 1}) {
                check(x, 16, false);
                if (packed || split) check(x, 16, true);
            }
        }
    }
}

TEST_F(TmexFramebuffer, RejectsInvalidPackedDepthFormatsBeforeDma)
{
    r[34] = 0x50000;
    r[40] = 192;
    r[41] = 1;
    zs[8] = 4096;
    zs[9] = 1;
    zs[10] = 1024;
    zs[11] = 1024;
    // D24X8 on AFBC, three-byte D24 on U-tiled or linear, or layered AFBC.
    for (unsigned layout : {0xc4u, 0x12u, 0x22u, 0x3c2u}) {
        zs[0] = 0x80000000 | layout;
        EXPECT_FALSE(render()) << std::hex << layout;
    }
    EXPECT_EQ(writes, 0u);
}

TEST_F(TmexFramebuffer, LayeredD24S8PreservesStencilInTheHighByte)
{
    depth4x();
    zs[0] = 0x80000315;
    zs[10] = zs[11] = 1024;
    r[34] = 0x500a5;
    ASSERT_TRUE(render());
    ASSERT_TRUE(tiler.samples.stencil);
    EXPECT_EQ(memory[256 + 3], 0xa5bfffffu);
    tiler.depth.assign(60, .25f);
    tiler.stencil.assign(60, 0x40);
    for (unsigned s = 0; s < 4; ++s) tiler.stencil[20 + s] += s;
    ASSERT_TRUE(render());
    for (unsigned s = 0; s < 4; ++s) {
        EXPECT_EQ(memory[256 + 256 * s + 3], ((0x40u + s) << 24) | 0x400000u);
        EXPECT_EQ(memory[256 + 256 * s + 255], untouched);
    }
    tiler.stencil.pop_back();
    EXPECT_FALSE(render());
}

TEST_F(TmexFramebuffer, StandaloneS8AndSeparateD32WriteEachSamplePlane)
{
    depth4x();
    zs[0] = 0x83110000; // S8, tiled U-interleaved, layered
    r[34] = 0x4100a5;
    zs[12] = 5120;
    zs[13] = 1;
    zs[14] = zs[15] = 256;
    ASSERT_TRUE(render());
    ASSERT_TRUE(tiler.samples.stencil);
    const auto* data = reinterpret_cast<uint8_t*>(memory.data());
    for (unsigned i = 0; i < 4; ++i) {
        EXPECT_EQ(data[5120 + i * 256 + 3], 0xa5);
        EXPECT_EQ(data[5120 + i * 256 + 255], 0xaa);
    }
    r[34] = 0x460000;
    zs[0] |= 0x31e; // D32F, tiled, layered
    zs[10] = zs[11] = 1024;
    tiler.depth.assign(60, .25f);
    tiler.stencil.assign(60, 0x40);
    for (unsigned i = 0; i < 4; ++i) tiler.stencil[20 + i] += i;
    ASSERT_TRUE(render());
    for (unsigned i = 0; i < 4; ++i) {
        EXPECT_EQ(memory[256 + 256 * i + 3], tmex::fp::bits(.25f));
        EXPECT_EQ(data[5120 + i * 256 + 3], 0x40 + i);
    }
    for (unsigned bad : {0x8314031eu, 0x8011031eu, 0x83c1031eu}) {
        zs[0] = bad; // X24S8, single-sample, AFBC stencil
        EXPECT_FALSE(render());
    }
    zs[0] = 0x8311031e;
    zs[15] = 128;
    EXPECT_FALSE(render()); // overlapping S8 layers
}

TEST_F(TmexFramebuffer, LayeredTiledD32FloatClearAndDraw)
{
    depth4x();
    zs[0] = 0x8000031e;
    zs[10] = zs[11] = 1024;
    r[34] = 6u << 16;
    ASSERT_TRUE(render());
    EXPECT_EQ(tiler.samples.depth_unorm_max, 0u);
    for (unsigned s = 0; s < 4; ++s)
        EXPECT_EQ(memory[256 + 256 * s + 3], tmex::fp::bits(.75f)); // x=0, y=1
    tiler.depth.assign(60, .25f);
    tiler.depth[5 * 4 + 2] = .5f;
    ASSERT_TRUE(render());
    for (unsigned s = 0; s < 4; ++s) {
        EXPECT_EQ(memory[256 + 256 * s + 3], tmex::fp::bits(s == 2 ? .5f : .25f));
        EXPECT_EQ(memory[256 + 256 * s + 255], untouched);
    }
}

TEST_F(TmexFramebuffer, DiscardedDepthStillUsesInternalPrecisionAndClear)
{
    depth4x();
    r[34] = 0;
    zs[0] &= ~(1u << 31);
    ASSERT_TRUE(render());
    EXPECT_EQ(tiler.samples.depth_unorm_max, 0xffffu);
    EXPECT_EQ(tiler.depth_clear, .75f);
    EXPECT_EQ(memory[256], untouched);
    r[34] = 2u << 16;
    r[35] = tmex::fp::bits(.125f);
    ASSERT_TRUE(render());
    EXPECT_EQ(tiler.samples.depth_unorm_max, 0u);
    EXPECT_EQ(tiler.depth_clear, .125f);
    EXPECT_EQ(memory[256], untouched);
    r[34] = 1u << 16; // No Z attachment, CRC-only DBD.
    zs[0] = 0;
    ASSERT_TRUE(render());
    EXPECT_EQ(tiler.depth_clear, 1.f);
    zs[0] = 0x314; // D24X8 retained during draw, no final writeback
    ASSERT_TRUE(render());
    EXPECT_EQ(tiler.samples.depth_unorm_max, 0xffffffu);
    EXPECT_EQ(tiler.depth_clear, .125f);
    EXPECT_EQ(memory[256], untouched);
}

TEST_F(TmexFramebuffer, RejectsUnsupportedDepthLayoutsAndPreload)
{
    depth4x();
    for (const auto& change : std::vector<std::pair<uint32_t*, uint32_t>> {
             {r + 40, 193}, {r + 34, 0x60000}, {r + 34, 0x440000}, {r + 35, 0x7fc00000},
             {zs, 0x321}, {zs, 0x80000021}, {zs, 0x80000322}, {zs, 0x800003c1},
             {zs + 11, 128}}) {
        const uint32_t saved = *change.first;
        *change.first = change.second;
        EXPECT_FALSE(render()) << std::hex << change.second;
        *change.first = saved;
    }
    EXPECT_EQ(writes, 0u);
}

TEST_F(TmexFramebuffer, AcceptsMesaRotated2xAndD3D8x16xSampleCounts)
{
    r[44] = 128;
    r[45] = 1;
    rt[1] |= 1u << 12;
    for (unsigned flags : {0x29u, 0x1bu, 0x24u}) {
        r[33] = flags;
        ASSERT_TRUE(render());
        EXPECT_EQ(tiler.samples.count, 1u << (flags & 7));
    }
}

TEST_F(TmexFramebuffer, RejectsMalformedOrMissingSampleTable)
{
    r[33] = 0x12;
    rt[1] |= 1u << 12;
    EXPECT_FALSE(render()); // null pointer
    r[45] = 1;
    r[44] = 132;
    EXPECT_FALSE(render()); // unmapped
    r[44] = 128;
    positions[2] = 0x01000000;
    EXPECT_FALSE(render()); // outside pixel
    positions[2] = 0x00a00020;
    r[33] = 0x13;
    EXPECT_FALSE(render()); // 8 samples with a 4x pattern
    r[33] = 0x12;
    rt[1] &= ~(1u << 12);
    EXPECT_FALSE(render()); // missing resolve mode
    EXPECT_EQ(writes, 0u);
}

TEST_F(TmexFramebuffer, RejectsUnsupportedStateAndInvalidLayoutsBeforeWrite)
{
    EXPECT_FALSE(render(run | 1)); // TEM
    EXPECT_FALSE(render(run ^ (1u << 16)));
    for (const auto& change : std::vector<std::pair<uint32_t*, uint32_t>> {
             {r + 28, 5}, {r + 29, 0x30000}, {r + 30, 0xffffffff},
             {r + 32, 1}, {r + 33, 1}, {r + 33, 1 << 20}, {r + 38, 65},
             {r + 39, 65536}, {rt, 0}, {rt + 1, 0x86888298}, {rt + 1, 0x86888c99},
             {rt + 1, 0x868f8299}, {rt + 1, 0x86888199}, {rt + 8, 260}, {rt + 10, 60}}) {
        const uint32_t saved = *change.first;
        *change.first = change.second;
        EXPECT_FALSE(render()) << std::hex << change.second;
        *change.first = saved;
    }
    rt[8] = 0xffffffc0;
    rt[9] = 0xffff;
    EXPECT_FALSE(render());
    EXPECT_EQ(tiler.width, 0u);
    EXPECT_EQ(writes, 0u);
}

TEST_F(TmexFramebuffer, PropagatesDmaAndRasterFailures)
{
    fault_read = true;
    EXPECT_FALSE(render());
    fault_read = false;
    fault_write = true;
    EXPECT_FALSE(render());
    fault_write = false;
    tiler.fail = true;
    EXPECT_FALSE(render());
    tiler.fail = false;
    tiler.points = {{5, 0, 0}};
    EXPECT_FALSE(render());
    tiler.points = {{1, 1, 0, 0}};
    EXPECT_FALSE(render());
    EXPECT_EQ(writes, 0u);
}

} // namespace
