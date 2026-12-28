// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace tmex {

// AFBC, v15 AFBC Plane and AFBC RGB Render Target. Keep everything in
// guest memory so another queue, a CPU mapping or a different texture view
// sees the actual header and body. No private shadow image.
class Afbc {
    uint64_t base = 0, length = 0;
    unsigned width = 0, height = 0, bytes = 0, stride = 0, tile = 0, mode = 0;
    unsigned block_w = 16, block_h = 16;
    uint32_t body = 0;
    bool split = false, ytr = false;

    // pan_afbc.h and pan_mod.c. Stride is in bytes per row of header tiles.
    // Narrow formats group 8x8 headers per tile, wider ones group 4x4.
    bool layout(bool tiled, bool wide, uint64_t& headers)
    {
        if (!base || !width || !height || width > 16384 || height > 16384) return false;
        // pan_afbc_check_params requires split for 32x8 above 16 bpp
        // and prohibits it for RGB565.
        if (wide && !((mode == 10 && split) || (mode == 4 && !split))) return false;
        block_w = wide ? 32 : 16;
        block_h = wide ? 8 : 16;
        tile = tiled ? (bytes > 4 ? 4 : 8) : 1;
        const unsigned align = tiled ? 4096 : 128;
        const unsigned group_w = tile * block_w, group_h = tile * block_h;
        const unsigned tile_bytes = 16 * tile * tile;
        if ((base & (align - 1)) || stride % tile_bytes ||
            stride < ((width + group_w - 1) / group_w) * tile_bytes) return false;
        // pan_afbc_renderblock_size rounds even a single 32x8 block
        // up to the renderer's 16-pixel tile height.
        const unsigned aligned_h = (height + 15) & ~15u;
        headers = uint64_t((aligned_h + group_h - 1) / group_h) * stride;
        const uint64_t offset = (headers + align - 1) & ~uint64_t(align - 1);
        if (offset > UINT32_MAX) return false;
        body = uint32_t(offset);
        return true;
    }

    // RGB, ZS and S render targets share the same sparse payload slots.
    bool sparse(uint64_t address, uint32_t row_stride, uint32_t offset,
                unsigned block, unsigned w, unsigned h, unsigned pixel_bytes, bool wide)
    {
        width = w;
        height = h;
        bytes = pixel_bytes;
        base = address;
        stride = row_stride;
        uint64_t headers;
        if ((block != 12 && block != 13) || (stride >> 27) ||
            !layout(block == 13, wide, headers) || offset < body ||
            (offset & (block == 13 ? 4095 : 127))) return false;
        body = offset;
        const uint64_t size = body + headers * 16 * bytes;
        if (size > (1ULL << 32) || base > (1ULL << 48) - size) return false;
        length = size;
        return true;
    }

    // Mesa pan_mod_conv_cso.c get_morton_index before commit 98c8c9575599.
    unsigned index(unsigned bx, unsigned by) const
    {
        constexpr unsigned spread[] = {0, 1, 4, 5, 16, 17, 20, 21};
        return (by / tile) * (stride / 16) + (bx / tile) * tile * tile +
               spread[bx % tile] + 2 * spread[by % tile];
    }

    // AFBC subblocks follow the path from (1,1) to (1,2). Samples within
    // each 4x4 subblock are raster ordered. See Fuchsia display-test
    // src/graphics/display/bin/display-test/image.cc, Image::RenderTiled.
    unsigned sample(unsigned x, unsigned y) const
    {
        constexpr unsigned block[] = {
             2,  3, 4,  5,
             1,  0, 7,  6,
            14, 15, 8,  9,
            13, 12, 11, 10,
        };
        // Captured Cfg4 32x8 gradients run left-to-right in two rows.
        const unsigned slot = block_w == 32 ? ((y & 4) << 1) + ((x >> 2) & 7)
                                            : block[(y & 12) + ((x >> 2) & 3)];
        return slot * 16 + (y & 3) * 4 + (x & 3);
    }

    // Each 4x4 channel has a minimum, four quadrant minima and sixteen
    // samples. Store differences to the parent, in breadth-first order.
    // US9014496B2 figures 2-6 describe the minimum and bit-count trees.
    // Field widths, component order and packing below match the Cfg4
    // RG16/AB24 BO captures, including the one-bit and raw fallbacks.
    struct Channel {
        unsigned base = 0, width[5] {}, delta[5][4] {};

