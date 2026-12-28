// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <gtest/gtest.h>
#include <initializer_list>
#include <tmex_framebuffer.h>
#include <tmex_tiler.h>

namespace {

class TmexTiler : public ::testing::Test {
public:
    static constexpr uint64_t idvs = 0x0c00000200000208ULL;
    tmex::Tiler tiler;
    uint32_t sr[68] {};
    uint32_t mem[2048] {};
    uint32_t rgba[16] {};
    unsigned count[16] {}, vs_fetches = 0, fs_fetches = 0;
    bool fail_pixel = false;

    void SetUp() override
    {
        sr[0] = 0x80 | 2;
        sr[16] = 0x200;
        sr[18] = 0x220;
        sr[33] = 6;
        sr[34] = 1;
        sr[43] = 0x30003;
        sr[45] = 0x40004;
        sr[47] = tmex::fp::bits(1);
        sr[48] = 0x600;
        sr[50] = 12;
        sr[51] = 16;
        sr[52] = 0x240;
        sr[54] = 0x281;
        sr[56] = 0x430000; // basic position FIFO, both depth clip planes
        sr[58] = 0x1ffff;
        // v15 SRT. Table 0 is the interleaved vertex buffer and table 1
        // contains two RGBA32F attributes pointing to that buffer.
        const uint64_t resources[] = {0x0100000000000100ULL, 32, 0x0100000000000140ULL, 96};
        std::memcpy(mem + 0x80 / 4, resources, sizeof(resources));
        mem[0x100 / 4] = 0x19;
        mem[0x104 / 4] = 128;
        mem[0x108 / 4] = 0x800;
        for (unsigned i = 0; i < 2; ++i) {
            uint32_t* attr = mem + 0x160 / 4 + i * 8;
            attr[0] = (191u << 22) | 0x115;
            attr[2] = i * 16;
            attr[4] = 32;
        }
        mem[0x200 / 4] = 0x100038; // vertex, 16 registers
        mem[0x204 / 4] = 7;
        mem[0x208 / 4] = 0x400;
        mem[0x220 / 4] = 0x100128; // fragment, GL coverage
        mem[0x224 / 4] = 1;
        mem[0x228 / 4] = 0x500;
        mem[0x240 / 4] = 7;
        mem[0x250 / 4] = 0x2cc00000; // less, write, fixed-function, clamp, clip
        mem[0x280 / 4] = 0x200;
        mem[0x288 / 4] = 0x19; // opaque
        mem[0x28c / 4] = 237u << 12; // RGBA8_TB
        const uint64_t vs[] = {
            0x0384040432110100ULL, // LD_ATTR_IMM.v4.f32 position
            0x0308080200000d02ULL, // LEA_BUF_IMM table 61, slot 0
            0x0320049c00000008ULL, // STORE.i128 @r4..r7, [r8:r9]
            0x0384040432210100ULL, // LD_ATTR_IMM.v4.f32 color
            0x0308080200001d02ULL, // LEA_BUF_IMM table 61, slot 1
            0x3f20049c00000008ULL, // STORE.i128.end
        };
        const uint64_t fs[] = {
            0x37100244ba000000ULL, // LD_VAR_BUF_IMM.f32.v4.sample
            0x3f1b0284320000f0ULL, // BLEND.end rt0
        };
        const uint16_t indices[] = {0, 1, 2, 0, 2, 3};
        const float vertices[][8] = {
            {0, 0, .5, 1, 0, 0, 0, 1},
            {4, 0, .5, 1, 1, 0, 0, 1},
            {4, 4, .5, 1, 1, 1, 0, 1},
            {0, 4, .5, 1, 0, 1, 0, 1},
        };
        std::memcpy(mem + 0x400 / 4, vs, sizeof(vs));
        std::memcpy(mem + 0x500 / 4, fs, sizeof(fs));
        std::memcpy(mem + 0x600 / 4, indices, sizeof(indices));
        std::memcpy(mem + 0x800 / 4, vertices, sizeof(vertices));
    }

    bool operator()(uint64_t va, void* dst, size_t n, bool store, bool exec)
    {
        if (store || va > sizeof(mem) || n > sizeof(mem) - va) return false;
        if (exec) ++(va < 0x500 ? vs_fetches : fs_fetches);
        std::memcpy(dst, reinterpret_cast<uint8_t*>(mem) + va, n);
        return true;
    }

    bool draw(uint64_t word) { return tiler.draw(*this, sr, word); }

    void rotated4x()
    {
        // Mesa v15 SR44 table from the 16x16 msaa-readback capture.
        tiler.samples.count = 4;
        const tmex::SamplePattern::Position positions[] = {
            {96, 32}, {224, 96}, {32, 160}, {160, 224},
        };
        std::memcpy(tiler.samples.positions, positions, sizeof(positions));
        tiler.color_cleared = true;
        tiler.clear_color[3] = 255;
        sr[57] |= 1u << 19;
    }

    void solid(float z, float red, float blue)
    {
        for (unsigned i = 0; i < 4; ++i) {
            auto* vertex = mem + 0x800 / 4 + i * 8;
            vertex[2] = tmex::fp::bits(z);
            vertex[4] = tmex::fp::bits(red);
            vertex[5] = 0;
            vertex[6] = tmex::fp::bits(blue);
        }
    }

    // Mesa 26.2's second glBlitFramebuffer into an existing texture.
    // Keep its v15 pre-frame shader, shorten the rectangle and relocate the
    // descriptor graph and the single tiled RGBA8 attachment into mem[].
    void preload_frame(uint32_t* frame)
    {
        frame[29] = frame[30] = 0x30003;
        frame[32] = 0x7002;
        frame[33] = 0x10001800;
        frame[34] = 0x10000;
        frame[38] = 0x900;
        frame[46] = 0x940;
        auto* rt = mem + 0x900 / 4;
        rt[0] = 0x04000000;
        rt[1] = 0x06888199;
        rt[8] = 0x1000;
        rt[10] = rt[11] = 1024;
        auto* dcd = mem + 0x940 / 4;
        dcd[0] = 0x203;
        dcd[1] = 0x1ffff;
        dcd[10] = 0x9c0;
        dcd[12] = 0xa01;
        dcd[24] = 0xa44;
        dcd[26] = 0xa80;
        auto put = [&](unsigned addr, std::initializer_list<uint32_t> words) {
            std::copy(words.begin(), words.end(), mem + addr / 4);
        };
        put(0x9c0, {0x024f24f7, 0xffffffff, 0, 0, 0xe4800000});
        put(0xa00, {0xa00, 0xf0122122, 0x19, 0xed000});
        for (unsigned i = 0; i < 4; ++i)
            put(0xa40 + 16 * i, {0xaa0 + 32 * i, 1u << 24, 32});
        put(0xa80, {0x300128, 1, 0xb80});
        put(0xaa0, {0x2dc04015, 1, 0, 0, 16});
        put(0xac0, {0x19, 64, 0xb40});
        put(0xae0, {0x1c299901});
        put(0xb00, {0x2ec00022, 0x30003, 0x1688, 0, 0xb20});
        put(0xb20, {0x0200011a, 1024, 0x1000, 0, 1024, 0, 0, 0x30003});
        for (unsigned i = 0; i < 4; ++i)
            put(0xb40 + i * 16, {tmex::fp::bits(i & 1 ? 4.f : 0.f),
                                 tmex::fp::bits(i & 2 ? 4.f : 0.f), 0, 0x3f800000});
        const uint64_t shader[] = {
            0x3710020212000000ULL, 0x006d0118001000c0ULL, 0x0060040000200081ULL,
            0x04610500002000c0ULL, 0x275002da5f020084ULL, 0x3f1b0284b28000f0ULL,
        };
        std::memcpy(mem + 0xb80 / 4, shader, sizeof(shader));
    }

