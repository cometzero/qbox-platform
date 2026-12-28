// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "tmex_afbc.h"
#include "tmex_float.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace tmex {
namespace image {

// Resource, texture, sampler and plane descriptors stay immutable for one
// dispatch. Cache only successful metadata reads, never texels or shader data.
// The slot is a hint. The complete GPU VA must match on every hit.
struct DescriptorCache {
    template <typename Word, unsigned Count>
    struct Line {
        uint64_t tag = UINT64_MAX;
        Word words[Count] {};
    };
    Line<uint64_t, 2> resources[8];
    Line<uint32_t, 8> descriptors[16], planes[16];
};

template <typename Memory, typename Word, unsigned Count>
inline bool metadata(Memory& transfer, uint64_t address, Word* dest,
                     DescriptorCache::Line<Word, Count>* line)
{
    if (line && line->tag == address) {
        std::memcpy(dest, line->words, sizeof(line->words));
        return true;
    }
    if (!transfer(address, dest, Count * sizeof(Word), false, false)) return false;
    if (line) {
        std::memcpy(line->words, dest, sizeof(line->words));
        line->tag = address;
    }
    return true;
}

// Mesa pan_nir_load_va_desc() addresses a byte range in a descriptor
// table via LD_PKA with table handle 62. Image ops index 32-byte entries.
template <typename Memory>
inline bool resource(Memory& transfer, size_t size, uint64_t srt, unsigned table,
                     uint64_t offset, size_t len, uint64_t& address, DescriptorCache* cache = nullptr)
{
    const uint64_t base = srt & ~63ULL;
    if (table >= (srt & 63) || base > size || (table + 1) * 16 > size - base) return false;
    uint64_t res[2];
    if (!metadata(transfer, base + table * 16, res, cache ? &cache->resources[table & 7] : nullptr) ||
        res[0] >> 56 != 1 ||
        offset > res[1] || len > res[1] - offset) return false;
    const uint64_t ptr = res[0] & 0xffffffffffffffULL;
    if ((ptr & 31) || ptr > size || offset > size - ptr || len > size - ptr - offset) return false;
    address = ptr + offset;
    return true;
}

// Mesa panfrost/genxml/v15.xml, Pixel Format and Internal Conversion.
// Mesa pan_format.h maps R001/RG01 to RGB1. Missing channels read (0,0,0,1).
struct Pixel {
    enum { Float = 2, Signed = 4, Unsigned = 6 }; // Valhall Register format
    unsigned bytes, regfmt, channels;
    bool normalized, snorm, bgra;
    bool srgb = false, rgb1 = false;
    bool depth = false, z24x8 = false, stencil = false;
    unsigned packed = 0;
    bool alpha_first = false;

    bool decode(uint32_t format, bool texture_view = false)
    {
        // pan_format.c uses the same RGBA8 bytes for alpha, opaque and
        // sRGB views. Normalize only the texture read interpretation.
        const bool rgba8 = texture_view && ((format & ~(1u << 20)) >> 12) == 187;
        srgb = rgba8 && (format & (1u << 20));
        const unsigned id = rgba8 ? 187 : format >> 12;
        rgb1 = (rgba8 || (texture_view && (id == 65 || id == 67))) &&
               ((format & 0xfff) == 16 || (format & 0xfff) == 20);
        const unsigned order = (format & 0xfff) & ~(rgb1 ? 16u : 0u);
        packed = 0;
        alpha_first = id == 186 && (order == 8 || order == 12);
        // v15 texture views for depth preloads. Z16 and Z24X8 are
        // unorm, Z32 is binary32. Never expose writable color views.
        depth = texture_view && id >= 75 && id <= 77 && !order;
        z24x8 = depth && id == 77;
        // Stencil's GRBA interchange places S8 in R. The plane's
        // clump format selects the byte from a packed X24S8 texel.
        stencil = texture_view && id == 93 && order == 2;
        if (stencil || depth) {
            bytes = stencil ? 1 : id == 75 ? 2 : 4;
            channels = 1;
            regfmt = stencil ? Unsigned : Float;
            normalized = !stencil && id != 76;
            snorm = bgra = false;
            return true;
        }
        // v15 RGB565, RGB5_A1, RGB10_A2, R11F_G11F_B10F and RGBA4.
        if ((id == 64 && (order == 16 || order == 20)) ||
            ((id == 65 || id == 67 || id == 186) && (order == 0 || order == 4 || alpha_first)) ||
            (id == 89 && order == 16)) {
            packed = id;
            bytes = id == 67 || id == 89 ? 4 : 2;
            channels = id == 64 || id == 89 ? 3 : 4;
            regfmt = Float;
            normalized = id != 89;
            snorm = false;
            bgra = order & 4;
            return true;
        }
        if (id < 96 || id >= 224) return false;
        channels = ((id >> 3) & 3) + 1;
        bgra = order == 4;
        if (channels == 3 || (channels < 4 ? order != 16 : order != 0 && !bgra)) return false;
        // The same scalar encoding is repeated in groups of eight per channel count.
        const unsigned scalar = id - (channels - 1) * 8;
        snorm = scalar == 99 || scalar == 100;
        normalized = snorm || scalar == 163 || scalar == 164;
        regfmt = Float;
        if (normalized) bytes = channels * ((scalar == 99 || scalar == 163) ? 1 : 2);
        else if (scalar == 167) bytes = channels * 4; // 32F
#if defined(__FLT16_MANT_DIG__)
        else if (scalar == 199) bytes = channels * 2; // 16F
#endif
        else if (scalar >= 131 && scalar <= 133) {
            bytes = channels << (scalar - 131);
            regfmt = Unsigned;
        } else if (scalar >= 195 && scalar <= 197) {
            bytes = channels << (scalar - 195);
            regfmt = Signed;
        } else return false;
        return true;
    }