        void analyse(bool alpha)
        {
            bool constant = true;
            for (unsigned k = 5; k-- > 0;) {
                auto* d = delta[k];
                const unsigned m = *std::min_element(d, d + 4);
                if (k) delta[0][k - 1] = m;
                else base = m;
                unsigned mask = 0;
                for (unsigned i = 0; i < 4; ++i) mask |= (d[i] -= m);
                for (; mask; mask >>= 1) ++width[k];
                if (width[k]) constant = false;
            }
            if (constant) {
                width[0] = alpha && base == 255 ? 14 : 15;
                return;
            }
            // Quadrant widths are signed two-bit adjustments to the
            // root width, so an outlying quadrant may raise the root.
            for (unsigned k = 1; k < 5; ++k)
                if (width[k] > width[0] + 1) width[0] = width[k] - 1;
            for (unsigned k = 1; k < 5; ++k)
                if (width[0] > width[k] + 2) width[k] = width[0] - 2;
        }
    };

    // Fields are little-endian and at most nine bits wide. Never read
    // padding from the next subblock, even when the last field straddles
    // a byte. An encoder that runs out of space keeps the raw samples.
    struct Stream {
        uint8_t* data;
        unsigned limit;
        bool write;
        unsigned pos = 0;

        unsigned field(unsigned n, unsigned value)
        {
            const unsigned i = pos / 8, shift = pos % 8;
            pos += n;
            if (pos > limit) return 0;
            const unsigned mask = (1u << n) - 1;
            if (write) {
                const unsigned word = (value & mask) << shift;
                data[i] |= word;
                if (n + shift > 8) data[i + 1] |= word >> 8;
                return value & mask;
            }
            unsigned word = data[i];
            if (n + shift > 8) word |= unsigned(data[i + 1]) << 8;
            return (word >> shift) & mask;
        }

        bool children(unsigned n, unsigned* d)
        {
            if (!n) return true;
            // Width one stores a bitmap. Wider deltas omit one zero
            // child, then interleave the remaining children bit by bit.
            unsigned omit = 4;
            if (n > 1) {
                if (write) omit = std::find(d, d + 4, 0u) - d;
                omit = field(2, omit);
            }
            for (unsigned bit = 0; bit < n; ++bit)
                for (unsigned i = 0; i < 4; ++i)
                    if (i != omit) d[i] |= field(1, d[i] >> bit) << bit;
            // A minimum tree always has at least one zero child.
            return pos <= limit && (n != 1 || std::find(d, d + 4, 0u) != d + 4);
        }
    };

    // RG16 full-color clears on Cfg4 have a four-byte payload. The
    // YTR path works on the actual 5/6/5 channel values in memory order.
    // Nonuniform RGB565 uses raw 4x4s until its widths are verified.
    bool rgb565(Stream& stream, uint8_t* raw) const
    {
        unsigned b = 0, g = 0, r = 0;
        if (stream.write) {
            if (std::memcmp(raw, raw + 2, 30)) return false;
            b = raw[0] & 31;
            g = ((raw[0] >> 5) | (raw[1] << 3)) & 63;
            r = raw[1] >> 3;
        } else if (stream.limit != 32) return false;
        if (ytr) {
            if (stream.field(12, 0xfff) != 0xfff) return false;
            unsigned y = stream.field(6, (b + 2 * g + r) / 4);
            unsigned db = stream.field(7, b + 64 - g);
            unsigned dr = stream.field(7, r + 64 - g);
            g = y + 32 - (db + dr) / 4;
            b = g + db - 64;
            r = g + dr - 64;
            if (g > 63 || b > 31 || r > 31) return false;
        } else {
            if (stream.field(10, 0x3ff) != 0x3ff) return false;
            b = stream.field(5, b);
            g = stream.field(6, g);
            r = stream.field(5, r);
            if (stream.field(6, 0)) return false;
        }
        if (!stream.write)
            for (unsigned p = 0; p < 16; ++p) {
                raw[2 * p] = b | (g << 5);
                raw[2 * p + 1] = (g >> 3) | (r << 3);
            }
        return true;
    }