    bool render()
    {
        auto pixel = [&](unsigned x, unsigned y, const tmex::GraphicsState::Target& target) {
            if (fail_pixel || x >= 4 || y >= 4 || target.format != (187u << 12)) return false;
            ++count[y * 4 + x];
            std::memcpy(rgba + y * 4 + x, target.color, 4);
            return true;
        };
        return tiler.rasterize(*this, 4, 4, pixel);
    }
};

TEST_F(TmexTiler, IndexedQuadExecutesBothProgramsAndOwnsEachEdgeOnce)
{
    mem[0x250 / 4] = 0xe4c00000; // always, no depth writes
    ASSERT_TRUE(draw(idvs));
    EXPECT_EQ(vs_fetches, 6u);
    EXPECT_EQ(fs_fetches, 0u);
    std::memset(mem + 0x800 / 4, 0, 128); // fragment job consumes vertex outputs
    ASSERT_TRUE(render());
    EXPECT_EQ(fs_fetches, 2u);
    ASSERT_TRUE(render()); // no stale primitives replayed
    for (unsigned i = 0; i < 16; ++i) {
        EXPECT_EQ(count[i], 1u);
        EXPECT_EQ(rgba[i], 0xff000000u | ((2 * (i % 4) + 1) * 255 + 4) / 8 |
                           ((((2 * (i / 4) + 1) * 255 + 4) / 8) << 8));
    }
}

TEST_F(TmexTiler, FullSurfaceTriangleFan)
{
    sr[33] = 4;
    sr[48] = sr[50] = 0;
    mem[0x250 / 4] = 0xe4c00000;
    ASSERT_TRUE(draw(0x0c0000020004000cULL));
    ASSERT_TRUE(render());
    for (unsigned i : count) EXPECT_EQ(i, 1u);
    EXPECT_EQ(rgba[0], 0xff002020u);
    EXPECT_EQ(rgba[15], 0xff00dfdfu);
}

TEST_F(TmexTiler, DescriptorVaryingReadsCompletedVertexPackets)
{
    // FS table 1, entry 0. VS uses entries 1 and 2 in the same SRT.
    sr[2] = sr[0];
    const uint32_t attr[] = {0x2fc00065, 61, 1024, 1, 0x00200010};
    std::memcpy(mem + 0x140 / 4, attr, sizeof(attr));
    const uint64_t fs[] = {0x0710020432000100ULL, 0x3f1b0284320000f0ULL};
    std::memcpy(mem + 0x500 / 4, fs, sizeof(fs));
    ASSERT_TRUE(draw(idvs));
    ASSERT_TRUE(render());
    EXPECT_EQ(rgba[0], 0xff002020u);
    EXPECT_EQ(rgba[15], 0xff00dfdfu);
    mem[0x140 / 4 + 3] = 0; // v15 buffer 0 holds positions, not generic varyings
    ASSERT_TRUE(draw(idvs));
    EXPECT_FALSE(render());
}

TEST_F(TmexTiler, ClearShaderStagesAtestDatum)
{
    // Mesa v15 full-surface clear, four FAU words and a register ATEST.
    const uint64_t fs[] = {
        0x20610100002000eaULL, 0x07d2000100810780ULL, 0x3461010000200006ULL,
        0x0061050000200007ULL, 0x0061020000200004ULL, 0x0061030000200005ULL,
        0x2460040000200081ULL, 0x3f1b0284308000f0ULL,
    };
    const float clear[] = {.05f, .1f, .16f, 1.f};
    std::memcpy(mem + 0x500 / 4, fs, sizeof(fs));
    std::memcpy(mem + 0x710 / 4, clear, sizeof(clear));
    sr[10] = 0x700;
    sr[11] = 4u << 24;
    sr[33] = 4;
    mem[0x250 / 4] = 0xe4c00000;
    mem[0x28c / 4] = 0xe3010;
    ASSERT_TRUE(draw(0x0c0000020004000cULL));
    ASSERT_TRUE(render());
    for (auto color : rgba) EXPECT_EQ(color, 0xff291a0du);
}

TEST_F(TmexTiler, UniformFragmentsShareSliceAcrossDraws)
{
    // Nine instructions per pixel put the yield in the middle of a shader.
    const uint64_t fs[] = {
        0x20610100002000eaULL, 0x07d2000100810780ULL, 0x3461010000200006ULL,
        0x0061050000200007ULL, 0x0061020000200004ULL, 0x0061030000200005ULL,
        0x0061030000200005ULL, 0x2460040000200081ULL, 0x3f1b0284308000f0ULL,
    };
    const float clear[] = {.05f, .1f, .16f, 1.f};
    std::memcpy(mem + 0x500 / 4, fs, sizeof(fs));
    std::memcpy(mem + 0x710 / 4, clear, sizeof(clear));
    sr[10] = 0x700;
    sr[11] = 4u << 24;
    sr[33] = 4;
    sr[43] = 0xf000f;
    sr[45] = 0x100010;
    mem[0x250 / 4] = 0xe4c00000;
    for (unsigned i = 0; i < 4; ++i) {
        auto* vertex = mem + 0x800 / 4 + i * 8;
        if (vertex[0]) vertex[0] = tmex::fp::bits(16);
        if (vertex[1]) vertex[1] = tmex::fp::bits(16);
    }
    for (unsigned i = 0; i < 60; ++i) ASSERT_TRUE(draw(0x0c0000020004000cULL));
    unsigned written = 0;
    bool park = false;
    auto pixel = [&](unsigned, unsigned, const tmex::GraphicsState::Target& target) {
        uint32_t color;
        std::memcpy(&color, target.color, 4);
        ++written;
        return color == 0xff291a0du;
    };
    ASSERT_FALSE(tiler.rasterize(*this, 16, 16, pixel, &park));
    ASSERT_TRUE(tiler.paused());
    EXPECT_EQ(written, tmex::ShaderCache::slice_size / 9);
    ASSERT_TRUE(tiler.rasterize(*this, 16, 16, pixel, &park));
    EXPECT_EQ(written, 60u * 256);
}

TEST_F(TmexTiler, DepthScissorAndPerspectiveAcrossDraws)
{
    sr[42] = 1;
    sr[43] = 0x20003;
    mem[0x800 / 4 + 3] = tmex::fp::bits(2);
    ASSERT_TRUE(draw(idvs));
    for (unsigned i = 0; i < 4; ++i) {
        mem[0x800 / 4 + i * 8 + 2] = tmex::fp::bits(.75f);
        mem[0x800 / 4 + i * 8 + 6] = tmex::fp::bits(1);
    }
    ASSERT_TRUE(draw(idvs));
    ASSERT_TRUE(render());
    EXPECT_EQ(count[0], 0u);
    EXPECT_EQ(count[12], 0u);
    EXPECT_EQ(count[1], 1u);
    EXPECT_EQ(rgba[1], 0xff00143bu); // (3,1)/13 after 1/w correction
    ASSERT_EQ(tiler.depth.size(), 16u);
    EXPECT_EQ(tiler.depth[0], 1.f);
    EXPECT_EQ(tiler.depth[1], .5f);
}

TEST_F(TmexTiler, BlendUsesClearedDestinationAndPreservesDrawOrder)
{
    mem[0x250 / 4] = 0xe4c00000; // always
    mem[0x280 / 4] = 0x201; // load destination
    mem[0x284 / 4] = 0xf0000000 | (0x122 << 12) | 0x503; // src over dst, src alpha
    mem[0x288 / 4] = 0x1a;
    for (unsigned i = 0; i < 4; ++i)
        mem[0x800 / 4 + i * 8 + 7] = tmex::fp::bits(.5f);
    ASSERT_TRUE(draw(idvs));
    ASSERT_TRUE(draw(idvs));
    EXPECT_FALSE(render()); // no destination preload
    tiler.color_cleared = true;
    tiler.clear_color[2] = 255;
    ASSERT_TRUE(render());
    EXPECT_EQ(rgba[0], 0x80401818u);
    EXPECT_EQ(count[0], 2u);
}

TEST_F(TmexTiler, BackFaceCullUsesFramebufferWinding)
{
    sr[57] = (1u << 16) | (1u << 18);
    ASSERT_TRUE(draw(idvs));
    ASSERT_TRUE(render());
    EXPECT_EQ(fs_fetches, 0u);
    sr[57] = 1u << 18;
    ASSERT_TRUE(draw(idvs));
    ASSERT_TRUE(render());
    EXPECT_EQ(count[0], 1u);
}

TEST_F(TmexTiler, Rotated4xDepthPersistsPerSampleAcrossDraws)
{
    rotated4x();
    sr[33] = 3; // Near red triangle, x >= y
    solid(.25f, 1, 0);
    ASSERT_TRUE(draw(idvs));
    sr[33] = 6; // Far blue quad
    solid(.75f, 0, 1);
    ASSERT_TRUE(draw(idvs));
    ASSERT_TRUE(render());
    ASSERT_EQ(tiler.depth.size(), 64u);
    for (unsigned y = 0; y < 4; ++y) {
        for (unsigned x = 0; x < 4; ++x) {
            const unsigned p = y * 4 + x;
            EXPECT_EQ(count[p], 1u);
            EXPECT_EQ(rgba[p], x > y ? 0xff0000ffu : x < y ? 0xffff0000u : 0xff800080u);
            for (unsigned s = 0; s < 4; ++s)
                EXPECT_EQ(tiler.depth[4 * p + s], x > y || (x == y && s < 2) ? .25f : .75f);
        }
    }
}

TEST_F(TmexTiler, FrontAndBackStencilUseSeparateMasksOnEachSample)
{
    rotated4x();
    tiler.samples.stencil = true;
    tiler.samples.stencil_clear = 0xa5;
    sr[33] = 3;
    auto* zs = mem + 0x240 / 4;
    zs[0] = 0x80002877; // front Always, Keep/Zero/Replace, back Never
    zs[1] = 0xffff0f0f;
    zs[2] = 0x3b;
    solid(.25f, 1, 0);
    ASSERT_TRUE(draw(idvs));
    sr[33] = 6;
    sr[57] |= 1u << 16;
    zs[0] = 0x80000007 | (2u << 16) | (6u << 19) | (2u << 22) | (3u << 25);
    zs[1] = 0xff000f00;
    zs[2] = 0xab00; // back Equal, IncrSat/Zero/Invert
    zs[4] = 0x8cc00000; // Greater
    solid(.75f, 0, 1);
    ASSERT_TRUE(draw(idvs));
    ASSERT_TRUE(render());
    ASSERT_EQ(tiler.stencil.size(), 64u);
    for (unsigned i = 0; i < 64; ++i) {
        const unsigned x = (i / 4) % 4, y = i / 16;
        const bool near = x > y || (x == y && i % 4 < 2);
        EXPECT_EQ(tiler.stencil[i], near ? 0xa4 : 0xa6);
        EXPECT_EQ(tiler.depth[i], near ? .75f : 1.f);
    }
}

TEST_F(TmexTiler, ResumeDoesNotReplayAnEarlyStencilIncrement)
{
    rotated4x();
    tiler.samples.stencil = true;
    tiler.samples.stencil_clear = 0x11;
    mem[0x240 / 4] = 0x8000c027; // front Equal, increment on depth pass
    mem[0x244 / 4] = 0x000f00ff;
    mem[0x248 / 4] = 0x81; // low nibble equals the clear
    sr[58] &= ~2u; // suppress sample 1
    ASSERT_TRUE(draw(idvs));
    for (bool late : {false, true}) {
        bool park = true;
        auto pixel = [](unsigned, unsigned, const tmex::GraphicsState::Target&) { return true; };
        ASSERT_FALSE(tiler.rasterize(*this, 4, 4, pixel, &park));
        ASSERT_TRUE(tiler.paused());
        EXPECT_EQ(tiler.stencil[0], late ? 0x11 : 0x12);
        park = false;
        ASSERT_TRUE(tiler.rasterize(*this, 4, 4, pixel, &park));
        for (unsigned i = 0; i < 64; ++i)
            EXPECT_EQ(tiler.stencil[i], i % 4 == 1 ? 0x11 : 0x12);
        if (!late) {
            sr[57] |= 0x30;
            ASSERT_TRUE(draw(idvs));
        }
    }
}

TEST_F(TmexTiler, StencilDepthFailSelectsWrapSaturateOrZero)
{
    rotated4x();
    tiler.samples.stencil = true;
    tiler.depth_clear = .25f;
    const unsigned expected[2][8] = {{0, 42, 0, 255, 1, 255, 1, 0},
                                     {255, 42, 0, 0, 0, 254, 255, 254}};
    for (unsigned op = 0; op < 8; ++op) {
        for (unsigned hi = 0; hi < 2; ++hi) {
            tiler.samples.stencil_clear = hi * 255;
            mem[0x240 / 4] = 0x80000077 | (op << 10); // Always, depth fails
            mem[0x244 / 4] = UINT32_MAX;
            mem[0x248 / 4] = 42;
            ASSERT_TRUE(draw(idvs));
            ASSERT_TRUE(render());
            for (auto s : tiler.stencil) EXPECT_EQ(s, expected[hi][op]);
            for (auto z : tiler.depth) EXPECT_EQ(z, .25f);
        }
    }
    EXPECT_EQ(fs_fetches, 0u);
}

TEST_F(TmexTiler, SampleMaskAndInvertedMaskResolveWithClear)
{
    rotated4x();
    solid(.25f, 1, 0);
    // Actual ATEST and BLEND sequence emitted for vec4(1,0,0,1).
    const uint64_t fs[] = {
        0x22a1000001e000c0ULL, 0x07d6000100ead080ULL, 0x346d0100003c00c0ULL,
        0x0060020000200081ULL, 0x24610300002000dbULL, 0x3f1b0282338000f0ULL,
    };
    std::memcpy(mem + 0x500 / 4, fs, sizeof(fs));
    for (unsigned mask : {1u, 0xfffeu}) {
        sr[58] = 0x10000 | mask;
        ASSERT_TRUE(draw(idvs));
        ASSERT_TRUE(render());
        for (unsigned i = 0; i < 16; ++i) {
            EXPECT_EQ(rgba[i], mask == 1 ? 0xff000040u : 0xff0000bfu);
            for (unsigned s = 0; s < 4; ++s)
                EXPECT_EQ(tiler.depth[4 * i + s], mask & (1u << s) ? .25f : 1.f);
        }
    }
}

TEST_F(TmexTiler, D16QuantizesBothOperandsBeforeDepthComparison)
{
    rotated4x();
    tiler.samples.depth_unorm_max = 0xffff;
    tiler.depth_clear = .500001f;
    solid(.5f, 1, 0);
    ASSERT_TRUE(draw(idvs));
    ASSERT_TRUE(render());
    ASSERT_EQ(tiler.depth.size(), 64u);
    EXPECT_EQ(tiler.depth[0], 32768.f / 65535.f);
    EXPECT_EQ(fs_fetches, 0u); // Equal after quantization, GL_LESS rejects.
    tiler.samples.depth_unorm_max = 0;
    ASSERT_TRUE(draw(idvs));
    ASSERT_TRUE(render());
    EXPECT_EQ(tiler.depth[0], .5f);
    EXPECT_EQ(rgba[0], 0xff0000ffu);
}

TEST_F(TmexTiler, AlphaToCoverageControlsColorAndDepthPerSample)
{
    rotated4x();
    solid(.25f, 1, 0);
    sr[57] |= (1u << 20) | (1u << 22); // modifies coverage, alpha-to-coverage
    const uint64_t fs[] = {
        0x37100244ba000000ULL, // LD_VAR_BUF_IMM.f32.v4.sample
        0x37d4000100ea0500ULL, // ATEST r0, r5 (alpha)
        0x3f1b0284320000f0ULL, // BLEND.end rt0
    };
    std::memcpy(mem + 0x500 / 4, fs, sizeof(fs));
    for (unsigned i = 0; i < 4; ++i) mem[0x800 / 4 + 8 * i + 7] = tmex::fp::bits(.5f);
    ASSERT_TRUE(draw(idvs));
    ASSERT_TRUE(render());
    for (unsigned i = 0; i < 16; ++i) {
        EXPECT_EQ(rgba[i], 0xc0000080u);
        for (unsigned s = 0; s < 4; ++s)
            EXPECT_EQ(tiler.depth[4 * i + s], s < 2 ? .25f : 1.f);
    }
}

TEST_F(TmexTiler, StagedAtestDatumUsesTheSameAlphaThreshold)
{
    // msaa-readback --alpha, Panfrost 26.2. The fragment program takes
    // FP16 alpha from u5.h1 and moves the ATEST datum through r1.
    rotated4x();
    sr[57] = 0x005801ba; // Force Late ZS update after alpha-to-coverage
    tiler.samples.stencil = true;
    mem[0x240 / 4] = 0x8000c077; // front Always, increment on depth pass
    mem[0x244 / 4] = UINT32_MAX;
    sr[10] = 0x700;
    sr[11] = 3u << 24;
    const uint64_t fs[] = {
        0x20610100002000eaULL, 0x07d2000108810580ULL, 0x3461020000200004ULL,
        0x2461030000200005ULL, 0x3f1b0282338000f0ULL,
    };
    std::memcpy(mem + 0x500 / 4, fs, sizeof(fs));
    mem[0x710 / 4] = 0x00003c00;
    const uint32_t alpha[] = {0, 0x38000000, 0x3c000000};
    for (unsigned pass = 0; pass < 3; ++pass) {
        mem[0x714 / 4] = alpha[pass];
        std::memset(count, 0, sizeof(count));
        ASSERT_TRUE(draw(idvs));
        ASSERT_TRUE(render());
        for (unsigned i = 0; i < 16; ++i) {
            EXPECT_EQ(count[i], unsigned(pass != 0));
            if (pass) {
                EXPECT_EQ(rgba[i], pass == 1 ? 0xc0000080u : 0xff0000ffu);
            }
            for (unsigned s = 0; s < 4; ++s) {
                EXPECT_EQ(tiler.depth[4 * i + s], s < pass * 2 ? .5f : 1.f);
                EXPECT_EQ(tiler.stencil[4 * i + s], s < pass * 2 ? 1 : 0);
            }
        }
    }
}

TEST_F(TmexTiler, Mesa2x8x16xVerticalEdgeAndHighSampleMask)
{
    // Mesa pan_samples.c positions in 1/16-pixel units. The vertical
    // edge is between grid points, as in the guest readback probe.
    using Position = tmex::SamplePattern::Position;
    const Position rotated2[] = {{12, 12}, {4, 4}};
    const Position d3d8[] = {
        {9, 5}, {7, 11}, {13, 9}, {5, 3}, {3, 13}, {1, 7}, {11, 15}, {15, 1},
    };
    const Position d3d16[] = {
        {9, 9}, {7, 5}, {5, 10}, {12, 7}, {3, 6}, {10, 13}, {13, 11}, {11, 3},
        {6, 14}, {8, 1}, {4, 2}, {2, 12}, {0, 8}, {15, 4}, {14, 15}, {1, 0},
    };
    tiler.color_cleared = true;
    tiler.clear_color[3] = 255;
    sr[57] |= 1u << 19;
    solid(.25f, 1, 0);
    for (unsigned n : {2u, 8u, 16u}) {
        const auto* positions = n == 2 ? rotated2 : n == 8 ? d3d8 : d3d16;
        tiler.samples.count = n;
        for (unsigned s = 0; s < n; ++s)
            tiler.samples.positions[s] = {uint16_t(positions[s].x * 16), uint16_t(positions[s].y * 16)};
        for (unsigned idx : {1u, 2u}) mem[0x800 / 4 + 8 * idx] = tmex::fp::bits(2 + 15.f / 32.f);
        sr[58] = 0x1ffff;
        ASSERT_TRUE(draw(idvs));
        ASSERT_TRUE(render());
        for (unsigned y = 0; y < 4; ++y) {
            EXPECT_EQ(rgba[y * 4], 0xff0000ffu);
            EXPECT_EQ(rgba[y * 4 + 2], 0xff000080u);
        }
        for (unsigned idx : {1u, 2u}) mem[0x800 / 4 + 8 * idx] = tmex::fp::bits(4);
        sr[58] = 0x10000 | (1u << (n - 1));
        ASSERT_TRUE(draw(idvs));
        ASSERT_TRUE(render());
        for (unsigned i = 0; i < 16; ++i) EXPECT_EQ(rgba[i], 0xff000000u | (256 / n));
    }
}

TEST_F(TmexTiler, ResolveHighPrecisionTilesByComponent)
{
    rotated4x();
    solid(.25f, .5f, 1.f);
    tiler.clear_color[3] = 0;
    sr[58] = 0x10003; // Two samples receive the fragment, two stay zero.
    struct Case { unsigned blend, tile, expected; };
    const Case formats[] {
        {238u << 12, 67u << 12, 0xa0000100},
        {199u << 12, (199u << 12) | 16, 0x3400},
        {207u << 12, (207u << 12) | 16, 0x3400},
        {89u << 12, (89u << 12) | 16, 0x70000340},
    };
    for (const auto& f : formats) {
        SCOPED_TRACE(f.blend);
        tiler.samples.color_format = f.tile;
        mem[0x28c / 4] = f.blend;
        ASSERT_TRUE(draw(idvs));
        unsigned written = 0;
        auto pixel = [&](unsigned, unsigned, const tmex::GraphicsState::Target& target) {
            uint32_t value;
            std::memcpy(&value, target.color, 4);
            EXPECT_EQ(target.format, f.tile);
            EXPECT_EQ(value, f.expected);
            ++written;
            return true;
        };
        ASSERT_TRUE(tiler.rasterize(*this, 4, 4, pixel));
        EXPECT_EQ(written, 16u);
    }
}

TEST_F(TmexTiler, SampleFrequencyInterpolationAndLayeredColor)
{
    rotated4x();
    tiler.samples.layered = true;
    sr[57] |= 1u << 11;
    ASSERT_TRUE(draw(idvs));
    unsigned mask = 0;
    auto pixel = [&](unsigned x, unsigned y, const tmex::GraphicsState::Target& out) {
        if (x || y) return true;
        if (out.sample >= 4) return false;
        const auto& p = tiler.samples.positions[out.sample];
        EXPECT_EQ(out.color[0], p.x / 4);
        EXPECT_EQ(out.color[1], p.y / 4);
        mask |= 1u << out.sample;
        return true;
    };
    ASSERT_TRUE(tiler.rasterize(*this, 4, 4, pixel));
    EXPECT_EQ(mask, 15u);
}

TEST_F(TmexTiler, ResolveShaderFetchesSamplesWrittenByTheFragmentPass)
{
    rotated4x();
    sr[57] |= 1u << 11; // sample-frequency FS
    ASSERT_TRUE(draw(idvs));
    uint32_t frame[56] {};
    frame[29] = frame[30] = 0x30003;
    frame[33] = 0x12;
    frame[38] = 0x900;
    frame[44] = 0x940;
    auto* rt = mem + 0x900 / 4;
    rt[0] = 1u << 26;
    rt[1] = 0x8688b199; // 4 independent U-tiled RGBA8 sample layers
    rt[8] = 0x1000;
    rt[10] = rt[11] = 1024;
    std::memcpy(mem + 0x940 / 4, tiler.samples.positions, 16);
    auto access = [&](uint64_t va, void* data, size_t n, bool write, bool exec) {
        if (!write) return (*this)(va, data, n, false, exec);
        if (exec || va < 0x1000 || va >= sizeof(mem) || n > sizeof(mem) - va) return false;
        std::memcpy(reinterpret_cast<uint8_t*>(mem) + va, data, n);
        return true;
    };
    ASSERT_TRUE(tmex::Framebuffer::render(access, frame, 0x0e000000381c0000ULL, tiler));

    // Read the same GPU VA using Mesa's 2D MS texture and Generic Plane.
    // A misplaced sample or a different U-interleave changes the gradient.
    const uint64_t resource[] = {0x01000000000009c0ULL, 32};
    const uint32_t tex[] = {0x2ec00022, 0x30003, 0x1688, 0x4000, 0x9e0, 0, 0, 0};
    const uint32_t plane[] = {0x0200011a, 4096, 0x1000, 0, 1024, 0, 1024, 0x30003};
    std::memcpy(mem + 0x9a0 / 4, resource, sizeof(resource));
    std::memcpy(mem + 0x9c0 / 4, tex, sizeof(tex));
    std::memcpy(mem + 0x9e0 / 4, plane, sizeof(plane));
    constexpr uint64_t word = 0x03693c5a1f000000ULL; // TEX_FETCH.f32.rgba @r60..r61
    auto source = [](unsigned, uint32_t&) { return false; };
    tmex::image::DescriptorCache cache;
    for (unsigned sample = 0; sample < 4; ++sample) {
        auto handle = [&](unsigned i, uint64_t& value) {
            value = 0x10001800ULL | (uint64_t(sample) << 40);
            return i == 0;
        };
        for (unsigned i = 0; i < 16; ++i) {
            uint32_t r[64] {};
            r[60] = i % 4;
            r[61] = i / 4;
            ASSERT_TRUE(tmex::execute_image(tmex::v15::decode(word), word, r, 60, 64,
                source, handle, access, sizeof(mem), 0x983, tmex::fp::Ftz::Preserve, &cache));
            const auto& p = tiler.samples.positions[sample];
            auto unorm = [](unsigned u) {
                return tmex::fp::bits(float((255 * u + 512) / 1024) / 255.f);
            };
            EXPECT_EQ(r[0], unorm(256 * (i % 4) + p.x));
            EXPECT_EQ(r[1], unorm(256 * (i / 4) + p.y));
            EXPECT_EQ(r[2], 0u);
            EXPECT_EQ(r[3], 0x3f800000u);
        }
    }
}

TEST_F(TmexTiler, IntersectPreloadResumesAndFeedsDestinationBlend)
{
    uint32_t frame[56] {};
    preload_frame(frame);
    solid(.5f, 1, 0);
    for (unsigned i = 0; i < 4; ++i)
        mem[0x800 / 4 + i * 8 + 7] = tmex::fp::bits(.5f);
    mem[0x250 / 4] = 0xe4c00000;
    mem[0x280 / 4] = 0x201;
    mem[0x284 / 4] = 0xf0122503;
    mem[0x288 / 4] = 0x1a;
    sr[43] = 0x30001; // only the left two columns
    ASSERT_TRUE(draw(idvs));
    auto* tile = mem + 0x1000 / 4;
    std::fill_n(tile, 256, 0xffff0000);
    tile[1] = 0xff400000;
    bool park = false;
    unsigned samples = 0, stores = 0;
    auto dma = [&](uint64_t va, void* data, size_t n, bool write, bool exec) {
        if (!write) {
            if (va >= 0x1000 && !exec && ++samples == 1) park = true;
            return (*this)(va, data, n, false, exec);
        }
        if (va < 0x1000 || va >= 0x1400 || n > 0x1400 - va || exec) return false;
        stores += n / 4;
        std::memcpy(reinterpret_cast<uint8_t*>(mem) + va, data, n);
        return true;
    };
    tmex::Framebuffer::Frame saved;
    auto pass = [&]() {
        return tmex::Framebuffer::render(dma, frame, 0x0e000000381c0000ULL, tiler, &saved, &park);
    };
    ASSERT_FALSE(pass());
    ASSERT_TRUE(tiler.paused());
    EXPECT_EQ(stores, 0u);
    park = false;
    ASSERT_TRUE(pass());
    EXPECT_FALSE(tiler.paused());
    EXPECT_EQ(samples, 16u);
    EXPECT_EQ(stores, 8u); // preload is clean
    EXPECT_EQ(tile[0], 0x80800080u);
    EXPECT_EQ(tile[1], 0x80200080u);
    EXPECT_EQ(tile[4], 0xffff0000u);
}

TEST_F(TmexTiler, RejectsInvalidPreFrameShadersWithoutWriteback)
{
    uint32_t frame[56] {};
    preload_frame(frame);
    ASSERT_TRUE(draw(idvs));
    for (unsigned flags : {1, 6, 8, 64, 512}) {
        frame[32] = 0x7000 | flags;
        EXPECT_FALSE(tmex::Framebuffer::render(*this, frame, 0x0e000000381c0000ULL, tiler));
    }
    frame[32] = 0x7002;
    frame[46] += 8;
    EXPECT_FALSE(tiler.preload_frame(*this, frame));
    frame[46] -= 8;
    for (unsigned off : {0x940, 0x944, 0x968, 0x970, 0x9a0, 0x9a8, 0xa80, 0xaa0, 0xac0, 0xb50}) {
        const uint32_t saved = mem[off / 4];
        mem[off / 4] = 0;
        EXPECT_FALSE(tiler.preload_frame(*this, frame)) << off;
        mem[off / 4] = saved;
    }
}

TEST_F(TmexTiler, PrepassAndColorPreloadResumeBeforeDestinationBlend)
{
    // Mesa RGBA8 + D24S8. Preserve the captured pre-frame programs and
    // place their resources in separate linear 4x4 planes with row padding.
    for (unsigned layers : {1u, 4u}) {
        SCOPED_TRACE(layers);
        const bool ms = layers > 1;
        uint32_t frame[56] {};
        preload_frame(frame);
        frame[32] = 0x702a;
        frame[33] = ms ? 0x20001612 : 0x10001800;
        frame[34] = 0x50000;
        frame[40] = 0xd40;
        frame[44] = 0xd00;
        frame[46] = 0xc00;
        if (ms) rotated4x();
        std::memcpy(mem + 0xd00 / 4, tiler.samples.positions, 16);

        auto* color = mem + 0xc00 / 4;
        auto* depth = mem + 0xc80 / 4;
        std::copy_n(mem + 0x940 / 4, 32, color);
        std::copy_n(color, 32, depth);
        color[0] = ms ? 0x80a03 : 0x203;
        depth[0] = ms ? 0x80a3e : 0x23e;
        depth[1] = 0xffff;
        depth[12] = 0;
        depth[24] = 0xe04;
        depth[26] = 0xe40;
        mem[0x9c0 / 4] = 0xc24f24f7;
        mem[0x9d0 / 4] = 0xee800000;
        std::copy_n(mem + 0xa40 / 4, 16, mem + 0xe00 / 4);
        mem[0xe30 / 4] = 0xe60;
        mem[0xe38 / 4] = 64;
        std::copy_n(mem + 0xa80 / 4, 8, mem + 0xe40 / 4);
        mem[0xe48 / 4] = 0xf00;
        const uint64_t color_shader[] = {
            0x0710020212000000ULL, 0x34600103004c0082ULL, 0x00600203004c0083ULL,
            0x006d030000001fc0ULL, 0x016a03001083cc00ULL, 0x017e0300c0c0c083ULL,
            0x017b0300c083c0c0ULL, 0x0060040000200081ULL, 0x0060050000200082ULL,
            0x0060060000200083ULL, 0x006d0118001000c0ULL, 0x0060020000200081ULL,
            0x00610300002000c0ULL, 0x2768045b5f020882ULL, 0x3f1b0284b28000f0ULL,
        };
        const uint64_t zs_shader[] = {
            0x0710020212000000ULL, 0x34600103004c0082ULL, 0x00600203004c0083ULL,
            0x006d030000001fc0ULL, 0x016a03001083cc00ULL, 0x017e0300c0c0c083ULL,
            0x017b0300c083c0c0ULL, 0x0060040000200001ULL, 0x0060050000200002ULL,
            0x0060060000200003ULL, 0x006d0718001000c0ULL, 0x0060080000200087ULL,
            0x00610900002000c0ULL, 0x0368044351040888ULL, 0x0060060000200081ULL,
            0x0060070000200082ULL, 0x0060080000200083ULL, 0x006d0118011000c0ULL,
            0x0060020000200081ULL, 0x00610300002000c0ULL, 0x2368064392010882ULL,
            0x23d6000100ead080ULL, 0x3fd0000903808184ULL,
        };
        const uint64_t single_zs[] = {
            0x3710020212000000ULL, 0x006d0118001000c0ULL, 0x0060040000200081ULL,
            0x04610500002000c0ULL, 0x035002c251010084ULL, 0x006d0418011000c0ULL,
            0x00610500002000c0ULL, 0x235002c292020084ULL, 0x23d6000100ead080ULL,
            0x3fd0000903808281ULL,
        };
        if (ms) {
            std::memcpy(mem + 0xb80 / 4, color_shader, sizeof(color_shader));
            std::memcpy(mem + 0xf00 / 4, zs_shader, sizeof(zs_shader));
        } else {
            std::memcpy(mem + 0xf00 / 4, single_zs, sizeof(single_zs));
        }
        for (unsigned i = 0; i < 3; ++i) {
            auto* tex = mem + (i ? 0xe60 + 32 * (i - 1) : 0xb00) / 4;
            auto* plane = mem + (0xd80 + 32 * i) / 4;
            tex[0] = i == 0 ? 0x2ec00022 : i == 1 ? 0x13400022 : 0x17400822;
            tex[1] = 0x30003;
            tex[2] = i ? 0 : 0x688;
            tex[3] = ms ? 0x4000 : 0;
            tex[4] = 0xd80 + 32 * i;
            plane[0] = i == 2 ? 0x1400021a : 0x0200021a;
            plane[1] = layers * 256;
            plane[2] = i ? 0x1400 : 0x1000;
            plane[4] = 64;
            plane[6] = ms ? 256 : 0;
            plane[7] = tex[1];
        }
        auto* rt = mem + 0x900 / 4;
        rt[1] = ms ? 0x0688b299 : 0x06888299;
        rt[10] = 64;
        rt[11] = 256;
        auto* zs = mem + 0xd40 / 4;
        zs[0] = ms ? 0x325 : 0x25;
        zs[8] = 0x1400;
        zs[10] = 64;
        zs[11] = 256;
        const uint32_t initial[] = {0xa5400000, 0xabbfffff, 0xab400000, 0xa5bfffff};
        for (unsigned s = 0; s < layers; ++s) {
            const unsigned profile = ms ? s : 1;
            std::fill_n(mem + 0x1000 / 4 + s * 64, 64, 0xff000000u | (profile << 22));
            std::fill_n(mem + 0x1400 / 4 + s * 64, 64, initial[profile]);
        }
        // Only profile 1 passes both stencil and depth. It blends red over
        // the original blue and increments stencil in the left two columns.
        solid(.5f, 1, 0);
        for (unsigned i = 0; i < 4; ++i)
            mem[0x800 / 4 + i * 8 + 7] = tmex::fp::bits(.5f);
        sr[43] = 0x30001;
        mem[0x240 / 4] = 0x8000c027;
        mem[0x244 / 4] = 0x00ff00ff;
        mem[0x248 / 4] = 0xab;
        mem[0x280 / 4] = 0x201;
        mem[0x284 / 4] = 0xf0122503;
        mem[0x288 / 4] = 0x1a;
        ASSERT_TRUE(draw(idvs));
        // Reject an invalid slot without queueing any part of the prepass.
        for (auto* flags : {color, depth}) {
            *flags ^= 1u << 11;
            EXPECT_FALSE(tmex::Framebuffer::render(*this, frame, 0x0e000000381c0000ULL, tiler));
            *flags ^= 1u << 11;
        }

        bool park = false;
        unsigned color_reads = 0, depth_reads = 0, stores = 0;
        auto dma = [&](uint64_t va, void* data, size_t n, bool write, bool exec) {
            if (!write) {
                if (va >= 0x1000 && ++(va < 0x1400 ? color_reads : depth_reads) == 3) park = true;
                return (*this)(va, data, n, false, exec);
            }
            if (va < 0x1000 || va >= sizeof(mem) || n > sizeof(mem) - va || exec) return false;
            if (va < 0x1400) stores += n / 4;
            std::memcpy(reinterpret_cast<uint8_t*>(mem) + va, data, n);
            return true;
        };
        tmex::Framebuffer::Frame saved;
        auto pass = [&]() {
            return tmex::Framebuffer::render(dma, frame, 0x0e000000381c0000ULL, tiler, &saved, &park);
        };
        for (unsigned i = 0; i < 2; ++i) {
            ASSERT_FALSE(pass());
            ASSERT_TRUE(tiler.paused());
            EXPECT_EQ(color_reads, i ? 3u : 0u);
            EXPECT_EQ(depth_reads, i ? 32 * layers : 3u);
            EXPECT_EQ(stores, 0u);
            park = false;
        }
        ASSERT_TRUE(pass());
        EXPECT_EQ(color_reads, 16 * layers);
        EXPECT_EQ(depth_reads, 32 * layers);
        EXPECT_EQ(stores, 8u);
        for (unsigned s = 0; s < layers; ++s) {
            const unsigned profile = ms ? s : 1;
            for (unsigned i = 0; i < 64; ++i) {
                const bool changed = profile == 1 && i % 16 < 2;
                EXPECT_EQ(mem[0x1000 / 4 + s * 64 + i],
                          changed ? 0x80200080u : 0xff000000u | (profile << 22));
                EXPECT_EQ(mem[0x1400 / 4 + s * 64 + i], changed ? 0xac800000u : initial[profile]);
            }
        }
    }
}

TEST_F(TmexTiler, DepthPrepassRestoresEachSampleBeforeScissoredDraw)
{
    // 4x ZS_EMIT pre-frame shader captured after a glFinish and a color
    // clear. The same depth attachment is read as a texture and written
    // back. Keep two near samples and update two far ones inside the clip.
    uint32_t frame[56] {};
    preload_frame(frame);
    frame[32] = 0x7028;
    frame[33] = 0x20001612;
    frame[40] = 0xd40;
    frame[44] = 0xd00;
    frame[46] = 0xc00;
    auto* rt = mem + 0x900 / 4;
    rt[1] = 0x86889299;
    rt[8] = 0xe00;
    rt[10] = 64;
    std::fill_n(rt + 12, 4, 0xff000000u);
    auto* dcd = mem + 0xc80 / 4;
    std::copy_n(mem + 0x940 / 4, 32, dcd);
    dcd[0] = 0x80a3e;
    dcd[1] = 0xffff;
    dcd[12] = 0;
    mem[0x9d0 / 4] = 0xee800000;
    for (auto* field : {dcd, dcd + 1, dcd + 12, mem + 0x9d0 / 4}) {
        *field ^= 1;
        EXPECT_FALSE(tiler.preload_frame(*this, frame));
        *field ^= 1;
    }
    rotated4x();
    std::memcpy(mem + 0xd00 / 4, tiler.samples.positions, 16);
    const uint64_t shader[] = {
        0x0710020212000000ULL, 0x34600103004c0082ULL, 0x00600203004c0083ULL,
        0x006d030000001fc0ULL, 0x016a03001083cc00ULL, 0x017e0300c0c0c083ULL,
        0x017b0300c083c0c0ULL, 0x0060040000200081ULL, 0x0060050000200082ULL,
        0x0060060000200083ULL, 0x006d0118001000c0ULL, 0x0060020000200081ULL,
        0x00610300002000c0ULL, 0x2368044351010882ULL, 0x23d6000100ead080ULL,
        0x3fd200090280c081ULL,
    };
    std::memcpy(mem + 0xb80 / 4, shader, sizeof(shader));
    sr[42] = 0x10001;
    sr[43] = 0x20002;
    solid(.5f, 0, 1);
    for (unsigned bits : {16u, 24u, 32u}) {
        SCOPED_TRACE(bits);
        const bool d16 = bits == 16, d24 = bits == 24;
        const unsigned bytes = d16 ? 2 : 4;
        const unsigned stride = bytes * 256;
        frame[34] = d16 ? 0x40000 : d24 ? 0x50000 : 0x60000;
        auto* zs = mem + 0xd40 / 4;
        zs[0] = d16 ? 0x311 : d24 ? 0x314 : 0x31e;
        zs[8] = 0x1000;
        zs[10] = zs[11] = stride;
        auto* tex = mem + 0xb00 / 4;
        tex[0] = d16 ? 0x12c00022 : d24 ? 0x13400022 : 0x13000022;
        tex[2] = 0x1000;
        tex[3] = 0x4000;
        auto* plane = mem + 0xb20 / 4;
        plane[0] = d16 ? 0x0100011a : 0x0200011a;
        plane[1] = stride * 4;
        plane[4] = plane[6] = stride;
        for (unsigned s = 0; s < 4; ++s) {
            auto* data = mem + (0x1000 + stride * s) / 4;
            // Nonzero upper eight bits in D24X8 must be ignored on read.
            const uint32_t z = d16 ? (s & 1 ? 0xbfffbfffu : 0x40004000u) :
                               d24 ? (s & 1 ? 0x55bfffffu : 0x55400000u) :
                                     tmex::fp::bits(s & 1 ? .75f : .25f);
            std::fill_n(data, stride / 4, z);
        }
        bool park = false;
        unsigned reads = 0, stores = 0;
        auto dma = [&](uint64_t va, void* data, size_t n, bool write, bool exec) {
            if (!write) {
                if (va >= 0x1000 && !exec && ++reads == 3) park = true;
                return (*this)(va, data, n, false, exec);
            }
            if (va < 0xe00 || va >= sizeof(mem) || n > sizeof(mem) - va || exec) return false;
            ++stores;
            std::memcpy(reinterpret_cast<uint8_t*>(mem) + va, data, n);
            return true;
        };
        ASSERT_TRUE(draw(idvs));
        tmex::Framebuffer::Frame saved;
        auto pass = [&]() {
            return tmex::Framebuffer::render(dma, frame, 0x0e000000381c0000ULL, tiler, &saved, &park);
        };
        ASSERT_FALSE(pass());
        ASSERT_TRUE(tiler.paused());
        EXPECT_EQ(stores, 0u);
        park = false;
        ASSERT_TRUE(pass());
        EXPECT_FALSE(tiler.paused());
        EXPECT_EQ(reads, 64u);
        ASSERT_EQ(tiler.depth.size(), 64u);
        for (unsigned p = 0; p < 16; ++p) {
            const unsigned x = p % 4, y = p / 4;
            const bool inside = x > 0 && x < 3 && y > 0 && y < 3;
            EXPECT_EQ(mem[0xe00 / 4 + y * 16 + x], inside ? 0xff800000u : 0xff000000u);
            for (unsigned s = 0; s < 4; ++s) {
                const float expect = (s & 1) ? (inside ? .5f : .75f) : .25f;
                EXPECT_FLOAT_EQ(tiler.depth[p * 4 + s], tiler.samples.depth_value(expect));
                uint64_t addr;
                const uint32_t xyz[] = {x, y, 0};
                ASSERT_TRUE(tmex::image::resolve(plane, bytes, xyz, tex, sizeof(mem), addr, s));
                uint32_t encoded = 0;
                std::memcpy(&encoded, reinterpret_cast<uint8_t*>(mem) + addr, bytes);
                EXPECT_EQ(encoded, d16 ? uint32_t(expect * 65535 + .5f) :
                                   d24 ? uint32_t(expect * 16777215. + .5) : tmex::fp::bits(expect));
            }
        }
    }
}

TEST_F(TmexTiler, PartialCoverageNeedsClearAndAllocationIsBounded)
{
    rotated4x();
    tiler.color_cleared = false;
    sr[33] = 3;
    ASSERT_TRUE(draw(idvs));
    EXPECT_FALSE(render()); // cannot synthesize the uncovered samples
    tiler.samples.count = 3;
    EXPECT_FALSE(render());
    tiler.samples.count = 16;
    auto pixel = [](unsigned, unsigned, const tmex::GraphicsState::Target&) { return false; };
    EXPECT_FALSE(tiler.rasterize(*this, 4096, 4096, pixel));
}

TEST_F(TmexTiler, IdvsSecondaryOutputAndRgb565Tile)
{
    // Gallium RUN_IDVS2 sets the secondary flag for a combined shader.
    // The RGB565 AU descriptor still supplies linear color to writeback.
    sr[56] |= 1u << 15;
    sr[57] = 0x1218b;
    mem[0x28c / 4] = (226u << 12) | 16u;
    const uint64_t code[] = {
        0x03080a0200001d02ULL, // LEA_BUF_IMM varying address in r10:r11
        0x006d0800000004c0ULL, // IADD_IMM.i32 r8, 0, #4
        0xc16b08005088c0e8ULL, // shader_output & r8
        0x01e6080602c0c088ULL, // compare with zero
        0x2ab8003000000188ULL, // skip STORE if no varying requested
        0x0320049c0000000aULL, // STORE.i128 @r4..r7, [r10:r11]
        0x3ea1000001e000c0ULL, // NOP.end
    };
    std::memcpy(mem + 0x420 / 4, code, sizeof(code));
    ASSERT_TRUE(draw(idvs | (1u << 18)));
    ASSERT_TRUE(render());
    EXPECT_EQ(rgba[0], 0xff002020u);
}

TEST_F(TmexTiler, RejectsFaultsWithoutSubmittingIncompleteDraw)
{
    sr[50] = 11;
    EXPECT_FALSE(draw(idvs));
    sr[50] = 12;
    EXPECT_FALSE(draw(idvs | (1u << 19))); // primitive restart
    sr[51] = 12; // last store would overrun the output buffer
    EXPECT_FALSE(draw(idvs));
    sr[51] = 16;
    mem[0x608 / 4] |= 0xffff0000;
    EXPECT_FALSE(draw(idvs));
    ASSERT_TRUE(render());
    EXPECT_EQ(vs_fetches, 12u);
    EXPECT_EQ(fs_fetches, 0u);
}

TEST_F(TmexTiler, RejectsUnwrittenPacketAndWritebackFailure)
{
    mem[0x414 / 4] |= 0x3c000000; // end VS immediately after writing position
    ASSERT_TRUE(draw(idvs));
    EXPECT_FALSE(render());
    tiler = {};
    mem[0x414 / 4] &= ~0x3c000000u;
    ASSERT_TRUE(draw(idvs));
    fail_pixel = true;
    EXPECT_FALSE(render());
    EXPECT_NE(fs_fetches, 0u);
}

TEST_F(TmexTiler, ParkAfterPositionStoreKeepsTheVertex)
{
    bool park = false;
    unsigned reads = 0;
    auto dma = [&](uint64_t va, void* p, size_t n, bool store, bool exec) {
        if (va == 0x600) ++reads;
        if (exec && va == 0x418 && vs_fetches == 3) park = true;
        return (*this)(va, p, n, store, exec);
    };
    ASSERT_FALSE(tiler.draw(dma, sr, idvs, &park));
    ASSERT_TRUE(tiler.paused());
    EXPECT_EQ(reads, 1u);
    park = false;
    ASSERT_TRUE(tiler.draw(dma, sr, idvs, &park));
    EXPECT_FALSE(tiler.paused());
    EXPECT_EQ(reads, 1u);
    ASSERT_TRUE(render());
    for (unsigned i = 0; i < 16; ++i) EXPECT_EQ(count[i], 1u);
}

TEST_F(TmexTiler, ResumeInsideEachMultisampleFragment)
{
    rotated4x();
    sr[33] = 3;
    solid(.25f, 1, 0);
    ASSERT_TRUE(draw(idvs));
    sr[33] = 6;
    solid(.75f, 0, 1);
    ASSERT_TRUE(draw(idvs));
    const uint64_t fs[] = {
        0x37100244ba000000ULL, // LD_VAR_BUF_IMM
        0x006d070000012cc0ULL, // 300 iterations across one scheduler slice
        0x006c07ffffffff07ULL, 0x2ab80007fffffe07ULL,
        0x3f1b0284320000f0ULL, // BLEND.end
    };
    std::memcpy(mem + 0x500 / 4, fs, sizeof(fs));
    uint32_t r[56] {};
    r[29] = r[30] = 0x30003;
    r[33] = 0x12;
    r[38] = 0xa00;
    r[44] = 0xb00;
    std::memcpy(mem + 0xb00 / 4, tiler.samples.positions, 16);
    uint32_t* rt = mem + 0xa00 / 4;
    rt[0] = 1u << 26;
    rt[1] = 0x86889299;
    rt[8] = 0xc00;
    rt[10] = 64;
    unsigned stores = 0;
    auto dma = [&](uint64_t va, void* data, size_t n, bool store, bool exec) {
        if (!store) return (*this)(va, data, n, false, exec);
        if (va < 0xc00 || va >= sizeof(mem) || n > sizeof(mem) - va) return false;
        ++stores;
        std::memcpy(reinterpret_cast<uint8_t*>(mem) + va, data, n);
        return true;
    };
    tmex::Framebuffer::Frame frame;
    bool park = false;
    unsigned yields = 0;
    while (!tmex::Framebuffer::render(dma, r, 0x0e000000381c0000ULL, tiler, &frame, &park)) {
        ASSERT_TRUE(tiler.paused());
        ASSERT_LE(++yields, 64u);
        ASSERT_EQ(stores, 0u);
    }
    ASSERT_EQ(yields, 64u);
    ASSERT_FALSE(tiler.paused());
    EXPECT_GT(stores, 0u);
    ASSERT_EQ(tiler.depth.size(), 64u);
    for (unsigned y = 0; y < 4; ++y) {
        for (unsigned x = 0; x < 4; ++x) {
            EXPECT_EQ(mem[0xc00 / 4 + y * 16 + x],
                      x > y ? 0xff0000ffu : x < y ? 0xffff0000u : 0xff800080u);
            for (unsigned s = 0; s < 4; ++s)
                EXPECT_EQ(tiler.depth[16 * y + 4 * x + s],
                          x > y || (x == y && s < 2) ? .25f : .75f);
        }
    }
}

} // namespace
