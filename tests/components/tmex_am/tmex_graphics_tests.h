// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <gtest/gtest.h>
#include <tmex_graphics.h>
#include <tmex_shader.h>

namespace {

// Words from Mesa Valhall asm.parse_asm(..., 15) and assembler-cases-v15.txt.
// Keep descriptor fetches on the same GPU VA path as the shader interpreter.
class TmexGraphics : public ::testing::Test
{
protected:
    using State = tmex::GraphicsState;
    static constexpr uint32_t rgba8 = 187u << 12;
    uint64_t srt = 64 | 4;
    uint32_t mem[1024] {}, r[64] {};
    State state {};
    State::Varying varying[2] {};
    State::Location location[2] {};
    uint64_t pc = 0x100;
    unsigned reads = 0;

    void SetUp() override
    {
        for (unsigned i = 0; i < 4; ++i) {
            mem[16 + 4 * i] = (1 + i) * 0x100;
            mem[17 + 4 * i] = 1u << 24;
            mem[18 + 4 * i] = 64;
        }
        state.varyings = varying;
        state.varying_count = 2;
        state.locations = location;
        state.location_count = 2;
        location[0].weight[0] = 0.25f;
        location[0].weight[1] = 0.25f;
        location[0].weight[2] = 0.5f;
        location[1].mode = 2;
        location[1].weight[1] = 1;
        for (unsigned i = 0; i < 2; ++i) {
            auto& v = varying[i];
            v.buffer = i;
            v.key = i ? 4 : 0x1000002;
            v.components = v.format = 2;
            v.vertex[1][0] = tmex::fp::bits(2.f);
            v.vertex[2][1] = tmex::fp::bits(1.f);
        }
    }