    bool transcode(Stream& stream, uint8_t* raw) const
    {
        if (mode == 4) return rgb565(stream, raw);
        if (mode != 0 && mode != 3 && mode != 9 && mode != 10) return false;
        const unsigned count = bytes; // R8, RG8, RGB8 or RGBA8
        const unsigned bits[] = {8, ytr ? 9u : 8u, ytr ? 9u : 8u, 8};
        Channel ch[4];
        if (stream.write) {
            for (unsigned p = 0; p < 16; ++p) {
                const auto* src = raw + p * count;
                const unsigned k = 1 + (p >> 3) * 2 + ((p >> 1) & 1);
                const unsigned i = (p & 1) + ((p >> 1) & 2);
                for (unsigned c = 0; c < count; ++c) ch[c].delta[k][i] = src[c];
                if (ytr) {
                    ch[0].delta[k][i] = (src[0] + 2 * src[1] + src[2]) / 4;
                    ch[1].delta[k][i] = 256 + src[0] - src[1];
                    ch[2].delta[k][i] = 256 + src[2] - src[1];
                }
            }
        }
        for (unsigned c = 0; c < count; ++c) {
            if (stream.write) ch[c].analyse(c == 3);
            unsigned& n = ch[c].width[0];
            n = stream.field(4, n);
            if (n > bits[c] && n != 15 && !(c == 3 && n == 14)) return false;
        }
        for (unsigned c = 0; c < count; ++c) {
            auto* w = ch[c].width;
            if (w[0] > bits[c]) continue;
            for (unsigned k = 1; k < 5; ++k) {
                const unsigned adjustment = stream.field(2, w[k] - w[0]);
                w[k] = w[0] + adjustment - (adjustment >= 2 ? 4 : 0);
                if (w[k] > bits[c]) return false;
            }
        }
        for (unsigned c = 0; c < count; ++c)
            ch[c].base = (c == 3 && ch[c].width[0] == 14) ?
                         255 : stream.field(bits[c], ch[c].base);
        for (unsigned k = 0; k < 5; ++k)
            for (unsigned c = 0; c < count; ++c)
                if (ch[c].width[0] <= bits[c] &&
                    !stream.children(ch[c].width[k], ch[c].delta[k])) return false;
        if (stream.pos > stream.limit) return false;
        if (stream.write) return true;
        if (stream.limit - stream.pos >= 8 ||
            ((stream.pos & 7) && (stream.data[stream.pos / 8] >> (stream.pos & 7)))) return false;
        for (unsigned p = 0; p < 16; ++p) {
            const unsigned q = (p >> 3) * 2 + ((p >> 1) & 1);
            const unsigned i = (p & 1) + ((p >> 1) & 2);
            unsigned v[4] {};
            for (unsigned c = 0; c < count; ++c) {
                v[c] = ch[c].base + ch[c].delta[0][q] + ch[c].delta[q + 1][i];
                if (v[c] >= (1u << bits[c])) return false;
            }
            if (ytr) {
                // Undo floor((R+2G+B)/4) with non-negative division.
                const unsigned g = v[0] + 128 - (v[1] + v[2]) / 4;
                v[0] = g + v[1] - 256;
                v[1] = g;
                v[2] = g + v[2] - 256;
                if (v[0] > 255 || g > 255 || v[2] > 255) return false;
            }
            for (unsigned c = 0; c < count; ++c) raw[count * p + c] = v[c];
        }
        return true;
    }

    unsigned encode(uint8_t* src) const
    {
        if (split && block_w != 32) return 1;
        uint8_t packed[64] {};
        Stream stream { packed, (16 * bytes - 1) * 8, true };
        if (!transcode(stream, src)) return 1;
        const unsigned n = (stream.pos + 7) / 8;
        std::memcpy(src, packed, n);
        return n;
    }

    bool decode(uint8_t* src, unsigned n, uint8_t* raw) const
    {
        Stream stream { src, n * 8, false };
        return transcode(stream, raw);
    }


    // Mesa pan_afbc_payload_size and Arm US10430099B2, figures 4-8.
    // The first zero length indicates a solid block. Later zeroes copy
    // the preceding 4x4, one denotes raw and larger values count bytes.
    // Track extents even for unimplemented codecs so that a later
    // supported subblock is independently addressable.
    struct Payload {
        unsigned offset[16], size = 0;
        uint8_t code[16]; // Resolved length codes, including copy chains.
    };

