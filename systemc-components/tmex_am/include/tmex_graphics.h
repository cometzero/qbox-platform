// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "tmex_float.h"
#include "tmex_image.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace tmex {

// Mesa pan_samples.c uploads packed, unsigned 8:8 positions in pixel space.
// Position 32 in the GPU table is the pixel centre, independent of the grid.
struct SamplePattern {
    struct Position { uint16_t x, y; };
    static_assert(sizeof(Position) == 4);
    static constexpr Position center {128, 128};
    Position positions[16] {center};
    uint64_t pointer = 0;
    unsigned count = 1;
    bool layered = false;
    uint32_t color_format = 187u << 12;
    bool stencil = false;
    uint8_t stencil_clear = 0;
    unsigned depth_unorm_max = 0; // Zero for floating-point depth.

    // Match the depth buffer's UNORM quantization before comparisons.
    float depth_value(float z) const
    {
        if (!depth_unorm_max) return z;
        // A float cannot represent 0xffffff + 0.5 without rounding up.
        return float(std::floor(double(z) * depth_unorm_max + .5) / depth_unorm_max);
    }
};

// Per-invocation state at the fragment shader boundary. The caller supplies
// the rasterizer's resolved vertex packets and location-specific weights.
// No triangle setup, coverage generation, or render pass is implied.
struct GraphicsState {
    // bi_preload_reg(v15): cumulative coverage and sample/centroid IDs in
    // r0, rasterizer coverage, XY, primitive flags, frame args and prim ID.
    uint32_t preload[8] {};
    uint64_t sample_positions = 0;
    unsigned sample_mask = 1, sample_bit = 1;

    // The low 16 bits are the cumulative coverage mask. Mesa may pass
    // r0, including its sample and centroid bytes, directly to ATEST/BLEND.
    bool valid_coverage(uint32_t value) const
    {
        return !((value & 0xffff) & ~sample_mask) &&
               (!(value >> 16) || (value >> 16) == (preload[0] >> 16));
    }
    // IDVS uses the special output mask and table 61 for position and
    // generic varyings. The vertex invocation maps these private addresses,
    // outside the 48-bit GPU VA, to its own two output buffers.
    static constexpr uint64_t position_va = 1ULL << 48;
    static constexpr uint64_t varying_va = position_va + 64;
    unsigned shader_output = 0;
    struct Packet {
        const uint8_t* bytes = nullptr;
        const uint8_t* written = nullptr;
    } packets[3] {};
    unsigned packet_size = 0;
    struct Varying {
        // Hardware buffer byte offset, or software pan_res_handle(table, index).
        uint32_t key = 0;
        bool buffer = false;
        unsigned components = 0, format = 0; // register_format, one component per word
        uint32_t vertex[3][4] {};            // f16 uses the low 16 bits
    };
    struct Location {
        unsigned mode = 0; // 0 center, 1 centroid, 2 sample, 3 explicit
        uint32_t selector = 0; // actual source operand for non-center locations
        float weight[3] {};    // including perspective correction when applicable
        unsigned special_mask = 0;
        uint32_t special[4][2] {}; // point, bary, frag_w, frag_z
        bool gradients = false;
        float dx[3] {}, dy[3] {}; // differences of the weights in a fragment quad
    };
    const Varying* varyings = nullptr;
    size_t varying_count = 0;
    const Location* locations = nullptr;
    size_t location_count = 0;
    const Location* saved = nullptr;
    unsigned provoking_vertex = 0;

    // One covered pixel/sample. Color stays in internal-conversion memory
    // format across tile loads, stores and fixed-function blends.
    struct Target {
        uint32_t format = 0;
        unsigned sample = 0; // output layer for MSAA_LAYERED
        uint8_t color[16] {};
        uint64_t blend = 0; // genxml/v15.xml Internal Blend
        uint32_t equation = 0; // Blend Equation, used only in fixed-function mode
        uint16_t constant = 0; // pan_pack_blend_constant()
    } target[8] {};
    bool alpha_to_coverage = false;
    float alpha_threshold = 0; // caller-selected threshold for the current sample
    // Mesa moves this opaque FAU word to a GPR when the ATEST instruction
    // also needs a uniform. Carry the functional threshold through that
    // move without assuming a hardware-specific encoding of the datum.
    uint32_t atest_datum() const
    {
        return alpha_to_coverage ? fp::bits(alpha_threshold) : 0;
    }
    bool depth_write = false, depth_written = false;
    bool stencil_replace = false, stencil_written = false;
    unsigned depth_func = 7; // genxml Func, default Always
    float depth = 1.0f;
    uint8_t stencil = 0;
    bool discarded = false, color_written = false, color_masked = false;
};