    bool run(uint64_t word, bool fragment = true)
    {
        auto source = [&](unsigned index, uint32_t& value) {
            const unsigned src = (word >> (8 * index)) & 255;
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
            const unsigned reg = (word >> (8 * index)) & 127;
            if ((reg & 1) || reg + 1 >= 64 || ((word >> (48 + index)) & 1)) return false;
            value = r[reg] | (uint64_t(r[reg + 1]) << 32);
            return true;
        };
        auto dma = [&](uint64_t addr, void* data, size_t n, bool store, bool exec) {
            if (store || exec || addr > sizeof(mem) || n > sizeof(mem) - addr) return false;
            ++reads;
            std::memcpy(data, reinterpret_cast<uint8_t*>(mem) + addr, n);
            return true;
        };
        return tmex::execute_graphics(tmex::v15::decode(word), word, r, (word >> 40) & 255,
                                      64, source, pair, dma, sizeof(mem), srt,
                                      fragment ? &state : nullptr, tmex::fp::Ftz::Preserve, &pc);
    }
};

TEST_F(TmexGraphics, StructuredBufferAddressWithoutFragmentState)
{
    auto* buf = mem + 0x120 / 4;
    buf[0] = 0x39;
    buf[1] = 48;
    buf[2] = 0x800;
    buf[4] = 12;
    r[1] = 3;
    r[2] = 1;
    for (auto word : {0x0308080200001001ULL, 0x0398080200000201ULL}) {
        r[9] = UINT32_MAX;
        ASSERT_TRUE(run(word, false)); // LEA_BUF_IMM / LEA_BUF
        EXPECT_EQ(r[8], 0x824u);
        EXPECT_EQ(r[9], 0u);
    }
    EXPECT_EQ(reads, 4u);
    r[1] = 4;
    EXPECT_FALSE(run(0x0308080200001001ULL, false));
    EXPECT_EQ(r[8], 0x824u);
    r[1] = 0;
    buf[5] = 1;
    EXPECT_FALSE(run(0x0398080200000201ULL, false)); // extent above VA limit
    buf[5] = 0;
    buf[4] = 0;
    EXPECT_FALSE(run(0x0398080200000201ULL, false));
    // Mesa encodes table 61 as immediate table 0xd.
    srt = 64 | 62;
    mem[16 + 4 * 61] = 0x120;
    mem[17 + 4 * 61] = 1u << 24;
    mem[18 + 4 * 61] = 32;
    buf[4] = 12;
    r[59] = 1;
    ASSERT_TRUE(run(0x0708040240000dbbULL, false));
    EXPECT_EQ(r[4], 0x80cu);
}

TEST_F(TmexGraphics, AttributeFetchAndConversionWithoutFragmentState)
{
    auto* buf = mem + 0x100 / 4;
    auto* attr = mem + 0x220 / 4;
    buf[0] = 0x19;
    buf[1] = 64;
    buf[2] = 0x800;
    attr[0] = 0x115 | (rgba8 << 10);
    attr[2] = 4;
    attr[4] = 8;
    r[1] = 3;
    r[2] = 4;
    r[3] = 0x1000001;
    mem[0x81c / 4] = 0xff00ff00;
    for (auto word : {0x0384082300110201ULL, 0x03c8082300030201ULL}) {
        ASSERT_TRUE(run(word, false)); // LEA_ATTR_IMM / LEA_ATTR
        EXPECT_EQ(r[8], 0x81cu);
        EXPECT_EQ(r[9], 0u);
        EXPECT_EQ(r[10], rgba8);
    }
    for (auto word : {0x0384080432110201ULL, 0x03c8080432030201ULL}) {
        ASSERT_TRUE(run(word, false)); // LD_ATTR_IMM / LD_ATTR
        EXPECT_EQ(r[8], 0u);
        EXPECT_EQ(r[9], 0x3f800000u);
        EXPECT_EQ(r[10], 0u);
        EXPECT_EQ(r[11], 0x3f800000u);
    }
    attr[0] = 0x25 | (rgba8 << 10);
    attr[1] = 0x01000040; // per-instance, divisor 2
    ASSERT_TRUE(run(0x0384082300110201ULL, false));
    EXPECT_EQ(r[8], 0x814u);
    attr[2] = uint32_t(-17);
    EXPECT_FALSE(run(0x0384082300110201ULL, false));
    EXPECT_EQ(r[8], 0x814u);
    attr[2] = 4;
    buf[1] = 23; // incomplete final RGBA8
    EXPECT_FALSE(run(0x03c8080432030201ULL, false));
    EXPECT_EQ(r[8], 0x814u);
}

TEST_F(TmexGraphics, SmoothFlatAndRetainedLocations)
{
    state.provoking_vertex = 1;
    r[2] = varying[0].key;
    for (auto word : {0x0310080212002101ULL, 0x0380080212000201ULL}) {
        ASSERT_TRUE(run(word)); // LD_VAR_IMM / LD_VAR
        EXPECT_EQ(r[8], 0x3f000000u);
        EXPECT_EQ(r[9], 0x3f000000u);
    }
    for (auto word : {0x03390802120021c0ULL, 0x0314080212000002ULL}) {
        ASSERT_TRUE(run(word)); // LD_VAR_FLAT_IMM / LD_VAR_FLAT
        EXPECT_EQ(r[8], 0x40000000u);
        EXPECT_EQ(r[9], 0u);
    }
    r[2] = varying[1].key;
    for (auto word : {0x031008021a000401ULL, 0x038008021a000201ULL}) {
        ASSERT_TRUE(run(word)); // LD_VAR_BUF_IMM.f32 / LD_VAR_BUF.f32
        EXPECT_EQ(r[8], 0x3f000000u);
        EXPECT_EQ(r[9], 0x3f000000u);
    }
    for (auto word : {0x033908021a0004c0ULL, 0x031408021a000002ULL}) {
        ASSERT_TRUE(run(word)); // LD_VAR_BUF_FLAT_IMM / LD_VAR_BUF_FLAT
        EXPECT_EQ(r[8], 0x40000000u);
        EXPECT_EQ(r[9], 0u);
    }
#if defined(__FLT16_MANT_DIG__)
    for (auto word : {0x031008011e000401ULL, 0x038008011e000201ULL}) {
        ASSERT_TRUE(run(word)); // LD_VAR_BUF_IMM.f16 / LD_VAR_BUF.f16
        EXPECT_EQ(r[8], 0x38003800u);
    }
#endif
    ASSERT_TRUE(run(0x031008421a000401ULL)); // sample.store
    ASSERT_EQ(state.saved, &location[1]);
    ASSERT_TRUE(run(0x0310080a12002101ULL)); // software varying, retrieve
    EXPECT_EQ(r[8], 0x40000000u);
    location[1].special_mask = 1;
    location[1].special[0][0] = 0x3f400000;
    location[1].special[0][1] = 0x3f800000;
    ASSERT_TRUE(run(0x0718025a1200003dULL)); // LD_VAR_SPECIAL.point.sample.clobber
    EXPECT_EQ(r[2], 0x3f400000u);
    EXPECT_EQ(r[3], 0x3f800000u);
    EXPECT_EQ(state.saved, nullptr);
    EXPECT_FALSE(run(0x0310080a12002101ULL)); // no saved position
    EXPECT_FALSE(run(0x031008021a000801ULL)); // missing byte offset
    EXPECT_FALSE(run(0x0310080212002101ULL, false));
}

TEST_F(TmexGraphics, FragmentSrtVertexPacketAndWrittenMask)
{
    // Mesa's AFBC readback blit uses LD_VAR_IMM rather than LD_VAR_BUF.
    // Retain the captured v15 attribute and relocate the SRT.
    uint32_t* attr = mem + 0x200 / 4;
    attr[0] = 0x2fc00065;
    attr[1] = 61;
    attr[2] = 1024;
    attr[3] = 1;
    attr[4] = 0x00200010;
    const float data[3][4] = {{0, 0, 0, 1}, {4, 0, 0, 1}, {0, 8, 0, 1}};
    uint8_t valid[3][16];
    std::memset(valid, 1, sizeof(valid));
    state.packet_size = 16;
    for (unsigned i = 0; i < 3; ++i)
        state.packets[i] = {reinterpret_cast<const uint8_t*>(data[i]), valid[i]};
    constexpr uint64_t load = 0x0710020432000100ULL;
    ASSERT_TRUE(run(load));
    EXPECT_EQ(r[2], tmex::fp::bits(1.f));
    EXPECT_EQ(r[3], tmex::fp::bits(4.f));
    EXPECT_EQ(r[4], 0u);
    EXPECT_EQ(r[5], tmex::fp::bits(1.f));
    r[2] = 0xdeadbeef;
    valid[2][15] = 0;
    EXPECT_FALSE(run(load));
    valid[2][15] = 1;
    for (unsigned i = 0; i < 8; ++i) {
        attr[i] ^= 1;
        EXPECT_FALSE(run(load)) << i;
        attr[i] ^= 1;
    }
    attr[2] = 1028;
    EXPECT_FALSE(run(load)); // four channels won't fit
    attr[4] ^= 1u << 16;
    EXPECT_FALSE(run(0x0310080212000101ULL));
    attr[4] ^= 1u << 16;
    EXPECT_EQ(r[2], 0xdeadbeefu);
    ASSERT_TRUE(run(0x0310080212000101ULL)); // vec2 at offset 4
    EXPECT_EQ(r[8], tmex::fp::bits(4.f));
    EXPECT_EQ(r[9], 0u);
}

TEST_F(TmexGraphics, TileConversionAndOpaqueBlend)
{
    auto& target = state.target[0];
    target.format = rgba8;
    target.blend = (uint64_t(rgba8) << 32) | 0x19;
    r[1] = 0xff000000;
    r[2] = 1;
    r[3] = rgba8;
    r[8] = r[11] = 0x3f800000;
    ASSERT_TRUE(run(0x03c0088432030201ULL)); // ST_TILE
    EXPECT_EQ(target.color[0], 255);
    EXPECT_EQ(target.color[1], 0);
    r[8] = r[11] = 0;
    ASSERT_TRUE(run(0x03c0080432030201ULL)); // LD_TILE
    EXPECT_EQ(r[8], 0x3f800000u);
    EXPECT_EQ(r[11], 0x3f800000u);
    r[0] = r[2] = 0;
    r[1] = r[3] = 0x3f800000;
    ASSERT_TRUE(run(0x3f1b0084323c00f0ULL)); // BLEND.end, uncovered
    EXPECT_EQ(target.color[0], 255);
    r[60] = 1;
    ASSERT_TRUE(run(0x3f1b0084323c00f0ULL));
    EXPECT_EQ(target.color[0], 0);
    EXPECT_EQ(target.color[1], 255);
    pc = sizeof(mem) - 16;
    EXPECT_FALSE(run(0x031b0084323c02f0ULL)); // skip two instructions past the VA limit
    EXPECT_EQ(pc, sizeof(mem) - 16);
    pc = 7;
    EXPECT_FALSE(run(0x031b0084323c02f0ULL));
    pc = 0x100;
    ASSERT_TRUE(run(0x031b0084323c02f0ULL));
    EXPECT_EQ(pc, 0x110u);
    target.blend = 0;
    EXPECT_FALSE(run(0x3f1b0084323c00f0ULL)); // shader-mode descriptor
}

TEST_F(TmexGraphics, FragmentCoverageDepthStencilAndDiscard)
{
    state.alpha_to_coverage = true;
    state.alpha_threshold = 0.25f;
    r[60] = 1;
    r[3] = 0x3e000000;
    ASSERT_TRUE(run(0x37d43c0100ea033cULL)); // ATEST
    EXPECT_EQ(r[60], 0u);
    EXPECT_FALSE(state.discarded);
    r[60] = 1;
    ASSERT_TRUE(run(0x37d63c0100ead03cULL));
    EXPECT_EQ(r[60], 1u);
    state.depth_write = state.stencil_replace = true;
    state.depth_func = 1; // less
    r[1] = 0x3f000000;
    r[2] = 37;
    r[3] = 1;
    ASSERT_TRUE(run(0x03d0080903030201ULL)); // ZS_EMIT.z.stencil
    EXPECT_EQ(state.depth, 0.5f);
    EXPECT_EQ(state.stencil, 37);
    EXPECT_TRUE(state.stencil_written);
    state.stencil_written = false;
    EXPECT_EQ(r[8], 1u);
    r[1] = 0x3f400000;
    r[2] = 38;
    ASSERT_TRUE(run(0x03d0080903030201ULL));
    EXPECT_EQ(r[8], 0u);
    EXPECT_EQ(state.depth, 0.5f);
    EXPECT_EQ(state.stencil, 37);
    EXPECT_FALSE(state.stencil_written);
    r[2] = 0;
    ASSERT_TRUE(run(0x02b0000800000201ULL)); // DISCARD.f32.lt
    EXPECT_FALSE(state.discarded);
    r[2] = 0x3f800000;
    ASSERT_TRUE(run(0x02b0000800000201ULL));
    EXPECT_TRUE(state.discarded);
    EXPECT_FALSE(run(0x03d0080903030201ULL));
}

TEST_F(TmexGraphics, BlendFunctionAlphaAndWriteMask)
{
    auto& target = state.target[0];
    target.format = rgba8;
    target.blend = (uint64_t(rgba8) << 32) | 0x1a;
    // RGB = dst + (src - dst) * src.a, A = src.a.
    target.equation = 0xf0000000 | (0x122 << 12) | 0x503;
    target.color[2] = 255;
    r[0] = 0x3f800000;
    r[3] = 0x3e800000;
    r[60] = 1;
    ASSERT_TRUE(run(0x3f1b0084323c00f0ULL));
    EXPECT_EQ(target.color[0], 64);
    EXPECT_EQ(target.color[1], 0);
    EXPECT_EQ(target.color[2], 191);
    EXPECT_EQ(target.color[3], 64);
    target.equation = 0x20000703; // green only, constant factor
    target.constant = 128u << 8;
    r[1] = 0x3f800000;
    ASSERT_TRUE(run(0x3f1b0084323c00f0ULL));
    EXPECT_EQ(target.color[0], 64);
    EXPECT_EQ(target.color[1], 128);
    EXPECT_EQ(target.color[2], 191);
    EXPECT_EQ(target.color[3], 64);
    target.equation = 0xf0000503; // reserved alpha equation
    EXPECT_FALSE(run(0x3f1b0084323c00f0ULL));
    EXPECT_EQ(target.color[1], 128); // failed alpha left RGB unchanged
}

TEST_F(TmexGraphics, SamplePositionArrayFauProvidesBothAddressWords)
{
    const uint64_t shader[] = {
        0x00610200002000ecULL, // MOV.i32 r2, sample.w0
        0x00610300002000edULL, // MOV.i32 r3, sample.w1
        0x3f20041900000002ULL, // LOAD.i32.end r4, [r2:r3]
    };
    unsigned positions = 0;
    auto access = [&](uint64_t va, void* dst, size_t n, bool store, bool exec) {
        if (store) return false;
        if (exec) {
            if (n != 8 || va > sizeof(shader) - 8) return false;
            std::memcpy(dst, shader + va / 8, n);
        } else {
            if (va != 0x7ffffffff200ULL || n != 4) return false;
            const uint32_t position = 0x00200060;
            std::memcpy(dst, &position, n);
            ++positions;
        }
        return true;
    };
    tmex::ShaderCache cache;
    cache.graphics = &state;
    auto invoke = [&]() {
        return tmex::run_shader(access, 1ULL << 48, 0, 0, 0, 0, 0, 0, 0, 16,
                                1, 1, 1, tmex::fp::Ftz::Preserve, cache);
    };
    EXPECT_FALSE(invoke());
    state.sample_positions = 0x7ffffffff200ULL;
    ASSERT_TRUE(invoke());
    EXPECT_EQ(positions, 1u);
}

TEST_F(TmexGraphics, MultisampleCoverageAndSampleIdBits)
{
    state.sample_mask = 15;
    state.sample_bit = 8;
    state.preload[0] = r[60] = 0x0203000c;
    ASSERT_TRUE(run(0x37d63c0100ead03cULL)); // ATEST
    EXPECT_EQ(r[60], 12u);
    state.target[0].format = rgba8;
    state.target[0].blend = (uint64_t(rgba8) << 32) | 0x19;
    r[0] = r[3] = 0x3f800000;
    ASSERT_TRUE(run(0x3f1b0084323c00f0ULL));
    EXPECT_TRUE(state.color_written);
    state.color_written = false;
    state.sample_bit = 1;
    ASSERT_TRUE(run(0x3f1b0084323c00f0ULL));
    EXPECT_TRUE(state.color_masked);
    EXPECT_FALSE(state.color_written);
    r[60] = 0x10;
    EXPECT_FALSE(run(0x3f1b0084323c00f0ULL)); // outside 4x sample mask
}

TEST_F(TmexGraphics, ZsEmitWritesOnlyTheCoveredDepthSample)
{
    constexpr uint64_t emit = 0x3fd200090280c081ULL; // ZS_EMIT.z r1, coverage r0
    state.sample_mask = 15;
    state.sample_bit = 4;
    state.preload[0] = 0x0102000c;
    state.depth_write = true;
    state.depth_func = 1;
    state.depth = .75f;
    r[1] = tmex::fp::bits(.25f);
    r[0] = 8;
    ASSERT_TRUE(run(emit));
    EXPECT_FALSE(state.depth_written);
    EXPECT_EQ(state.depth, .75f);
    r[0] = state.preload[0];
    ASSERT_TRUE(run(emit));
    EXPECT_TRUE(state.depth_written);
    EXPECT_EQ(state.depth, .25f);
    EXPECT_EQ(r[0], 12u);
    state.depth_written = false;
    ASSERT_TRUE(run(emit)); // equal fails Less without changing the other sample
    EXPECT_FALSE(state.depth_written);
    EXPECT_EQ(r[0], 8u);
    r[0] = 16;
    EXPECT_FALSE(run(emit));
    r[0] = 0x01010004;
    EXPECT_FALSE(run(emit));
}

TEST_F(TmexGraphics, FusedVaryingTexture)
{
    // Two 2x2 RGBA8 planes, normalized coordinates and nearest filtering.
    mem[0x400 / 4] = 0x1a099901;
    for (unsigned i = 0; i < 2; ++i) {
        auto* tex = mem + 0x300 / 4 + 8 * i;
        auto* plane = mem + 0x500 / 4 + 8 * i;
        tex[0] = 0x2ec00022;
        tex[1] = 0x10001;
        tex[2] = 0x688;
        tex[4] = 0x500 + i * 32;
        plane[0] = 0x0200021a;
        plane[1] = 16;
        plane[2] = 0x800 + 16 * i;
        plane[4] = 8;
        plane[7] = 0x10001;
    }
    mem[0x800 / 4 + 1] = 0xff;
    mem[0x800 / 4 + 3] = 0xff0000ff;
    mem[0x800 / 4 + 7] = 0xff00ff00;
    location[0].gradients = true;
    location[0].dx[1] = 0.5f;
    location[0].dy[2] = 1;
    r[0] = 0x10001800;
    for (unsigned i = 0; i < 2; ++i) {
        const uint64_t buffer = uint64_t(i) << 49;
        r[2] = varying[i].key;
        r[1] = 0;
        ASSERT_TRUE(run(0x27d008d811020000ULL | buffer)); // VAR_TEX[_BUF]_SINGLE
        EXPECT_EQ(r[8], 0x3f800000u);
        EXPECT_EQ(r[9], 0u);
        EXPECT_EQ(r[10], 0u);
        EXPECT_EQ(r[11], 0x3f800000u);
        ASSERT_TRUE(run(0x27f008d811020000ULL | buffer)); // GATHER red
        EXPECT_EQ(r[8], 0u);
        EXPECT_EQ(r[9], 0x3f800000u);
        EXPECT_EQ(r[10], 0x3f800000u);
        EXPECT_EQ(r[11], 0u);
        ASSERT_TRUE(run(0x27e008c011026000ULL | buffer)); // GRADIENT, signed 8:8 LOD
        EXPECT_EQ(r[8], 0x100u);
        r[1] = 0x10011800;
        ASSERT_TRUE(run(0x27c808f811020000ULL | buffer)); // DUAL RGBA32 x2
        EXPECT_EQ(r[8], 0x3f800000u);
        EXPECT_EQ(r[9], 0u);
        EXPECT_EQ(r[12], 0u);
        EXPECT_EQ(r[13], 0x3f800000u);
    }
    r[8] = 0xdeadbeef;
    state.saved = nullptr;
    r[1] = 0x10021800; // missing second texture
    EXPECT_FALSE(run(0x27ca08f811020000ULL));
    EXPECT_EQ(r[8], 0xdeadbeefu);
    EXPECT_EQ(state.saved, nullptr);
    EXPECT_FALSE(run(0x27d208d811020000ULL, false)); // compute has no varyings
}

TEST_F(TmexGraphics, FragmentProgramBlendSkipAndEarlyDiscard)
{
    // The two instructions between render targets stand in for a blend
    // shader prologue. They must never be fetched in the opaque path.
    uint64_t code[] = {
        0x37100244ba000000ULL, // LD_VAR_BUF_IMM.f32.v4.sample.store.discard
        0x02b0000000000203ULL, // DISCARD.f32.eq r3, r2
        0x37d4000100ea0500ULL, // ATEST.discard r0, r5
        0x031b0284320002f0ULL, // BLEND rt0, target 2
        UINT64_MAX, UINT64_MAX,
        0x3f1b0284320000f2ULL, // BLEND.end rt1
    };
    auto fetch = [&](uint64_t addr, void* dst, size_t n, bool store, bool exec) {
        if (!exec || store || n != 8 || addr > sizeof(code) - n || (addr & 7)) return false;
        ++reads;
        std::memcpy(dst, code + addr / 8, n);
        return true;
    };
    auto invoke = [&](bool fragment) {
        tmex::ShaderCache cache;
        cache.graphics = fragment ? &state : nullptr;
        reads = 0;
        return tmex::run_shader(fetch, sizeof(code), 0, 0, 0, 0, 0, 0, 1, 64, 1, 1, 1, tmex::fp::Ftz::Preserve, cache);
    };
    state.preload[0] = 1; // v15 fragment coverage, sample zero
    varying[1].key = 0;
    varying[1].components = 4;
    varying[1].vertex[1][0] = varying[1].vertex[1][3] = 0x3f800000;
    state.alpha_to_coverage = true;
    state.alpha_threshold = 0.5f;
    for (unsigned i = 0; i < 2; ++i) {
        state.target[i].format = rgba8;
        state.target[i].blend = (uint64_t(rgba8) << 32) | (i << 16) | 0x19;
    }
    EXPECT_FALSE(invoke(false)); // invalid fragment flow in a compute dispatch
    ASSERT_TRUE(invoke(true));
    EXPECT_EQ(reads, 5u);
    EXPECT_FALSE(state.discarded);
    EXPECT_EQ(state.target[0].color[0], 255);
    EXPECT_EQ(state.target[1].color[0], 255);
    EXPECT_EQ(state.target[1].color[1], 0);
    varying[1].vertex[1][1] = 0x3f800000; // now red == green
    ASSERT_TRUE(invoke(true));
    EXPECT_EQ(reads, 2u);
    EXPECT_TRUE(state.discarded);
    EXPECT_EQ(state.target[1].color[1], 0);
}

} // namespace