    template <typename Memory>
    bool read_header(Memory& access, unsigned i, uint32_t (&h)[4], Payload& payload) const
    {
        if (!access(base + 16ULL * i, h, sizeof(h), false, false)) return false;
        // A zero-filled header is also Mesa's initialization for fresh BOs.
        // US10430099B2 figure 8 places the uncompressed pixel at byte 8.
        // Cfg4 FVP RG16 + SC stores red there as 00 f8, with zero padding.
        if (!h[0])
            return !h[1] && !h[3] &&
                   (!h[2] || bytes == 4 || (bytes == 1 && !(h[2] >> 8)) ||
                    (bytes == 2 && !(h[2] >> 16)) || (bytes == 3 && !(h[2] >> 24)));
        if ((h[0] & 15) || h[0] < body) return false;
        // Wide RG16 has only been measured with two equal runs.
        // Continue to accept a single repeated raw subblock as well.
        if (block_w == 32 && mode == 4 &&
            !((h[1] == 1 || h[1] == 4) && (!h[2] || h[2] == h[1] << 16) && !h[3]))
            return false;
        for (unsigned j = 0; j < 16; ++j) {
            const unsigned bit = j * 6, word = 1 + bit / 32, shift = bit % 32;
            unsigned n = h[word] >> shift;
            if (shift > 26) n |= h[word + 1] << (32 - shift);
            n &= 63;
            if (n >= 16 * bytes) return false; // raw uses code 1
            // DRM_FORMAT_MOD_ARM_AFBC SPLIT fixes the second half at
            // the slot midpoint. Cfg4 0x72 images confirm a 512-byte gap
            // between starts. Keep 16x16 split restricted to raw data.
            if (split && block_w != 32 && n != 1) return false;
            if (split && j == 8) {
                if (payload.size > 128 * bytes) return false;
                payload.size = 128 * bytes;
            }
            if (!n) {
                if (!j || (split && j == 8)) return false;
                payload.offset[j] = payload.offset[j - 1];
                payload.code[j] = payload.code[j - 1];
            } else {
                payload.offset[j] = payload.size;
                payload.code[j] = n;
                payload.size += n == 1 ? 16 * bytes : n;
            }
        }
        payload.size = (payload.size + 15) & ~15u;
        if (payload.size > 256 * bytes || uint64_t(h[0]) + payload.size > length) return false;
        if (block_w == 32 && mode == 4 && h[2]) {
            uint8_t halves[64];
            const unsigned n = payload.offset[8];
            if (n > sizeof(halves) / 2 || !access(base + h[0], halves, 2 * n, false, false) ||
                std::memcmp(halves, halves + n, n)) return false;
        }
        return true;
    }

    // Pack runs in place. Compare with the last emitted 4x4 so that
    // repeated copies never consume payload space. In raw subblocks
    // samples retain their original channels even if YTR is enabled.
    unsigned pack(uint8_t* data, const uint8_t* code, uint32_t* h) const
    {
        const unsigned block = 16 * bytes;
        h[1] = h[2] = h[3] = 0;
        unsigned size = 0, previous = 0;
        for (unsigned j = 0; j < 16; ++j) {
            if (split && j == 8) {
                std::memset(data + size, 0, 128 * bytes - size);
                size = 128 * bytes;
            }
            auto* src = data + j * block;
            const unsigned n = code[j] == 1 ? encode(src) : code[j];
            const unsigned len = n == 1 ? block : n;
            // The measured wide stream starts a fresh run every four
            // subblocks in 0x72, and every eight in 0x42.
            const unsigned run = block_w == 32 ? (split ? 4 : 8) : (split ? 1 : 16);
            if ((j % run) && n == previous && !std::memcmp(src, data + size - len, len))
                continue;
            previous = n;
            const unsigned word = 1 + j * 6 / 32, shift = j * 6 % 32;
            h[word] |= n << shift;
            if (shift > 26) h[word + 1] |= n >> (32 - shift);
            if (size != j * block) std::memmove(data + size, src, len);
            size += len;
        }
        const unsigned padded = (size + 15) & ~15u;
        if (padded != size) std::memset(data + size, 0, padded - size);
        return padded;
    }