    void fill_missing(uint32_t* values) const
    {
        for (unsigned i = rgb1 ? 3 : channels; i < 4; ++i)
            values[i] = i == 3 ? (regfmt == Float ? 0x3f800000u : 1u) : 0u;
    }

    template <typename Memory>
    bool access(Memory& transfer, size_t size, uint64_t address, uint32_t* values, bool store) const
    {
        uint8_t raw[16];
        if (!bytes || bytes > sizeof(raw) || address > size || bytes > size - address ||
            (store && (rgb1 || srgb))) return false;
        if (!store && !transfer(address, raw, bytes, false, false)) return false;
        if (!convert(raw, values, store)) return false;
        return !store || transfer(address, raw, bytes, true, false);
    }

    // GL_EXT_packed_float uses five exponent bits with bias 15 and
    // no sign bit. Preserve subnormals, clamp finite overflow and keep
    // infinity distinct from the maximum finite value (Mesa format_r11g11b10f.h).
    static unsigned pack_ufloat(float f, unsigned mantissa)
    {
        const unsigned inf = 31u << mantissa;
        if (std::isnan(f)) return inf | 1;
        if (f <= 0) return 0;
        if (std::isinf(f)) return inf;
        const int exponent = std::max(-14, std::ilogb(f));
        if (exponent > 15) return inf - 1;
        const unsigned scaled = std::nearbyint(std::ldexp(f, int(mantissa) - exponent));
        return std::min(inf - 1, (unsigned(exponent + 14) << mantissa) + scaled);
    }

    static float unpack_ufloat(unsigned field, unsigned mantissa)
    {
        const int exponent = field >> mantissa;
        const unsigned one = 1u << mantissa, fraction = field & (one - 1);
        if (exponent == 31)
            return fraction ? std::numeric_limits<float>::quiet_NaN()
                            : std::numeric_limits<float>::infinity();
        return std::ldexp(float(exponent ? one + fraction : fraction),
                          std::max(exponent, 1) - 15 - int(mantissa));
    }

