// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "tmex_graphics.h"
#include "tmex_afbc.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace tmex {

// Mesa genxml/v15.xml RUN_FRAGMENT2, Fragment Flags and RGB Render Target.
// Gallium pan_csf.c stages the frame in SR28..55. SR54 is a software
// pointer, while SR38 points directly at the array of 64-byte targets.
struct Framebuffer {
private:
    static constexpr uint64_t va_limit = 1ULL << 48;

    static uint64_t pair(const uint32_t* p)
    {
        return p[0] | (uint64_t(p[1]) << 32);
    }

    template <typename Memory>
    static bool descriptor(Memory& access, uint64_t va, uint32_t (&d)[16])
    {
        return va && !(va & 63) && va < va_limit && access(va, d, sizeof(d), false, false);
    }

    template <typename Memory>
    static bool sampling(Memory& access, const uint32_t* r, unsigned writeback,
                         SamplePattern& samples)
    {
        // v15 FRAGMENT_FLAGS_1 and the sample_position_lut uploaded by
        // Mesa. Treat the guest's 8:8 positions as the source of truth.
        const unsigned log2 = r[33] & 7;
        const unsigned pattern = (r[33] >> 3) & 7;
        constexpr unsigned pattern_count[] = {1, 4, 4, 8, 16, 2};
        if (pattern >= 6 || pattern_count[pattern] != (1u << log2) ||
            (log2 ? writeback != 1 && writeback != 3 : writeback != 0)) return false;
        samples.count = 1u << log2;
        samples.pointer = pair(r + 44);
        samples.layered = writeback == 3;
        if (!log2) return true;
        const size_t size = samples.count * sizeof(SamplePattern::Position);
        if (!samples.pointer || (samples.pointer & 3) || samples.pointer > va_limit - size ||
            !access(samples.pointer, samples.positions, size, false, false)) return false;
        for (unsigned s = 0; s < samples.count; ++s) {
            const auto& pos = samples.positions[s];
            if (pos.x >= 256 || pos.y >= 256) return false;
        }
        return true;
    }

    struct Surface {
        Afbc afbc;
        uint64_t base, layer_stride;
        unsigned stride, row_pixels, rows, bytes, layers;
        bool tiled;

        bool init(const uint32_t* d, unsigned block, unsigned width, unsigned height,
                  unsigned pixel_bytes, unsigned sample_layers, bool zs = false)
        {
            tiled = block == 1;
            bytes = pixel_bytes;
            layers = sample_layers;
            if (block == 12 || block == 13) {
                row_pixels = width;
                rows = height;
                if (layers != 1) return false;
                if (zs) {
                    // AFBC ZS and S targets have no RGB conversion flags.
                    // Their body offset replaces the linear layer stride.
                    base = pair(d + 8);
                    stride = d[10];
                    layer_stride = 0;
                    return afbc.init_zs(base, stride, d[11], block, width, height, bytes);
                }
                return afbc.init(d, width, height, bytes);
            }
            if (block != 1 && block != 2) return false;
            base = pair(d + 8);
            stride = d[10] & 0x7ffffff;
            layer_stride = d[11] | (uint64_t(d[10] >> 27) << 32);
            row_pixels = tiled ? ((width + 15) / 16) * 256 : width;
            rows = tiled ? (height + 15) / 16 : height;
            // Mesa pan_linear_or_tiled_row_align_req for v15 RGB targets.
            const uint64_t end = uint64_t(rows - 1) * stride + row_pixels * bytes;
            return base && !((base | stride) & 63) && stride >= row_pixels * bytes &&
                   (layers == 1 || (!(layer_stride & 63) && layer_stride >= end)) &&
                   base < va_limit && end + (layers - 1) * layer_stride <= va_limit - base;
        }