    // Each compressed 4x4 has its own extent in the payload (see
    // pan_afbc_header_subblock_size). Keep unknown extents byte-for-byte
    // or replace an entire 4x4. A partial edit within one needs a decoder.
    bool expand(uint8_t* data, uint8_t* code, const Payload& payload,
                const uint8_t* dirty, unsigned w, unsigned h, bool& solid) const
    {
        const unsigned block = 16 * bytes;
        unsigned changed = 0, retained = 0;
        for (unsigned dy = 0; dy < h; ++dy) {
            for (unsigned dx = 0; dx < w; ++dx) {
                const unsigned bit = 1u << (sample(dx, dy) / 16);
                if (dirty[dy * width + dx]) changed |= bit;
                else retained |= bit;
            }
        }
        // All extents fit a staging slot. Expand from the end so that
        // a decoded subblock never clobbers an earlier one or a copy.
        for (unsigned j = 16; j-- > 0;) {
            const unsigned n = payload.code[j], bit = 1u << j;
            auto* dst = data + j * block;
            if (n != 1) {
                uint8_t unpacked[64];
                if (decode(data + payload.offset[j], n, unpacked)) {
                    std::memcpy(dst, unpacked, block);
                    continue;
                }
                if (changed & bit) {
                    if (retained & bit) return false;
                    std::memset(dst, 0, block);
                    continue;
                }
            }
            code[j] = n;
            if (n != 1) solid = false;
            if (payload.offset[j] != j * block)
                std::memmove(dst, data + payload.offset[j], n == 1 ? block : n);
        }
        return true;
    }

    // Resolve one read-only texel. AFBC-P may place raw payloads in a
    // different order from the headers. Always use the explicit offset.
    template <typename Memory>
    static bool locate(Memory& access, uint64_t limit, const uint32_t* plane,
                       const uint32_t* tex, const uint32_t* xyz, unsigned pixel_bytes,
                       unsigned channels, uint64_t& address, uint8_t* raw, bool stencil = false)
    {
        // Superblock field 0 is 16x16, 1 is 32x8. Reject other encodings.
        if ((plane[0] & ~0xfc1f0100u) != 0x6a || plane[7] != tex[1] ||
            !(tex[2] & 0x1000) || (tex[7] >> 16) || xyz[2] > tex[7]) return false;
        Afbc a;
        a.mode = plane[0] >> 26;
        // Mesa pan_afbc_decompression_mode() uses special stencil texture
        // views of S8 (R8) and D24S8 (RGBA8) storage. The AFBC ZS/S
        // descriptors cannot describe wide, split or YTR layouts.
        if (stencil) {
            if ((plane[0] & 0x30100) || (tex[3] & 0xe000)) return false;
            if (a.mode == 14) a.mode = 0;
            else if (a.mode == 15) a.mode = 10;
            else return false;
        }
        // v15 compression mode describes the memory channels independently
        // from their UNORM, integer or floating-point interpretation.
        switch (a.mode) {
        case 0:  if (pixel_bytes != 1 || channels != 1) return false; break;
        case 1:  if (pixel_bytes != 2 || channels != 1) return false; break;
        case 3:  if (pixel_bytes != 2 || channels != 2) return false; break;
        case 4:  if (pixel_bytes != 2 || channels != 3) return false; break;
        case 5: case 6: if (pixel_bytes != 2 || channels != 4) return false; break;
        case 8:  if (pixel_bytes != 4 || channels != 2) return false; break;
        case 9:  if (pixel_bytes != 3 || channels != 3) return false; break;
        case 10: case 11: if (pixel_bytes != 4 || channels != 4) return false; break;
        case 12: if (pixel_bytes != 4 || channels != 3) return false; break;
        case 17: if (pixel_bytes != 8 || channels != 4) return false; break;
        default: return false;
        }
        a.width = (plane[7] & 65535) + 1;
        a.height = (plane[7] >> 16) + 1;
        a.bytes = pixel_bytes;
        a.base = plane[2] | (uint64_t(plane[3] & 65535) << 32);
        a.stride = plane[4] & 0x7ffffff;
        a.length = plane[1] | (uint64_t(plane[3] >> 16) << 32);
        const uint64_t slice = plane[6] | (uint64_t(plane[4] >> 27) << 32);
        uint64_t headers;
        const bool tiled = plane[0] & (1u << 19);
        a.split = plane[0] & (1u << 17);
        const bool wide = plane[0] & (1u << 8);
        a.ytr = plane[0] & (1u << 16);
        if (a.ytr && channels < 3) return false;
        if (limit > (1ULL << 48)) limit = 1ULL << 48;
        if (xyz[0] >= a.width || xyz[1] >= a.height ||
            !a.layout(tiled, wide, headers) || headers != plane[5] ||
            a.base > limit || a.length > limit - a.base ||
            (tex[7] && (slice < a.body || (slice & (tiled ? 4095 : 127)))) ||
            uint64_t(tex[7]) * slice + headers > a.length)
            return false;
        if (tex[7]) {
            const uint64_t offset = xyz[2] * slice;
            a.base += offset;
            a.length = std::min(a.length - offset, slice);
        }
        const unsigned i = a.index(xyz[0] / a.block_w, xyz[1] / a.block_h);
        uint32_t h[4];
        Payload payload;
        if (!a.read_header(access, i, h, payload)) return false;
        if (h[0]) {
            const unsigned pos = a.sample(xyz[0], xyz[1]);
            const unsigned offset = payload.offset[pos / 16];
            const unsigned n = payload.code[pos / 16];
            address = a.base + h[0] + offset;
            if (n != 1) {
                uint8_t encoded[64], unpacked[64];
                if (!raw || !access(address, encoded, n, false, false) ||
                    !a.decode(encoded, n, unpacked)) return false;
                std::memcpy(raw, unpacked + (pos % 16) * a.bytes, a.bytes);
                return true;
            }
            address += (pos % 16) * a.bytes;
            return !raw || access(address, raw, a.bytes, false, false);
        }
        address = a.base + 16ULL * i + 8;
        if (raw) std::memcpy(raw, h + 2, a.bytes);
        return true;
    }

public:
    bool enabled() const { return length != 0; }