    bool convert(uint8_t* raw, uint32_t* values, bool store) const
    {
        if (packed) {
            if (store && (packed == 64 || rgb1)) return false;
            uint32_t word = 0;
            if (!store) std::memcpy(&word, raw, bytes);
            unsigned shift = 0;
            for (unsigned i = 0; i < channels; ++i) {
                const unsigned width = packed == 64 ? (i == 1 ? 6 : 5) :
                                       packed == 65 ? (i == 3 ? 1 : 5) :
                                       packed == 67 ? (i == 3 ? 2 : 10) :
                                       packed == 89 ? (i == 2 ? 10 : 11) : 4;
                const unsigned mask = (1u << width) - 1;
                const unsigned c = alpha_first ? (i + 3) & 3 : i;
                uint32_t& v = values[bgra && !(c & 1) ? 2 - c : c];
                if (store) {
                    float f;
                    std::memcpy(&f, &v, 4);
                    const unsigned field = packed == 89 ? pack_ufloat(f, width - 5) :
                        std::isnan(f) ? 0u : unsigned(std::nearbyint(std::clamp(double(f), 0., 1.) * mask));
                    word |= field << shift;
                } else {
                    const unsigned field = (word >> shift) & mask;
                    v = fp::bits(packed == 89 ? unpack_ufloat(field, width - 5)
                                              : float(field) / float(mask));
                }
                shift += width;
            }
            if (store) std::memcpy(raw, &word, bytes);
            else fill_missing(values);
            return true;
        }

        const unsigned step = bytes / channels;
        const uint32_t maxval = z24x8 ? 0xffffffu : UINT32_MAX >> (32 - step * 8);
        const int32_t hi = maxval >> 1;
        for (unsigned i = 0; i < channels; ++i) {
            uint8_t* p = raw + (bgra && !(i & 1) ? 2 - i : i) * step;
            uint32_t v = 0;
#if defined(__FLT16_MANT_DIG__)
            if (regfmt == Float && !normalized && step == 2) {
                _Float16 half;
                float f;
                if (store) {
                    std::memcpy(&f, values + i, 4);
                    half = static_cast<_Float16>(f);
                    std::memcpy(p, &half, 2);
                } else {
                    std::memcpy(&half, p, 2);
                    f = float(half);
                    std::memcpy(values + i, &f, 4);
                }
                continue;
            }
#endif
            if (store) {
                v = values[i];
                if (normalized) {
                    float f;
                    std::memcpy(&f, &v, 4);
                    const double unit = std::isnan(f) ? 0. : std::clamp(double(f), snorm ? -1. : 0., 1.);
                    v = int32_t(std::nearbyint(unit * (snorm ? hi : maxval)));
                } else if (regfmt == Unsigned) {
                    v = std::min(v, maxval);
                } else if (regfmt == Signed) {
                    v = std::clamp(int32_t(v), -hi - 1, hi);
                }
                std::memcpy(p, &v, step);
            } else {
                std::memcpy(&v, p, step);
                if (z24x8) v &= maxval;
                if ((snorm || regfmt == Signed) && v > unsigned(hi)) v |= ~maxval;
                if (normalized) {
                    float f = snorm ? std::max(-1.f, float(int32_t(v)) / float(hi))
                                    : float(v) / float(maxval);
                    // util_format_srgb_to_linear_float, before filtering.
                    if (srgb && i < 3)
                        f = f <= 0.04045f ? f / 12.92f : std::pow((f + 0.055f) / 1.055f, 2.4f);
                    std::memcpy(&v, &f, 4);
                }
                values[i] = v;
            }
        }
        if (!store) fill_missing(values);
        return true;
    }
};

// Generic Plane. Row stride counts bytes per row of tiles for U-interleaved
// images. Within a tile, interleave the four low bits of (x XOR y) and y
// as in Mesa panfrost/shared/pan_tiling.c.
inline bool resolve(const uint32_t* plane, unsigned bytes, const uint32_t* xyz,
                    const uint32_t* tex, size_t size, uint64_t& address, unsigned sample_id = 0,
                    bool stencil = false)
{
    const bool tiled = tex[2] & 0x1000;
    const unsigned clump = stencil ? (bytes == 4 ? 20u : 22u) : __builtin_ctz(bytes); // RAW8/16/32/64/128
    if (plane[0] != (clump << 24 | (tiled ? 0x11au : 0x21au)) || plane[7] != tex[1])
        return false;
    const uint64_t length = plane[1] | (uint64_t(plane[3] >> 16) << 32);
    const uint64_t base = plane[2] | (uint64_t(plane[3] & 0xffff) << 32);
    const uint64_t stride = plane[4] & 0x7ffffff;
    const uint64_t slice = plane[6] | (uint64_t(plane[4] >> 27) << 32);
    // pan_texture.c get_linear_or_u_tiled_plane_props() uses the same
    // stride for 3D slices and for distinct samples of a 2D attachment.
    const unsigned log2_samples = (tex[3] >> 13) & 7;
    if (log2_samples > 4 || (tex[7] >> 16) || (log2_samples && tex[7]) ||
        sample_id >= (1u << log2_samples) || xyz[2] > tex[7]) return false;
    const unsigned last = log2_samples ? (1u << log2_samples) - 1 : tex[7];
    // Validate all rows and slices even if this invocation only reads (0,0,0).
    const unsigned block = tiled ? 16 : 1;
    const unsigned row_bytes = ((plane[7] & 65535) / block + 1) * block * block * bytes;
    const uint64_t footprint = ((plane[7] >> 16) / block) * stride + row_bytes;
    if (row_bytes > stride || (last && footprint > slice) || last * slice + footprint > length ||
        base > size || length > size - base) return false;
    const unsigned x = xyz[0], y = xyz[1];
    uint64_t col = x, row = y;
    if (tiled) {
        col = (x >> 4) * 256;
        for (unsigned bit = 0; bit < 4; ++bit) {
            col |= ((x ^ y) & (1u << bit)) << bit;
            col |= (y & (1u << bit)) << (bit + 1);
        }
        row >>= 4;
    }

    address = base + (log2_samples ? sample_id : xyz[2]) * slice + row * stride + col * bytes;
    return true;
}

// Never expose a solid-color header or a compressed payload as a writable
// LEA_TEX address. Only sampling and direct loads use this read-only path.
template <typename Memory>
inline bool fetch(Memory& transfer, size_t size, const Pixel& pixel, const uint32_t* tex,
                  const uint32_t* plane, const uint32_t* xyz, uint32_t* values,
                  unsigned sample_id = 0)
{
    if ((plane[0] & 0xff) == 0x6a) {
        if ((tex[3] & 0xe000) || sample_id) return false;
        uint8_t raw[16] {};
        // v15 ZS targets use 16x16 superblocks without split or YTR.
        // Z24X8 views can read three stored bytes (D24) or four (D24S8).
        if ((pixel.depth || pixel.stencil) && (plane[0] & 0x30100)) return false;
        if (pixel.stencil)
            return Afbc::read_stencil(transfer, size, plane, tex, xyz, raw[0]) &&
                   pixel.convert(raw, values, false);
        const unsigned mode = plane[0] >> 26;
        const unsigned bytes = pixel.z24x8 && mode == 9 ? 3 : pixel.bytes;
        if (pixel.depth && mode != (bytes == 2 ? 3u : bytes == 3 ? 9u : 10u)) return false;
        const unsigned channels = pixel.depth ? bytes : pixel.channels;
        return Afbc::read(transfer, size, plane, tex, xyz, bytes, channels, raw) &&
               pixel.convert(raw, values, false);
    }
    uint64_t address;
    if (pixel.stencil) {
        const unsigned bytes = (plane[0] >> 24) == 20 ? 4 : 1;
        if (!resolve(plane, bytes, xyz, tex, size, address, sample_id, true)) return false;
        address += bytes - 1;
    } else if (!resolve(plane, pixel.bytes, xyz, tex, size, address, sample_id)) return false;
    return pixel.access(transfer, size, address, values, false);
}

// pan_nir_lower_tex.c: build_cube_coord2_face() consumes max(abs(x,y,z))
// and a face in bits 31:29. GL 4.6 table 8.19 defines the S/T signs.
template <typename Source>
inline bool cube(v15::Op op, uint64_t word, Source& source, fp::Ftz ftz, uint32_t& result)
{
    using v15::Op;
    const bool select = op == Op::CUBE_SSEL || op == Op::CUBE_TSEL;
    if (((word >> 53) & 3) != 3) return false;
    float p[3];
    for (unsigned i = 0; i < (select ? 2u : 3u); ++i) {
        uint32_t raw;
        const unsigned widen = (word >> (28 - 2 * i)) & 3;
        if (!source(i, raw) || widen == 3 ||
            !fp::unpack(raw >> (widen == 2 ? 16 : 0), widen != 0, ftz, p[i]) ||
            !std::isfinite(p[i])) return false;
        p[i] = fp::modify(p[i], (word >> (38 - 2 * i)) & 3);
    }
    if (!select) {
        // Resolve tied major axes in X, Y, Z order.
        unsigned axis = 0;
        for (unsigned i = 1; i < 3; ++i)
            if (std::fabs(p[i]) > std::fabs(p[axis])) axis = i;
        result = op == Op::CUBEFACE1 ? fp::bits(std::fabs(p[axis]))
            : (axis * 2 + unsigned(std::signbit(p[axis]))) << 29;
        return true;
    }

    uint32_t face;
    if (!source(2, face)) return false;
    face >>= 29;
    if (face > 5) return false;
    // S sources (Z,X), T sources (Y,Z); faces +X,-X,+Y,-Y,+Z,-Z.
    if (op == Op::CUBE_SSEL)
        result = fp::bits(face == 0 ? -p[0] : face == 1 ? p[0] : face == 5 ? -p[1] : p[1]);
    else
        result = fp::bits(face == 2 ? p[1] : face == 3 ? -p[1] : -p[0]);
    return true;
}

// OpenCL C image addressing. Resolve normalized repetition before converting
// to integer coordinates, so even very large finite coordinates are bounded.
struct Axis {
    int tap[2] {};
    double weight = 0;