        // Staging uses native pixel order without guest row padding. For a
        // U-interleaved 16x16 tile, interleave (x XOR y) with y, low bit first.
        unsigned index(unsigned x, unsigned y) const
        {
            if (!tiled) return y * row_pixels + x;
            constexpr unsigned spread[] = {
                0, 1, 4, 5, 16, 17, 20, 21, 64, 65, 68, 69, 80, 81, 84, 85,
            };
            return (y >> 4) * row_pixels + (x >> 4) * 256 +
                   spread[(x ^ y) & 15] + 2 * spread[y & 15];
        }

        // Coalesce contiguous writes. The MMU splits DMA at page boundaries.
        // Skipping gaps avoids reading or overwriting untouched pixels.
        template <typename Memory>
        bool store(Memory& access, uint8_t* pixels, const uint8_t* dirty) const
        {
            if (afbc.enabled()) return afbc.store(access, pixels, dirty);
            for (unsigned y = 0; y < rows * layers; ++y) {
                const uint64_t row = base + (y / rows) * layer_stride + uint64_t(y % rows) * stride;
                unsigned x = 0;
                while (x < row_pixels) {
                    while (x < row_pixels && !dirty[x]) ++x;
                    const unsigned first = x;
                    while (x < row_pixels && dirty[x]) ++x;
                    if (x > first && !access(row + first * bytes, pixels + first * bytes,
                                             (x - first) * bytes, true, false))
                        return false;
                }
                pixels += row_pixels * bytes;
                dirty += row_pixels;
            }
            return true;
        }
    };

    // v15 ZS Target. Mesa uses a distinct surface per sample for an
    // ordinary multisampled renderbuffer, even when color is resolved.
    // A retained MSAA surface is restored by the slot 1 pre-frame shader.
    struct Depth {
        Surface z, s;
        bool enabled = false, separate = false;

        template <typename Memory>
        bool init(Memory& access, const uint32_t* r, unsigned width, unsigned height,
                  SamplePattern& samples, float& clear)
        {
            enabled = r[34] & (1u << 18);
            separate = r[34] & (1u << 22);
            const bool preload = r[32] & 0x38;
            if (preload && !enabled && !separate) return false;
            const unsigned internal = (r[34] >> 16) & 3;
            // Gallium keeps the DBD and the internal Z format when the
            // application discards depth after drawing. Only the store
            // disappears. A CRC-only extension uses the default D24 mode.
            clear = 1.f;
            if (!enabled && !separate && !pair(r + 40)) return true;
            if (internal > 2) return false;
            uint32_t d[16] {};
            if ((enabled || separate || internal == 1) &&
                !descriptor(access, pair(r + 40), d)) return false;
            const unsigned format = d[0] & 15;
            const bool packed = internal == 1 && format == 5;
            // Mesa lowers AFBC D24X8 to three-byte D24 on v9+.
            const unsigned zblock = (d[0] >> 4) & 15;
            const bool d24 = internal == 1 && !packed && (zblock == 12 || zblock == 13);
            if (!enabled && !separate && internal == 1 && format != 4 && !packed && !d24)
                return true;
            samples.stencil = packed || separate;
            samples.stencil_clear = uint8_t(r[34]);
            samples.depth_unorm_max = internal == 0 ? 0xffff : internal == 1 ? 0xffffff : 0;
            if (!preload) std::memcpy(&clear, r + 35, sizeof(clear));
            if (!(clear >= 0 && clear <= 1)) return false;

            // D24S8 and Mesa X24S8 use the packed target. D32F_S8 uses
            // a separate S8 plane in the same descriptor.
            auto init_plane = [&](Surface& surface, unsigned offset, unsigned bytes) {
                const unsigned flags = d[0] >> (offset * 4);
                const unsigned block = (flags >> 4) & 15;
                const unsigned msaa = (flags >> 8) & 3;
                const bool clean_write = (d[0] >> 31) || (r[34] & (1u << (19 + offset)));
                return msaa == (samples.count > 1 ? 3u : 0u) && clean_write != preload &&
                       surface.init(d + offset, block, width, height, bytes, samples.count, true);
            };
            const unsigned expected = internal == 0 ? 1 : internal == 2 ? 14 :
                                      packed ? 5 : d24 ? 2 : 4;
            if (enabled && (format != expected ||
                            !init_plane(z, 0, internal == 0 ? 2 : d24 ? 3 : 4))) return false;
            return !separate || (!packed && ((d[0] >> 16) & 15) == 1 && init_plane(s, 4, 1));
        }