    // A compressed sample has no addressable pixel in guest memory.
    template <typename Memory>
    static bool resolve(Memory& access, uint64_t limit, const uint32_t* plane,
                        const uint32_t* tex, const uint32_t* xyz, unsigned pixel_bytes,
                        unsigned channels, uint64_t& address)
    {
        return locate(access, limit, plane, tex, xyz, pixel_bytes, channels, address, nullptr);
    }

    template <typename Memory>
    static bool read(Memory& access, uint64_t limit, const uint32_t* plane,
                     const uint32_t* tex, const uint32_t* xyz, unsigned pixel_bytes,
                     unsigned channels, uint8_t* raw)
    {
        uint64_t address;
        return raw && locate(access, limit, plane, tex, xyz, pixel_bytes, channels, address, raw);
    }

    template <typename Memory>
    static bool read_stencil(Memory& access, uint64_t limit, const uint32_t* plane,
                             const uint32_t* tex, const uint32_t* xyz, uint8_t& value)
    {
        const unsigned bytes = (plane[0] >> 26) == 15 ? 4 : 1;
        uint8_t raw[4];
        uint64_t address;
        if (!locate(access, limit, plane, tex, xyz, bytes, bytes, address, raw, true)) return false;
        value = raw[bytes - 1];
        return true;
    }

    // Sparse render target with one reserved payload slot per header.
    bool init(const uint32_t* rt, unsigned w, unsigned h, unsigned pixel_bytes)
    {
        length = 0;
        const unsigned block = (rt[1] >> 8) & 15;
        mode = (rt[2] >> 10) & 63;
        // Front-buffer operation and AFRC need other layouts.
        if ((rt[0] & 0x0300000f) || (rt[1] & (1u << 13)) || (rt[2] & ~0xfc2fu)) return false;
        const unsigned writeback = rt[1] & 0xff;
        // For packed RGBA and FP, emit SC or raw/repeated subblocks.
        // Never decode an unsupported compressed extent as linear data.
        const unsigned format = rt[0] >> 26;
        if ((rt[2] & 1) && (mode == 0 || mode == 1 || mode == 3 || mode == 8)) return false;
        if (!((mode == 0 && pixel_bytes == 1 && format == 1 && writeback == 0x81) ||
              (mode == 1 && pixel_bytes == 2 && format == 16 && writeback == 0x81) ||
              (mode == 3 && pixel_bytes == 2 && format == 1 && writeback == 0x89) ||
              (mode == 4 && pixel_bytes == 2 && format == 5 && writeback == 0xa9) ||
              (mode == 5 && pixel_bytes == 2 && format == 4 && writeback == 0xa1) ||
              (mode == 6 && pixel_bytes == 2 && format == 6 && writeback == 0xe1) ||
              (mode == 8 && pixel_bytes == 4 && format == 17 && writeback == 0x89) ||
              (mode == 10 && pixel_bytes == 4 && format == 1 && writeback == 0x99) ||
              (mode == 11 && pixel_bytes == 4 && format == 2 && writeback == 0xc1) ||
              (mode == 12 && pixel_bytes == 4 && format == 20 && writeback == 0xa1)))
            return false;
        split = rt[2] & 2;
        ytr = rt[2] & 1;
        return sparse(rt[8] | (uint64_t(rt[9]) << 32), rt[10], rt[11], block,
                      w, h, pixel_bytes, rt[2] & 4);
    }