namespace graphics {

inline uint32_t handle(unsigned table, unsigned index)
{
    // va_res_fold_table_idx() encodes tables 60..63 in immediate slots 12..15.
    return ((table < 12 ? table : table + 48) << 24) | index;
}

template <typename Memory>
inline bool descriptor(Memory& transfer, size_t size, uint64_t srt, uint32_t id, uint32_t* words)
{
    uint64_t ptr;
    return image::resource(transfer, size, srt, id >> 24, uint64_t(id & 0xffffff) * 32, 32, ptr) &&
           transfer(ptr, words, 32, false, false);
}

// Mesa pan_buffer_texture_emit() uses Structure buffers; vertex attributes
// refer to Simple buffers. Reject a truncated element before the texel DMA.
inline bool element(const uint32_t* buf, size_t size, uint64_t offset, unsigned bytes,
                    uint64_t& addr)
{
    const uint64_t base = buf[2] | (uint64_t(buf[3]) << 32);
    const uint64_t extent = buf[1] | (uint64_t(buf[5]) << 32);
    if (buf[6] || !bytes || base > size || extent > size - base ||
        offset > extent || bytes > extent - offset) return false;
    addr = base + offset;
    return true;
}

inline bool operand(uint32_t raw, unsigned mode, fp::Ftz ftz, float& x)
{
    return mode < 3 && fp::unpack(mode == 2 ? raw >> 16 : raw, mode != 0, ftz, x);
}

inline bool pack(const uint32_t* values, unsigned src_format, unsigned format,
                 unsigned width, unsigned count, fp::Ftz ftz, uint32_t* dest)
{
    if (!format) format = src_format == 3 ? 2 : src_format;
    const bool half = format == 3;
    if (count != (half ? (width + 1) / 2 : width)) return false;
    uint32_t tmp[4] {};
    for (unsigned i = 0; i < width; ++i) {
        uint32_t bits = values[i];
        if (src_format != format) {
            if ((src_format != 2 && src_format != 3) || (format != 2 && format != 3)) return false;
#if !defined(__FLT16_MANT_DIG__)
            return false;
#endif
            float f;
            if (!fp::unpack(bits, src_format == 3, ftz, f)) return false;
            bits = fp::pack(f, half, ftz);
        }
        if (half) tmp[i / 2] |= (bits & 0xffff) << ((i & 1) * 16);
        else tmp[i] = bits;
    }
    std::memcpy(dest, tmp, count * 4);
    return true;
}

// PanVK prepare_vs_driver_set(), Attribute and Buffer in genxml/v15.xml.
// Vertex IDs supplied by the shader already include the draw's base vertex.
template <typename Memory>
inline bool attribute(Memory& transfer, size_t size, uint64_t srt, uint32_t id,
                      uint32_t vertex, uint32_t instance, bool lea, unsigned format,
                      unsigned width, unsigned count, fp::Ftz ftz, uint32_t* dest)
{
    uint32_t attr[8], buf[8];
    if (!descriptor(transfer, size, srt, id, attr)) return false;
    const unsigned type = (attr[0] >> 4) & 15;
    const unsigned shift = attr[1] >> 24;
    const bool per_instance = attr[1] & 64;
    if ((attr[0] & 0x20f) != 5 || (attr[1] & 0xffff80) || attr[3] > 0xffffff ||
        attr[5] || attr[6] || attr[7] ||
        !((type == 1 && !shift) || (type == 2 && per_instance && shift < 32))) return false;
    if (!descriptor(transfer, size, srt, ((attr[1] & 63) << 24) | attr[3], buf) ||
        buf[0] != 0x19 || buf[4] || buf[7]) return false;
    const uint64_t index = per_instance ? instance >> shift : vertex;
    uint64_t offset = index * attr[4];
    const int64_t delta = int64_t(attr[2] ^ 0x80000000u) - 0x80000000LL;
    if (delta < 0 && offset < uint64_t(-delta)) return false;
    offset += delta;

    const uint32_t memory_format = attr[0] >> 10;
    const unsigned id_format = memory_format >> 12;
    // RGB float vertex attributes use RGB1 ordering and a three-channel stride.
    const bool rgb = (memory_format & 0xfff) == 16 && (id_format == 183 || id_format == 215);
    image::Pixel pixel {};
    if (rgb) {
        pixel.channels = 3;
        pixel.bytes = id_format == 183 ? 12 : 6;
        pixel.regfmt = image::Pixel::Float;
#if !defined(__FLT16_MANT_DIG__)
        if (id_format == 215) return false;
#endif
    } else if (!pixel.decode(memory_format)) return false;
    const unsigned bytes = pixel.bytes;
    uint64_t addr;
    if (!element(buf, size, offset, bytes, addr)) return false;
    if (lea) {
        dest[0] = uint32_t(addr);
        dest[1] = addr >> 32;
        dest[2] = memory_format;
        return true;
    }
    uint32_t data[4] { 0, 0, 0, pixel.regfmt == image::Pixel::Float ? 0x3f800000u : 1u };
    if (!pixel.access(transfer, size, addr, data, false)) return false;
    return pack(data, pixel.regfmt, format, width, count, ftz, dest);
}

inline const GraphicsState::Location* location(const GraphicsState& state, unsigned mode,
                                               unsigned update, uint32_t selector)
{
    if (update == 1) return state.saved;
    if (update == 2 || !state.locations) return nullptr;
    const uint32_t mask = mode == 0 ? 0 : mode == 1 ? 0xff000000u :
                          mode == 2 ? 0x00ff0000u : UINT32_MAX;
    for (size_t i = 0; i < state.location_count; ++i) {
        const auto& p = state.locations[i];
        if (p.mode == mode && !((p.selector ^ selector) & mask)) return &p;
    }
    return nullptr;
}

inline const GraphicsState::Varying* find(const GraphicsState& state, bool buffer,
                                          uint32_t key, unsigned width)
{
    if (!state.varyings) return nullptr;
    for (size_t i = 0; i < state.varying_count; ++i) {
        const auto& v = state.varyings[i];
        if (v.buffer == buffer && v.key == key && v.components >= width && v.components <= 4)
            return &v;
    }
    return nullptr;
}

inline bool interpolate(const GraphicsState::Varying& v, const float* weights, unsigned width,
                        fp::Ftz ftz, uint32_t* dest)
{
    if (v.format != 2 && v.format != 3) return false;
    for (unsigned c = 0; c < width; ++c) {
        float result = 0;
        for (unsigned i = 0; i < 3; ++i) {
            float f;
            if (!fp::unpack(v.vertex[i][c], v.format == 3, ftz, f)) return false;
            result += f * weights[i];
        }
        dest[c] = fp::bits(result);
    }
    return true;
}

// LD_VAR_BUF addresses a byte offset in the VS generic packet. LD_VAR
// names a v15 Attribute in the fragment SRT instead. Gallium's
// panfrost_val_emit_varying_descriptors and PanVK both use a 1024-byte
// bias for table 61, buffer 1, and include the vec4 position in the stride.
template <typename Memory>
inline bool vertex_packet(Memory& transfer, size_t size, uint64_t srt,
                          const GraphicsState& state, bool buffer, uint32_t key,
                          unsigned format, unsigned width, GraphicsState::Varying& packet)
{
    if (!state.packet_size) return false;
    uint32_t offset = key;
    if (!buffer) {
        uint32_t attr[8];
        if (!descriptor(transfer, size, srt, key, attr) || (attr[0] & 1023) != 0x65 ||
            attr[1] != 61 || attr[2] < 1024 || attr[3] != 1 ||
            (attr[4] & 65535) != state.packet_size || (attr[4] >> 16) != state.packet_size + 16 ||
            attr[5] || attr[6] || attr[7]) return false;
        offset = attr[2] - 1024;
        const unsigned id = attr[0] >> 22;
        const unsigned channels = 1 + ((id >> 3) & 3);
        if (width > channels || ((attr[0] >> 10) & 4095) != (channels == 4 ? 0u : 16u))
            return false;
        // pan_varying_format selects the memory precision from the VS.
        switch (id - 8 * (channels - 1)) {
        case 167: format = 2; break; // 32F
        case 199: format = 3; break; // 16F
        case 197: format = 4; break; // 32I
        case 133: format = 6; break; // 32UI
        default: return false;
        }
    }
    const unsigned bytes = format == 3 ? 2 : 4;
    if ((format != 2 && format != 3 && format != 4 && format != 6) ||
        (offset & (bytes - 1)) || offset > state.packet_size ||
        width * bytes > state.packet_size - offset) return false;
    packet.format = format;
    for (unsigned i = 0; i < 3; ++i) {
        const auto& src = state.packets[i];
        if (!src.bytes || !src.written ||
            std::memchr(src.written + offset, 0, width * bytes)) return false;
        for (unsigned c = 0; c < width; ++c)
            std::memcpy(&packet.vertex[i][c], src.bytes + offset + c * bytes, bytes);
    }
    return true;
}

template <typename Source, typename Memory>
inline bool varying(v15::Op op, uint64_t word, unsigned width, unsigned count,
                    Source& source, Memory& transfer, size_t size, uint64_t srt,
                    GraphicsState& state, fp::Ftz ftz, uint32_t* dest)
{
    using v15::Op;
    const bool special = op == Op::LD_VAR_SPECIAL;
    const bool flat = op == Op::LD_VAR_FLAT || op == Op::LD_VAR_FLAT_IMM ||
                      op == Op::LD_VAR_BUF_FLAT || op == Op::LD_VAR_BUF_FLAT_IMM;
    const bool imm = op == Op::LD_VAR_IMM || op == Op::LD_VAR_FLAT_IMM ||
                     op == Op::LD_VAR_BUF_IMM_f32 || op == Op::LD_VAR_BUF_IMM_f16 ||
                     op == Op::LD_VAR_BUF_FLAT_IMM;
    const bool buffer = word & (1ULL << 27);
    const unsigned format = (word >> 24) & 7;
    const unsigned update = (word >> 35) & 3;
    const unsigned mode = (word >> 37) & 3;
    uint32_t selector = 0;
    if (flat) {
        if (update || mode || (imm && (!(word & (1ULL << 48)) || (word & 255) != 0xc0))) return false;
    } else if (!source(0, selector)) return false;
    const auto* p = flat ? nullptr : location(state, mode, update, selector);
    if (!flat && !p) return false;
    if (special) {
        const unsigned name = (word >> 12) & 7;
        if ((word & 0xff8f00) || name >= 4 || !(p->special_mask & (1u << name)) ||
            width > (name >= 2 ? 1u : 2u) || !pack(p->special[name], 2, format, width, count, ftz, dest))
            return false;
    } else {
        uint32_t key;
        if (imm) {
            if (word & (buffer ? 0xf80000 : 0xf00000)) return false;
            key = buffer ? (word >> 8) & 2047 : handle((word >> 8) & 15, (word >> 12) & 255);
        } else if ((word & (flat ? 0xffff00 : 0xff0000)) || !source(flat ? 0 : 1, key)) return false;
        const auto* v = find(state, buffer, key, width);
        GraphicsState::Varying packet {};
        const unsigned input = flat ? format : format & 3;
        if (!v) {
            if (!vertex_packet(transfer, size, srt, state, buffer, key, input, width, packet))
                return false;
            v = &packet;
        }
        if (buffer && input != v->format) return false;
        if (flat) {
            if (state.provoking_vertex > 2 || (format && format != v->format) ||
                (v->format != 2 && v->format != 3 && v->format != 4 && v->format != 6)) return false;
            return pack(v->vertex[state.provoking_vertex], v->format, format, width, count, ftz, dest);
        }
        unsigned out = buffer ? 2 + (format >> 2) : format;
        uint32_t data[4];
        if (!interpolate(*v, p->weight, width, ftz, data) ||
            !pack(data, 2, out, width, count, ftz, dest)) return false;
    }
    if (update != 1) state.saved = update == 0 ? p : nullptr;
    return true;
}

// VAR_TEX fuses varying interpolation and an ordinary texture operation.
// Lower to the same image path, using temporary staging registers so a
// texture fault cannot overwrite the destination or the saved location.
template <typename Source, typename Pair, typename Memory>
inline bool texture(v15::Op op, uint64_t word, uint32_t* dest, unsigned capacity,
                    Source& source, Pair& pair, Memory& transfer, size_t size, uint64_t srt,
                    GraphicsState& state, fp::Ftz ftz)
{
    using v15::Op;
    const bool buffer = word & (1ULL << 49);
    const bool gather = op == Op::VAR_TEX_GATHER || op == Op::VAR_TEX_BUF_GATHER;
    const bool gradient = op == Op::VAR_TEX_GRADIENT || op == Op::VAR_TEX_BUF_GRADIENT;
    const bool dual = op == Op::VAR_TEX_DUAL || op == Op::VAR_TEX_BUF_DUAL;
    const unsigned outputs = 1 + ((word >> 35) & 7), dims = 1 + ((word >> 28) & 3);
    const bool wide = word & (1ULL << 24);
    const unsigned channels = outputs * (wide ? 1 : 2);
    const unsigned sample = (word >> 32) & 7;
    const unsigned lod = (word >> 13) & 7;
    if (outputs > capacity || (!dual && channels > 4) || dims > 3 ||
        (word & 0x0c001e00) || (dual && (word & 0x100)) ||
        (gather ? dims != 2 || (lod & 1) : gradient ? channels != 1 || lod != 3 : lod > 1) ||
        sample == 3 || sample == 5) return false;
    const unsigned mode = sample & 3;
    const unsigned update = sample == 7 ? 1 : sample >= 4 ? 3 : 0;
    const auto* p = location(state, mode, update, state.preload[0]);
    uint32_t key;
    if (!p || !source(2, key)) return false;
    const auto* v = find(state, buffer, key, dims);
    GraphicsState::Varying packet {};
    if (!v) {
        if (!vertex_packet(transfer, size, srt, state, buffer, key, 2, dims, packet)) return false;
        v = &packet;
    }
    if (v->format != 2) return false;
    uint32_t temp[8] {};
    if (gradient) {
        // Only the public signed 8:8 LOD component with caller-supplied
        // quad differences. No implicit derivatives from other invocations.
        uint32_t dx[3], dy[3];
        if (!p->gradients || !interpolate(*v, p->dx, dims, ftz, dx) ||
            !interpolate(*v, p->dy, dims, ftz, dy)) return false;
        for (unsigned i = 0; i < dims; ++i) {
            temp[2 * i] = dx[i];
            temp[2 * i + 1] = dy[i];
        }
    } else if (!interpolate(*v, p->weight, dims, ftz, temp)) return false;
    const Op tex = gather ? Op::TEX_GATHER : gradient ? Op::TEX_GRADIENT :
                   dual ? Op::TEX_DUAL : Op::TEX_SINGLE;
    const uint64_t mask = dual ? 15 : (1u << channels) - 1;
    // kraid/isa-v15.xml: VAR_TEX has a contiguous write mask and no
    // explicit coordinate staging registers. The output starts at temp[0].
    const uint64_t lower = v15::encodings[unsigned(tex)].value | (word & 0x300001ffULL) |
                           (uint64_t(gradient ? 7 : lod) << 13) | (mask << 24) |
                           (uint64_t(gradient ? 2 * dims : dims) << 32) |
                           (uint64_t(outputs - 1) << 35) | (uint64_t(wide) << 38) |
                           (dual ? word & (1ULL << 51) : 0);
    if (!execute_image(tex, lower, temp, 0, 8, source, pair, transfer, size, srt, ftz)) return false;
    std::memcpy(dest, temp, outputs * 4);
    if (update != 1) state.saved = update == 0 ? p : nullptr;
    return true;
}

// genxml/v15.xml Blend Function: RGB and alpha have independent A + B*C
// equations. No sRGB, dithering, dual-source or blend shader execution.
inline bool blend(const GraphicsState::Target& target, const image::Pixel& pixel,
                  uint32_t* input, const uint32_t* destination)
{
    const uint32_t eq = target.equation;
    if (pixel.regfmt != image::Pixel::Float || pixel.channels != 4 || !(eq >> 28) ||
        (eq & 0x0f000000))
        return false;
    float src[4], dst[4];
    std::memcpy(src, input, sizeof(src));
    std::memcpy(dst, destination, sizeof(dst));
    for (unsigned i = 0; i < 4; ++i) {
        if (!(eq & (1u << (28 + i)))) {
            input[i] = destination[i];
            continue;
        }
        const unsigned fn = (eq >> (i == 3 ? 12 : 0)) & 0xfff;
        const unsigned a = fn & 3, b = (fn >> 4) & 3, c = (fn >> 8) & 7;
        if (!a || !c || (fn & 0x44)) return false;
        const float op_a = a == 1 ? 0.f : a == 2 ? src[i] : dst[i];
        const float op_b[] = {src[i] - dst[i], src[i] + dst[i], src[i], dst[i]};
        float factor = 0;
        if (c == 7) {
            if (!pixel.normalized || pixel.snorm) return false;
            factor = pixel.bytes == 4 ? float(target.constant >> 8) / 255.f
                                      : float(target.constant) / 65535.f;
        } else {
            const float op_c[] = {0.f, 0.f, src[i], dst[i], 2.f * src[i], src[3], dst[3]};
            factor = op_c[c];
        }
        if (fn & 0x800) factor = 1.f - factor;
        input[i] = fp::bits((fn & 8 ? -op_a : op_a) +
                            (fn & 0x80 ? -op_b[b] : op_b[b]) * factor);
    }
    return true;
}

// Mesa pan_format.c uses different codes for blend destinations and
// texture views. Keep every 10-bit and floating-point tile at its native
// precision. Quantize the low-bit UNORM targets on final writeback.
inline uint32_t tile_format(uint32_t format)
{
    if ((format & ~(1u << 20)) == (237u << 12) ||
        (format & ~(1u << 12)) == ((226u << 12) | 16) ||
        (format & ~(1u << 12)) == (224u << 12) ||
        (format & ~(1u << 12)) == (232u << 12)) return 187u << 12;
    if (format == (238u << 12)) return 67u << 12;
    if (format == (199u << 12) || format == (207u << 12) || format == (89u << 12))
        return format | 16;
    return format;
}

inline bool tile(GraphicsState::Target& target, unsigned format, unsigned width,
                 unsigned count, bool store, bool covered, fp::Ftz ftz, uint32_t* data,
                 bool fixed = false)
{
    image::Pixel pixel {};
    const uint32_t conversion = tile_format(target.format);
    if (!pixel.decode(conversion) || (format && format != pixel.regfmt &&
        !(format == 3 && pixel.regfmt == image::Pixel::Float)) ||
        count != (format == 3 ? (width + 1) / 2 : width)) return false;

    auto access = [&](uint64_t address, void* bytes, size_t n, bool write, bool) {
        if (address || n > sizeof(target.color)) return false;
        if (write) std::memcpy(target.color, bytes, n);
        else std::memcpy(bytes, target.color, n);
        return true;
    };
    uint32_t rgba[4] { 0, 0, 0, pixel.regfmt == image::Pixel::Float ? 0x3f800000u : 1u };
    if (!store)
        return covered && pixel.access(access, sizeof(target.color), 0, rgba, false) &&
               pack(rgba, pixel.regfmt, format, width, count, ftz, data);
    if (width < pixel.channels) return false;
    for (unsigned i = 0; i < width; ++i) {
        if (format == 3) {
            float f;
            if (!operand(data[i / 2], 1 + (i & 1), ftz, f)) return false;
            rgba[i] = fp::bits(f);
        } else rgba[i] = data[i];
    }
    if (fixed) {
        uint32_t dst[4] {};
        if (!pixel.access(access, sizeof(target.color), 0, dst, false) ||
            !blend(target, pixel, rgba, dst)) return false;
    }
    return !covered || pixel.access(access, sizeof(target.color), 0, rgba, true);
}

} // namespace graphics