        template <typename Memory, typename Tiler>
        bool store(Memory& access, const uint32_t* r, unsigned width, unsigned height,
                   const Tiler& tiler) const
        {
            if (!enabled && !separate) return true;
            const auto& depth = tiler.depth;
            const auto& stencil = tiler.stencil;
            const auto& samples = tiler.samples;
            const unsigned unorm_max = samples.depth_unorm_max;
            const size_t size = width * height * samples.count;
            if ((!depth.empty() && depth.size() != size) ||
                (!stencil.empty() && stencil.size() != size)) return false;
            // Reuse one staging surface for all layers. Respect both
            // row/surface padding and the fragment job's inclusive bounds.
            auto write = [&](const Surface& plane) {
                Surface layer = plane;
                layer.layers = 1;
                std::vector<uint8_t> dirty(plane.row_pixels * plane.rows);
                std::vector<uint8_t> data(dirty.size() * plane.bytes);
                for (unsigned sample = 0; sample < plane.layers; ++sample) {
                    layer.base = plane.base + sample * plane.layer_stride;
                    for (unsigned y = r[28] >> 16; y <= r[29] >> 16; ++y) {
                        for (unsigned x = r[28] & 65535; x <= (r[29] & 65535); ++x) {
                            const unsigned i = plane.index(x, y);
                            const size_t j = (y * width + x) * plane.layers + sample;
                            const uint32_t st = stencil.empty() ? samples.stencil_clear : stencil[j];
                            uint32_t encoded = st;
                            if (plane.bytes != 1) {
                                const float value = depth.empty() ? tiler.depth_clear : depth[j];
                                if (!(value >= 0 && value <= 1)) return false;
                                encoded = unorm_max ? uint32_t(double(value) * unorm_max + .5)
                                                    : fp::bits(value);
                                if (samples.stencil && !separate) encoded |= st << 24;
                            }
                            std::memcpy(data.data() + i * plane.bytes, &encoded, plane.bytes);
                            dirty[i] = 1;
                        }
                    }
                    if (!layer.store(access, data.data(), dirty.data())) return false;
                }
                return true;
            };
            return (!enabled || write(z)) && (!separate || write(s));
        }
    };

    // Mesa pan_clear.c, mali_tib_layout. Integer and fractional bit
    // counts for low-bit UNORM tiles. Clear dithering is rejected.
    static unsigned bits(unsigned format, unsigned i)
    {
        if (format == 4) return 4;
        if (format == 5) return i == 3 ? 0 : i == 1 ? 6 : 5;
        if (format == 6) return i == 3 ? 1 : 5;
        return 8;
    }

    static uint32_t pack(const uint8_t* rgba, const unsigned* swizzle, unsigned format, bool srgb)
    {
        uint32_t value = 0;
        if (format == 2 || format >= 16) {
            std::memcpy(&value, rgba, 4);
            if (format != 2) return value; // Native FP, identity memory order.
            const uint32_t src = value;
            value = 0;
            for (unsigned i = 0; i < 4; ++i) {
                const unsigned c = swizzle[i];
                const unsigned mask = i == 3 ? 3 : 1023;
                value |= (c < 4 ? (src >> (10 * c)) & mask : c == 5 ? mask : 0) << (10 * i);
            }
            return value;
        }
        unsigned shift = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned src = swizzle[i];
            unsigned c = src < 4 ? rgba[src] : src == 5 ? 255 : 0;
            if (srgb && src < 3) {
                const float l = c / 255.f;
                const float s = l <= 0.0031308f ? 12.92f * l
                                               : 1.055f * std::pow(l, 1.f / 2.4f) - 0.055f;
                c = unsigned(255.f * s + 0.5f);
            }
            // Quantize to the nearest representable channel. Spatial
            // dithering of shaded fragments is outside this functional model.
            const unsigned width = bits(format, i), max = (1u << width) - 1;
            value |= ((c * max + 127) / 255) << shift;
            shift += width;
        }
        return value;
    }