    bool setup(uint32_t raw, unsigned extent, unsigned wrap, bool normalized, bool footprint)
    {
        float f;
        std::memcpy(&f, &raw, 4);
        if (!std::isfinite(f)) return false;
        double x = f;
        switch (wrap) {
        case 8: // repeat
            if (!normalized) return false;
            x -= std::floor(x);
            break;
        case 12: // mirrored repeat
            if (!normalized) return false;
            x = std::fmod(std::fabs(x), 2.);
            if (x > 1.) x = 2. - x;
            break;
        case 9: case 11: // clamp to edge or border
            break;
        default:
            return false;
        }
        if (normalized) x *= extent;
        if (footprint) x -= 0.5;
        x = std::clamp(x, -2., double(extent) + 1.);
        const int lower = int(std::floor(x));
        weight = x - lower;
        for (int j = 0; j < 2; ++j) {
            const int p = lower + j;
            if (wrap == 8) tap[j] = (p + int(extent)) % int(extent);
            else if (wrap == 11 && unsigned(p) >= extent) tap[j] = -1;
            else tap[j] = std::clamp(p, 0, int(extent) - 1);
        }
        return true;
    }
};

// Read through both texture component ordering and view swizzle. Gather
// returns a single component at (i0,j1), (i1,j1), (i1,j0), (i0,j0).
template <typename Memory>
inline bool sample(Memory& transfer, size_t size, const Pixel& pixel, const uint32_t* tex,
                   const uint32_t* plane, const uint32_t* sam, const unsigned* extent,
                   const uint32_t* coords, unsigned dim, int gather, uint32_t* result)
{
    const bool normalized = sam[0] & (1u << 25);
    const unsigned filters = (sam[0] >> 27) & 3;
    const bool linear = gather < 0 && !filters;
    const bool footprint = linear || gather >= 0;
    const bool cube_map = !(tex[0] & 0x70);
    if ((sam[0] & 0x3f) != 1 || (gather < 0 && filters != 0 && filters != 3) ||
        (linear && pixel.regfmt != Pixel::Float) || (gather >= 0 && dim != 2) ||
        (cube_map && (!normalized || (footprint && (sam[0] & (1u << 23)))))) return false;
    Axis axes[3];
    for (unsigned i = 0; i < dim; ++i) {
        const unsigned wrap = cube_map ? 9 : (sam[0] >> (16 - 4 * i)) & 15;
        if (!axes[i].setup(coords[i], extent[i], wrap, normalized, footprint)) return false;
    }

    double sum[4] {};
    for (unsigned tap = 0; tap < (footprint ? (1u << dim) : 1u); ++tap) {
        bool border = false;
        double weight = 1.;
        uint32_t xyz[3] {};
        for (unsigned i = 0; i < dim; ++i) {
            const unsigned side = (tap >> i) & 1;
            int p = axes[i].tap[side];
            border |= p < 0;
            xyz[i] = p;
            if (linear) weight *= side ? axes[i].weight : 1. - axes[i].weight;
        }
        if (!weight) continue;
        uint32_t rgba[6] { 0, 0, 0, 0, 0, pixel.regfmt == Pixel::Float ? 0x3f800000u : 1u };
        if (border) {
            std::memcpy(rgba, sam + 4, 16);
            pixel.fill_missing(rgba);
        } else if (!fetch(transfer, size, pixel, tex, plane, xyz, rgba)) return false;
        auto component = [&](unsigned c) { return rgba[(tex[2] >> (3 * c)) & 7]; };
        if (gather >= 0) {
            result[tap < 2 ? 3 - tap : tap - 2] = component(gather);
        } else {
            for (unsigned i = 0; i < 4; ++i) {
                uint32_t value = component(i);
                if (linear) {
                    float f;
                    std::memcpy(&f, &value, 4);
                    sum[i] += weight * f;
                } else result[i] = value;
            }
        }
    }
    if (linear)
        for (unsigned i = 0; i < 4; ++i) result[i] = fp::bits(float(sum[i]));
    return true;
}

// Mesa packs explicit LOD and the sampler/view clamps in 8:8 units.
// Leave implicit derivatives unresolved if they could change the result.
inline bool select_mip(const uint32_t* tex, uint32_t* sam, unsigned mode, int lod,
                       unsigned& level, unsigned& weight)
{
    const unsigned filter = (sam[0] >> 27) & 3;
    const unsigned mip = sam[0] >> 30;
    if (mode == 1 || mode == 6)
        return (filter == 0 || filter == 3) && (mip == 1 || !(tex[3] >> 16));

    const int lo = sam[1] & 0x1fff, hi = (sam[1] >> 16) & 0x1fff;
    if (lo > hi) return false;
    lod = std::clamp(lod, lo, hi);
    const bool magnify = lod <= ((sam[0] & (1u << 29)) ? 128 : 0);
    const bool nearest = (filter >> unsigned(magnify)) & 1;
    sam[0] = (sam[0] & ~(3u << 27)) | (nearest ? 3u << 27 : 0);
    if (mip == 1 || magnify) return true;

    lod = std::clamp(lod, int(tex[3] & 0x1fff), int(tex[3] >> 16));
    // Nearest chooses the lower level on a tie (tcuTexture.cpp).
    level = (lod + (mip ? 0 : 127)) >> 8;
    if (mip) weight = lod & 255;
    return true;
}

// build_va_gradient_desc() interleaves ddx/ddy for each coordinate. Only
// va_lower_lod()'s signed 8:8 LOD is public; do not fabricate the remaining
// gradient descriptor fields, implicit quad derivatives, or anisotropy.
inline bool gradient(const uint32_t* sr, unsigned dim, const unsigned* extent,
                     bool normalized, uint32_t& lod)
{
    double length2[2] {};
    for (unsigned i = 0; i < dim; ++i) {
        for (unsigned j = 0; j < 2; ++j) {
            float derivative;
            std::memcpy(&derivative, sr + 2 * i + j, 4);
            if (!std::isfinite(derivative)) return false;
            const double d = double(derivative) * (normalized ? extent[i] : 1);
            length2[j] += d * d;
        }
    }
    const double rho2 = std::max(length2[0], length2[1]);
    if (!rho2) return false;
    const double fixed = std::nearbyint(std::log2(rho2) * 128.);
    if (fixed < -32768. || fixed > 32767.) return false;
    lod = uint16_t(int16_t(fixed));
    return true;
}

} // namespace image