    // Mesa pan_afbc_format maps S8, D16, packed D24 and D24S8/D32F
    // to R8, RG8, RGB8 and RGBA8. The v15 AFBC ZS/S descriptors only
    // expose 16x16 blocks with no YTR or split. The caller checks ZS format.
    bool init_zs(uint64_t address, uint32_t row_stride, uint32_t offset,
                 unsigned block, unsigned w, unsigned h, unsigned pixel_bytes)
    {
        length = 0;
        if (!pixel_bytes || pixel_bytes > 4) return false;
        constexpr unsigned byte_modes[] {0, 3, 9, 10};
        mode = byte_modes[pixel_bytes - 1];
        split = ytr = false;
        return sparse(address, row_stride, offset, block, w, h, pixel_bytes, false);
    }

    // A linear staging image in writeback channel order, with one coverage
    // byte per pixel. Only read the previous block for a partial update.
    template <typename Memory>
    bool store(Memory& access, const uint8_t* pixels, const uint8_t* dirty) const
    {
        if (!enabled() || !pixels || !dirty) return false;
        for (unsigned y = 0; y < height; y += block_h) {
            for (unsigned x = 0; x < width; x += block_w) {
                const unsigned w = std::min(block_w, width - x), h = std::min(block_h, height - y);
                unsigned covered = 0;
                for (unsigned dy = 0; dy < h; ++dy)
                    for (unsigned dx = 0; dx < w; ++dx)
                        covered += dirty[(y + dy) * width + x + dx] != 0;
                if (!covered) continue;
                const unsigned i = index(x / block_w, y / block_h);
                uint8_t data[256 * 4] {};
                uint8_t code[16];
                std::memset(code, 1, sizeof(code));
                bool solid = true;
                if (covered != w * h) {
                    uint32_t old[4];
                    Payload payload;
                    if (!read_header(access, i, old, payload)) return false;
                    if (old[0]) {
                        if (!access(base + old[0], data, payload.size, false, false) ||
                            !expand(data, code, payload, dirty + y * width + x, w, h, solid))
                            return false;
                    } else {
                        for (unsigned j = 0; j < 256; ++j)
                            std::memcpy(data + j * bytes, old + 2, bytes);
                    }
                }
                uint32_t first = 0;
                for (unsigned dy = 0; dy < h; ++dy) {
                    for (unsigned dx = 0; dx < w; ++dx) {
                        const unsigned p = (y + dy) * width + x + dx;
                        const unsigned pos = sample(dx, dy);
                        auto* dst = data + pos * bytes;
                        if (dirty[p]) std::memcpy(dst, pixels + p * bytes, bytes);
                        if (!dx && !dy && solid) std::memcpy(&first, dst, bytes);
                        else if (solid && std::memcmp(&first, dst, bytes)) solid = false;
                    }
                }
                // Publish a header only after its body is visible to readers.
                uint32_t header[4] {0, 0, first, 0};
                // PAN_SUPPORTED_MODIFIERS couples TILED with SC. The v15
                // RT descriptor exposes the tiled layout via block format
                // 13. Untiled targets need a body even for a uniform color.
                if (!solid || tile == 1) {
                    header[0] = body + i * 256 * bytes;
                    // Pad an incomplete, uniformly colored edge block
                    // with that same color before run-length encoding.
                    if (solid && (w < block_w || h < block_h))
                        for (unsigned j = 0; j < 256; ++j)
                            std::memcpy(data + j * bytes, &first, bytes);
                    if (block_w == 32 && mode == 4 &&
                        std::memcmp(data, data + 32, 15 * 32)) return false;
                    const unsigned n = pack(data, code, header);
                    if (!access(base + header[0], data, n, true, false)) return false;
                }
                if (!access(base + 16ULL * i, header, sizeof(header), true, false)) return false;
            }
        }
        return true;
    }
};

} // namespace tmex