public:
    // A suspended render keeps private tile data and GPU virtual addresses.
    // The final stores still use the current address-space translation.
    struct Frame {
        uint32_t regs[22] {}, rt[16] {};
        Depth depth {};
        std::vector<uint32_t> words;
        std::vector<uint8_t> dirty;
    };

    template <typename Memory, typename Tiler>
    static bool render(Memory& access, const uint32_t* r, uint64_t word, Tiler& tiler,
                       Frame* saved = nullptr, const bool* park = nullptr)
    {
        // One color attachment. Tile traversal order does not
        // affect a side-effect-free pass. Support INTERSECT in color slot 0
        // and/or PREPASS_ALWAYS in ZS slot 1. Reject post-frame shaders, TEM,
        // scaling, layered rendering and variable-rate shading.
        const unsigned order = (word >> 4) & 15;
        const unsigned preload = r[32] & 0x1ff;
        if ((word & ~0xf0ULL) != 0x0e000000381c0000ULL ||
            (order > 2 && order != 5 && order != 6) ||
            ((preload & 7) && (preload & 7) != 2) ||
            ((preload >> 3) && (preload >> 3) != 5) || (r[32] & 0xff000600) ||
            (r[33] & 0xf00000) || pair(r + 48)) return false;

        const unsigned width = (r[30] & 65535) + 1, height = (r[30] >> 16) + 1;
        const unsigned x0 = r[28] & 65535, y0 = r[28] >> 16;
        const unsigned x1 = r[29] & 65535, y1 = r[29] >> 16;
        if (x0 > x1 || y0 > y1 || x1 >= width || y1 >= height ||
            width > 8192 || height > 8192 || width * height > (1u << 24)) return false;

        Frame local;
        auto& frame = saved ? *saved : local;
        auto& rt = frame.rt;
        const bool resume = !frame.words.empty();
        if (resume) {
            if (std::memcmp(frame.regs, r + 28, sizeof(frame.regs))) return false;
        } else {
            std::memcpy(frame.regs, r + 28, sizeof(frame.regs));
            if (!descriptor(access, pair(r + 38), rt)) return false;
            SamplePattern pattern;
            if (!sampling(access, r, (rt[1] >> 12) & 3, pattern) ||
                width * height > (1u << 24) / pattern.count ||
                !frame.depth.init(access, r, width, height, pattern, tiler.depth_clear))
                return false;
            tiler.samples = pattern;
        }
        auto& samples = tiler.samples;
        // v15 Color Format and Float Color Format overlap. Validate
        // each pair against the internal tile format before any writes.
        Surface color;
        const unsigned format = rt[0] >> 26;
        const bool srgb = rt[1] & (1u << 14);
        const unsigned writeback = (rt[1] >> 3) & 31;
        unsigned bytes = 0;
        samples.color_format = 187u << 12;
        switch (format) {
        case 1:
            bytes = writeback == 16 ? 1 : writeback == 17 ? 2 : writeback == 19 ? 4 : 0;
            break;
        case 2:
            samples.color_format = 67u << 12;
            bytes = writeback == 24 ? 4 : 0;
            break;
        case 4: bytes = writeback == 20 ? 2 : 0; break; // RGBA4
        case 5: bytes = writeback == 21 ? 2 : 0; break; // RGB565
        case 6: bytes = writeback == 28 ? 2 : 0; break; // RGB5_A1
        case 16: case 17: case 20: // R16F, RG16F, R11F_G11F_B10F
            samples.color_format = ((format == 16 ? 199u : format == 17 ? 207u : 89u) << 12) | 16;
            bytes = writeback == format ? (format == 16 ? 2 : 4) : 0;
            break;
        }
        if ((rt[0] & 0x0300000f) || (srgb && (format != 1 || writeback != 19)) ||
            (rt[1] & 7) != 1 || !bytes ||
            !color.init(rt, (rt[1] >> 8) & 15, width, height, bytes,
                        samples.layered ? samples.count : 1)) return false;
        unsigned swizzle[4];
        for (unsigned i = 0; i < 4; ++i) {
            swizzle[i] = (rt[1] >> (16 + 3 * i)) & 7;
            if (swizzle[i] > 5 ||
                (format == 2 && swizzle[i] < 4 && (i == 3) != (swizzle[i] == 3)) ||
                (format >= 16 && i < (format == 16 ? 1u : format == 17 ? 2u : 3u) &&
                 swizzle[i] != i)) return false;
        }

        // pan_pack_color has already applied any sRGB conversion to the
        // clear value. The rasterizer produces linear RGBA8 fragments.
        tiler.color_cleared = (rt[1] >> 31) || (r[34] & (1u << 8));
        if ((preload & 7) && (tiler.color_cleared || (samples.count > 1 && !samples.layered)))
            return false;
        if (preload && !resume && !tiler.preload_frame(access, r)) return false;
        if (format >= 4 && format <= 6) {
            for (unsigned i = 0; i < 4; ++i) {
                const unsigned width = bits(format, i), max = (1u << width) - 1;
                const unsigned end = i == 3 ? 32 : (i + 1) * (format == 4 ? 8 : 10);
                tiler.clear_color[i] = max ? (((rt[12] >> (end - width)) & max) * 255 +
                                                max / 2) / max : 255;
            }
        } else {
            std::memcpy(tiler.clear_color, rt + 12, 4);
        }
        uint32_t clear = pack(tiler.clear_color, swizzle, format, false);
        // The packed clear is ready for direct writeback. Samples used
        // in blending or averaging must first return to linear space.
        if (srgb) {
            for (unsigned i = 0; i < 3; ++i) {
                const float s = tiler.clear_color[i] / 255.f;
                const float l = s <= 0.04045f ? s / 12.92f
                                               : std::pow((s + 0.055f) / 1.055f, 2.4f);
                tiler.clear_color[i] = uint8_t(255.f * l + 0.5f);
            }
        }
        const unsigned layer_size = color.row_pixels * color.rows;
        const unsigned count = layer_size * color.layers;
        // Repeat a single narrow pixel through the whole staging word.
        if (bytes == 1) clear = (clear & 0xffu) * 0x01010101u;
        if (bytes == 2) clear = (clear & 0xffffu) * 0x00010001u;
        const size_t words = (size_t(count) * bytes + 3) / 4;
        const bool full = tiler.color_cleared && !x0 && !y0 && r[29] == r[30] &&
                          width * height == layer_size;
        auto& dirty = frame.dirty;
        if (!resume) {
            frame.words.assign(words, clear);
            dirty.assign(count, full);
        } else if (frame.words.size() != words || dirty.size() != count) return false;
        auto* pixels = reinterpret_cast<uint8_t*>(frame.words.data());
        if (!resume && tiler.color_cleared && !full) {
            for (unsigned s = 0; s < color.layers; ++s)
                for (unsigned y = y0; y <= y1; ++y)
                    for (unsigned x = x0; x <= x1; ++x)
                        dirty[s * layer_size + color.index(x, y)] = 1;
        }

        auto pixel = [&](unsigned x, unsigned y, const GraphicsState::Target& target) {
            if (x >= width || y >= height || target.format != samples.color_format ||
                target.sample >= color.layers) return false;
            if (x < x0 || y < y0 || x > x1 || y > y1) return true;
            const unsigned i = target.sample * layer_size + color.index(x, y);
            const uint32_t value = pack(target.color, swizzle, format, srgb);
            std::memcpy(pixels + i * color.bytes, &value, color.bytes);
            dirty[i] = 1;
            return true;
        };
        return tiler.rasterize(access, width, height, pixel, park) &&
               frame.depth.store(access, r, width, height, tiler) &&
               color.store(access, pixels, dirty.data());
    }
};

} // namespace tmex