// Mesa Valhall ISA.xml, va_pack.c and pan_nir_lower_{tex,image}.c.
// On Valhall an array layer selects a plane descriptor, while a sample
// or Z slice selects a stride within that plane. Both use the caller's MMU.
template <typename Source, typename Pair, typename Memory>
inline bool execute_image(v15::Op op, uint64_t word, uint32_t* r, unsigned dst, unsigned registers,
                          Source& source, Pair& pair, Memory& transfer, size_t size, uint64_t srt,
                          fp::Ftz ftz = fp::Ftz::Preserve, image::DescriptorCache* cache = nullptr)
{
    using v15::Op;
    if (dst >= registers) return false;
    if (op == Op::CUBEFACE1 || op == Op::CUBEFACE2_V9 || op == Op::CUBE_SSEL || op == Op::CUBE_TSEL)
        return image::cube(op, word, source, ftz, r[dst]);

    const bool gather = op == Op::TEX_GATHER;
    const bool gradient = op == Op::TEX_GRADIENT;
    const bool dual = op == Op::TEX_DUAL;
    const bool sample = op == Op::TEX_SINGLE || gather || dual;
    const bool texture = sample || gradient || op == Op::TEX_FETCH;
    const bool lea = op == Op::LEA_TEX || op == Op::LEA_TEX_IMM;
    const bool store = op == Op::ST_CVT;
    const unsigned count = (word >> 32) & 7;
    const unsigned regfmt = (word >> 24) & 15;
    const unsigned width = 1 + ((word >> 28) & 3);
    if (count > registers - dst) return false;

    if (store || op == Op::LD_CVT) {
        image::Pixel pixel;
        uint64_t address;
        uint32_t format;
        const unsigned offset = (word >> 8) & 255;
        if (count != width || !pair(0, address) || address > size || offset > size - address ||
            !source(2, format) || !pixel.decode(format) || (regfmt && regfmt != pixel.regfmt))
            return false;
        if (store)
            return width >= pixel.channels && pixel.access(transfer, size, address + offset, r + dst, true);
        uint32_t rgba[4];
        if (!pixel.access(transfer, size, address + offset, rgba, false)) return false;
        std::memcpy(r + dst, rgba, width * 4);
        return true;
    }
    if (!texture && !lea && op != Op::LD_TEX && op != Op::LD_TEX_IMM) return false;

    auto descriptor = [&](uint32_t handle, uint32_t* dest) {
        uint64_t ptr;
        const unsigned table = handle >> 24;
        const unsigned index = handle & 0xffffff;
        const unsigned slot = (table * 7 + index) & 15;
        return image::resource(transfer, size, srt, table, index * 32, 32, ptr, cache) &&
               image::metadata(transfer, ptr, dest, cache ? &cache->descriptors[slot] : nullptr);
    };

    struct Handles { uint32_t tex, sam; };
    auto compact = [](uint32_t h) -> Handles {
        return { ((h >> 27) << 24) | ((h >> 16) & 0x7ff), (((h >> 11) & 31) << 24) | (h & 0x7ff) };
    };
    Handles first {}, second {};
    uint32_t xyz[3] {};
    unsigned sample_id = 0, layer = 0, fetch_level = 0;
    int lod = 0;
    unsigned out = dst, mask = 15, face = 0, outputs = count, primary = count, secondary_mask = 0;
    const bool second_half = dual && !(word & (1ULL << 51));
    const bool half = texture && !(word & (1ULL << 38));
    const bool cube_map = texture && width == 4;
    const bool array = texture && (word & 0x400);
    const unsigned mode = (word >> 13) & 7;
    if (texture) {
        const unsigned dims = cube_map ? 2 : width;
        const bool fetch_offset = op == Op::TEX_FETCH && (word & 0x800);
        if ((word & 0x1200) || ((word & 0x800) && !fetch_offset) || (cube_map && !sample) ||
            (array && (gradient || dims == 3)))
            return false;
        if (gradient) {
            if (mode != 7 || count != 2 * dims || regfmt != 1) return false;
        } else if (gather) {
            if (dims != 2 || (mode & 1) || count != dims + array) return false;
        } else {
            if (mode && (!sample || (mode != 1 && mode != 4 && mode != 6))) return false;
            const unsigned extra = mode == 4 || fetch_offset ? 1 : mode == 6 ? 2 : 0;
            if (count != dims + array + extra) return false;
            if (mode == 4) lod = int16_t(r[dst + dims + array]);
        }

        out = (word >> 16) & 255;
        mask = regfmt;
        outputs = 1 + ((word >> 35) & 7);
        const unsigned components = __builtin_popcount(mask);
        primary = half ? (components + 1) / 2 : components;
        if (!mask || out >= registers || outputs > registers - out || primary > outputs) return false;
        uint32_t offsets = 0;
        if (dual) {
            // kraid/isa-v15.xml: TEX_DUAL secondary_write_mask is a
            // contiguous prefix inferred from the remaining staging registers.
            const unsigned n = (outputs - primary) * (second_half ? 2 : 1);
            if (!n || n > 4 || (word & 0x100)) return false;
            secondary_mask = (1u << n) - 1;
        } else if (outputs != primary) return false;

        uint64_t handles;
        if (!pair(0, handles)) return false;
        if (dual) {
            // libpanthor.so valhall2spirv/vh_tex_lower.cpp: two compact
            // handles, primary in the low word and secondary in the high word.
            first = compact(uint32_t(handles));
            second = compact(handles >> 32);
        } else if (word & 0x100) {
            first = { uint32_t(handles >> 32), uint32_t(handles) };
        } else {
            offsets = handles >> 32;
            // va_lower_tex() packs a constant v11+ array index above
            // the three 4-bit offsets, even with a staged sample index.
            layer = (offsets >> 12) & 15;
            offsets &= ~0xf000u;
            if (layer && (array || gradient || dims == 3)) return false;
            if (offsets && (op != Op::TEX_FETCH || fetch_offset)) return false;
            first = compact(uint32_t(handles));
        }
        for (unsigned i = 0; i < dims; ++i) xyz[i] = r[dst + i];
        if (array) layer = r[dst + dims];
        if (op == Op::TEX_FETCH) {
            // Mesa va_lower_tex() packs S/T/R in 4-bit fields in the
            // compact handle or bytes in an extra staging register. TXF_MS
            // reuses the 2D texture's unused R field as a sample index.
            const unsigned bits = fetch_offset ? 8 : 4;
            if (fetch_offset) offsets = r[dst + dims + array];
            fetch_level = offsets >> 24;
            offsets &= 0xffffff;
            if (dims == 2) {
                const unsigned mask = (1u << bits) - 1;
                sample_id = (offsets >> (2 * bits)) & mask;
                offsets &= ~(mask << (2 * bits));
            }
            if (offsets >> (dims * bits)) return false;
            const int sign = 1 << (bits - 1);
            for (unsigned i = 0; i < dims; ++i) {
                const int field = (offsets >> (i * bits)) & (2 * sign - 1);
                const int delta = (field ^ sign) - sign;
                const int64_t coord = int64_t(int32_t(xyz[i])) + delta;
                if (coord < 0 || coord > UINT16_MAX) return false;
                xyz[i] = uint32_t(coord);
            }
        }
        if (cube_map) {
            // build_cube_desc() replaces S[31:29] with a face number.
            face = xyz[0] >> 29;
            if (face >= 6) return false;
            xyz[0] &= 0x1fffffff;
            if (xyz[0]) xyz[0] |= 1u << 29;
        }
    } else {
        uint32_t xy, zw;
        if (lea ? count != 3 : count != width) return false;
        if (!source(0, xy) || !source(1, zw)) return false;
        xyz[0] = xy & 0xffff;
        xyz[1] = xy >> 16;
        xyz[2] = zw & 65535;
        layer = zw >> 16;
        if (op == Op::LEA_TEX_IMM || op == Op::LD_TEX_IMM) {
            const unsigned table = (word >> 16) & 15;
            first.tex = ((table < 12 ? table : table + 48) << 24) | ((word >> 20) & 15);
        } else if (!source(2, first.tex)) return false;
        if (!lea) mask = (1u << width) - 1;
    }

    auto view = [&](Handles handles, unsigned write_mask, bool pack16, uint32_t* dest) {
        image::Pixel pixel;
        uint64_t address;
        uint32_t tex[8], plane[8], sam[8];
        if (!descriptor(handles.tex, tex)) return false;
        const unsigned raw_dim = (tex[0] >> 4) & 7;
        const unsigned dim = cube_map ? 2 : raw_dim;
        const unsigned log2_samples = (tex[3] >> 13) & 7;
        const unsigned last = (tex[2] >> 16) & 31;
        if (!dim || dim > 3 || (texture && (cube_map ? raw_dim != 0 : dim != width)) ||
            (tex[0] & 0x38f) != 2 || (tex[2] & ~0x1f1fffu) ||
            (tex[3] >> 16) > last * 256 || (tex[3] & 0x1fff) > (tex[3] >> 16) ||
            fetch_level > last || (last && (!texture || log2_samples)) ||
            (tex[6] >> 16) || (dim == 3 && tex[6]) || (tex[7] >> 16) || log2_samples > 4 ||
            (log2_samples && ((texture && op != Op::TEX_FETCH) || dim != 2))) return false;
        if (log2_samples && !texture) {
            // pack_image_coords(): S,T,sample,layer in four 16-bit fields.
            sample_id = xyz[2];
            xyz[2] = 0;
        }
        if (sample_id >= (1u << log2_samples)) return false;
        const uint32_t format = tex[0] >> 10;
        if (!pixel.decode(format, !lea) || (!texture && !lea && regfmt && regfmt != pixel.regfmt))
            return false;
        const unsigned extent[] = { 1 + (tex[1] & 65535), 1 + (tex[1] >> 16), 1 + tex[7] };
        if ((cube_map && extent[0] != extent[1]) ||
            !(std::max({extent[0], extent[1], extent[2]}) >> last)) return false;
        for (unsigned i = dim; i < 3; ++i)
            if (extent[i] != 1) return false;
        for (unsigned i = 0; i < 4; ++i)
            if (((tex[2] >> (3 * i)) & 7) >= 6) return false;
        if ((sample || gradient) && (!descriptor(handles.sam, sam) || (sam[0] & 0x3f) != 1 ||
                                     (sam[2] & 0x1f0000))) return false;
        if (gradient)
            return image::gradient(r + dst, dim, extent, sam[0] & (1u << 25), dest[0]);

        unsigned slice = layer;
        if (array && sample) {
            float index;
            std::memcpy(&index, &layer, sizeof(index));
            if (!std::isfinite(index)) return false;
            const float bounded = std::clamp(index, 0.f, float(tex[6]));
            slice = (sam[0] & (1u << 21)) ? unsigned(std::nearbyint(bounded))
                                            : unsigned(std::floor(bounded + 0.5f));
        }
        if (slice > tex[6]) return false;
        const uint64_t ptr = tex[4] | (uint64_t(tex[5]) << 32);
        // pan_emit_iview_texture_payload() enumerates levels inside layers.
        const unsigned base = (cube_map ? 6 * slice + face : slice) * (last + 1);
        unsigned selected[3];
        auto load_plane = [&](unsigned level) {
            const uint64_t offset = (base + level) * sizeof(plane);
            if (level > last || (ptr & 31) || ptr > size || offset + sizeof(plane) > size - ptr)
                return false;
            for (unsigned i = 0; i < 3; ++i) {
                selected[i] = std::max(1u, extent[i] >> level);
                if (!sample && xyz[i] >= selected[i]) return false;
            }
            tex[1] = (selected[0] - 1) | ((selected[1] - 1) << 16);
            tex[7] = selected[2] - 1;
            const uint64_t va = ptr + offset;
            const unsigned slot = ((va >> 5) ^ (va >> 11) ^ (va >> 17)) & 15;
            return image::metadata(transfer, va, plane, cache ? &cache->planes[slot] : nullptr);
        };
        uint32_t result[4] {};
        if (sample) {
            const int component = gather ? int((word >> 14) & 3) : -1;
            unsigned level = 0, weight = 0;
            if (!gather && !image::select_mip(tex, sam, mode, lod, level, weight)) return false;
            auto read_level = [&](unsigned l, uint32_t* dst) {
                return load_plane(l) && image::sample(transfer, size, pixel, tex, plane, sam,
                                                       selected, xyz, dim, component, dst);
            };
            if (!read_level(level, result)) return false;
            if (weight) {
                uint32_t next[4];
                if (pixel.regfmt != image::Pixel::Float || !read_level(level + 1, next)) return false;
                for (unsigned i = 0; i < 4; ++i) {
                    float a, b;
                    std::memcpy(&a, result + i, 4);
                    std::memcpy(&b, next + i, 4);
                    result[i] = fp::bits(float((double(a) * (256 - weight) + double(b) * weight) / 256));
                }
            }
        } else {
            if (!load_plane(fetch_level)) return false;
            if (lea) {
                if ((dst & 1) || (tex[2] & 0xfff) != 0x688 ||
                    !image::resolve(plane, pixel.bytes, xyz, tex, size, address, sample_id)) return false;
                dest[0] = uint32_t(address);
                dest[1] = address >> 32;
                dest[2] = format;
                return true;
            }
            uint32_t values[6] { 0, 0, 0, 0, 0, pixel.regfmt == image::Pixel::Float ? 0x3f800000u : 1u };
            if (!image::fetch(transfer, size, pixel, tex, plane, xyz, values, sample_id)) return false;
            for (unsigned i = 0; i < 4; ++i) result[i] = values[(tex[2] >> (3 * i)) & 7];
        }

        unsigned lane = 0;
        for (unsigned i = 0; i < 4; ++i) {
            if (!(write_mask & (1u << i))) continue;
            uint32_t value = result[i];
            if (!pack16) *dest++ = value;
            else {
                if (pixel.regfmt == image::Pixel::Float) {
#if defined(__FLT16_MANT_DIG__)
                    float f;
                    std::memcpy(&f, &value, 4);
                    value = fp::pack(f, true, ftz);
#else
                    return false;
#endif
                }
                if (lane & 1) *dest++ |= value << 16;
                else *dest = value & 65535;
                ++lane;
            }
        }
        return true;
    };

    // The two samples may share source and destination registers. Commit
    // neither half until both lookups and all translations have succeeded.
    uint32_t staged[8] {};
    if (!view(first, mask, half, staged) ||
        (dual && !view(second, secondary_mask, second_half, staged + primary))) return false;
    std::memcpy(r + out, staged, outputs * sizeof(uint32_t));
    return true;
}

} // namespace tmex