template <typename Source, typename Pair, typename Memory>
inline bool execute_graphics(v15::Op op, uint64_t word, uint32_t* r, unsigned dst,
                             unsigned registers, Source& source, Pair& pair, Memory& transfer,
                             size_t size, uint64_t srt, GraphicsState* state, fp::Ftz ftz = fp::Ftz::Preserve,
                             uint64_t* next_pc = nullptr)
{
    using v15::Op;
    if (dst >= registers || registers > 128) return false;
    const unsigned count = (word >> 32) & 7;
    const unsigned width = 1 + ((word >> 28) & 3);
    const unsigned format = (word >> 24) & 7;
    const unsigned slot = (word >> 30) & 3;
    uint32_t a, b, c;
    switch (op) {
    case Op::LEA_BUF_IMM: case Op::LEA_BUF: {
        const bool imm = op == Op::LEA_BUF_IMM;
        if (slot == 3 || count != 2 || count > registers - dst || (dst & 1) ||
            (word & (0xf8ULL << 32)) || (word & (imm ? 0x3ff00000 : 0x3fff0000)) ||
            !source(0, a)) return false;
        if (imm) b = graphics::handle((word >> 8) & 15, (word >> 12) & 255);
        else if (!source(1, b)) return false;
        if (state && state->shader_output && (b >> 24) == 61) {
            // Mesa pan_nir_lower_vs_outputs uses internal ID zero when
            // running a single vertex against its local output buffers.
            const unsigned slot = b & 0xffffff;
            if (a || slot > 1 || !(state->shader_output & (slot ? 4 : 1))) return false;
            const uint64_t addr = slot ? state->varying_va : state->position_va;
            r[dst] = uint32_t(addr);
            r[dst + 1] = addr >> 32;
            return true;
        }
        uint32_t buf[8];
        uint64_t addr;
        if (!graphics::descriptor(transfer, size, srt, b, buf) || buf[0] != 0x39 ||
            !graphics::element(buf, size, uint64_t(a) * buf[4], buf[4], addr)) return false;
        r[dst] = uint32_t(addr);
        r[dst + 1] = addr >> 32;
        return true;
    }
    case Op::LEA_ATTR_IMM: case Op::LEA_ATTR: case Op::LD_ATTR_IMM: case Op::LD_ATTR: {
        const bool lea = op == Op::LEA_ATTR_IMM || op == Op::LEA_ATTR;
        if (slot == 3 || count > registers - dst || (word & (0xc0ULL << 32)) ||
            (lea ? count != 3 || (dst & 1) || (word & 0x3f000000) : word & 0x08000000) ||
            !source(0, a) || !source(1, b)) return false;
        if (op == Op::LD_ATTR_IMM || op == Op::LEA_ATTR_IMM)
            c = graphics::handle((word >> 16) & 15, (word >> 20) & 15);
        else if (!source(2, c)) return false;
        return graphics::attribute(transfer, size, srt, c, a, b, lea, format, width, count, ftz, r + dst);
    }
    default: break;
    }
    if (!state || state->discarded) return false;
    if (op == Op::DISCARD_f32) {
        float x, y;
        if (dst || (word & 0x1c3e00000ULL) || !source(0, a) || !source(1, b) ||
            !graphics::operand(a, (word >> 28) & 3, ftz, x) ||
            !graphics::operand(b, (word >> 26) & 3, ftz, y)) return false;
        state->discarded = fp::compare((word >> 33) & 7, fp::modify(x, (word >> 38) & 3),
                                      fp::modify(y, (word >> 36) & 3));
        return true;
    }
    if (slot == 3) return false;
    switch (op) {
    case Op::VAR_TEX_BUF_SINGLE: case Op::VAR_TEX_SINGLE:
    case Op::VAR_TEX_BUF_GATHER: case Op::VAR_TEX_GATHER:
    case Op::VAR_TEX_BUF_GRADIENT: case Op::VAR_TEX_GRADIENT:
    case Op::VAR_TEX_BUF_DUAL: case Op::VAR_TEX_DUAL:
        return graphics::texture(op, word, r + dst, registers - dst, source, pair,
                                 transfer, size, srt, *state, ftz);
    default: break;
    }
    if (count > registers - dst) return false;
    switch (op) {
    case Op::LD_VAR_SPECIAL: case Op::LD_VAR: case Op::LD_VAR_IMM:
    case Op::LD_VAR_FLAT: case Op::LD_VAR_FLAT_IMM:
    case Op::LD_VAR_BUF_FLAT: case Op::LD_VAR_BUF_FLAT_IMM:
    case Op::LD_VAR_BUF_f32: case Op::LD_VAR_BUF_f16:
    case Op::LD_VAR_BUF_IMM_f32: case Op::LD_VAR_BUF_IMM_f16:
        return !(word & (1ULL << 39)) &&
               graphics::varying(op, word, width, count, source, transfer, size, srt, *state,
                                 ftz, r + dst);
    case Op::LD_TILE: case Op::ST_TILE: {
        // pan_nir_tile_rt_sample(): y=255 selects the current pixel.
        const bool store = op == Op::ST_TILE;
        if ((word & (0x78ULL << 32)) || (word & 0x08000000) ||
            !source(0, a) || !source(1, b) || !source(2, c) ||
            (a >> 16) != 0xff00 || (a & 0xff) || b > 1) return false;
        const unsigned rt = (a >> 8) & 255;
        return rt < 8 && c == state->target[rt].format &&
               graphics::tile(state->target[rt], format, width, count, store, b, ftz, r + dst);
    }
    case Op::BLEND: {
        // va_lower_blend() skips the generated blend-shader prologue in
        // fixed-function mode. The offset is unsigned in instruction words.
        const bool end = ((word >> 58) & 15) == 15;
        const unsigned skip = ((word >> 8) & 255) * 8;
        if ((!end && (!next_pc || (*next_pc & 7) || *next_pc > size || size - *next_pc < skip + 8)) ||
            (word & 0x7808000000ULL) ||
            !(word & (1ULL << 39)) || !source(2, c) || !state->valid_coverage(c)) return false;
        uint64_t desc;
        if (!(word >> 62) && (word & (1ULL << 48)) && (word & 0xf1) == 0xf0)
            desc = state->target[(word >> 1) & 7].blend;
        else if (!pair(0, desc)) return false;
        const unsigned rt = (desc >> 16) & 15, mode = desc & 3;
        if (rt >= 8 || (mode != 1 && mode != 2) ||
            uint32_t(desc) != (mode | ((width - 1) << 3) | (rt << 16)) ||
            (desc >> 32) != state->target[rt].format) return false;
        const bool covered = c & state->sample_bit;
        if (!graphics::tile(state->target[rt], format, width, count, true, covered,
                            ftz, r + dst, mode == 2))
            return false;
        state->color_written |= rt == 0 && covered;
        state->color_masked |= rt == 0 && !covered;
        if (!end) *next_pc += skip;
        return true;
    }
    case Op::ATEST: {
        // The direct and register-staged forms use the same sample test.
        const bool direct = (word & (1ULL << 50)) && ((word >> 16) & 255) == 0xea;
        float alpha;
        if (count != 1 || slot || (word >> 62) || (word & 0x40f3000000ULL) ||
            (!direct && ((word & (1ULL << 50)) || !source(2, c) || c != state->atest_datum())) ||
            !source(0, a) || !state->valid_coverage(a) || !source(1, b) ||
            !graphics::operand(b, (word >> 26) & 3, ftz, alpha)) return false;
        a &= state->sample_mask;
        if (state->alpha_to_coverage) {
            if (!(state->alpha_threshold >= 0 && state->alpha_threshold < 1)) return false;
            if (!(alpha > state->alpha_threshold)) a &= ~state->sample_bit;
        }
        r[dst] = a;
        return true;
    }
    case Op::ZS_EMIT: {
        // genxml Func for explicit depth, with Keep or Replace on a
        // passing stencil sample. No implicit depth/stencil writes.
        const bool depth = word & (1u << 25), stencil = word & (1u << 24);
        if (slot || count != 1 || (word & 0x40fc000000ULL) || (!depth && !stencil) ||
            !source(2, c) || !state->valid_coverage(c) ||
            (depth && !source(0, a)) || (stencil && !source(1, b)) ||
            state->depth_func > 7) return false;
        c &= state->sample_mask;
        float z = 0;
        if (depth) {
            if (!fp::unpack(a, false, ftz, z)) return false;
            const float old = state->depth;
            const bool pass[] = {false, z < old, z == old, z <= old, z > old, z != old, z >= old, true};
            if (!pass[state->depth_func]) c &= ~state->sample_bit;
        }
        if (depth && (c & state->sample_bit) && state->depth_write) {
            state->depth = z;
            state->depth_written = true;
        }
        if (stencil && (c & state->sample_bit) && state->stencil_replace) {
            state->stencil = uint8_t(b);
            state->stencil_written = true;
        }
        r[dst] = c;
        return true;
    }
    default: return false;
    }
}

} // namespace tmex
