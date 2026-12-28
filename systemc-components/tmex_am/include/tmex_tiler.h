// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "tmex_heap.h"
#include "tmex_shader.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace tmex {

// Single-view v15 triangle lists and fans. RUN_IDVS2 snapshots the
// vertex outputs. RUN_FRAGMENT2 executes the fragment program on covered
// samples in submission order. No guest-visible synthetic buffer addresses.
struct Tiler {
    TilerHeap heap;
    uint8_t clear_color[4] {};
    bool color_cleared = false;
    float depth_clear = 1.0f;
    std::vector<float> depth;
    std::vector<uint8_t> stencil;
    SamplePattern samples;

private:
    static constexpr uint64_t limit = GraphicsState::position_va;
    static constexpr unsigned max_varying = 256;
    static constexpr unsigned max_vertices = 16384;
    static constexpr unsigned max_draws = 512;
    using Color = std::array<uint8_t, 4>;

    static uint64_t pair(const uint32_t* r)
    {
        return r[0] | (uint64_t(r[1]) << 32);
    }

    template <typename Memory>
    static bool read(Memory& access, uint64_t ptr, void* dst, size_t n)
    {
        return ptr < limit && n <= limit - ptr && access(ptr, dst, n, false, false);
    }

    struct Program {
        uint64_t code, fau, srt;
        unsigned words, regs, preload;
        fp::Ftz ftz;

        template <typename Memory>
        bool load(Memory& access, const uint32_t* r, unsigned stage)
        {
            // v15.xml Shader Program and CSF IDVS_SR. The fragment
            // register pairs immediately follow the vertex register pairs.
            srt = pair(r);
            const uint64_t uniforms = pair(r + 8), spd = pair(r + 16);
            fau = uniforms & 0xffffffffffffffULL;
            words = uniforms >> 56;
            uint64_t p[4];
            if (!spd || (spd & 31) || (fau & 7) || fau > limit || words > (limit - fau) / 8 ||
                !read(access, spd, p, sizeof(p))) return false;
            const unsigned flags = p[0], allocation = (flags >> 20) & 31;
            regs = (allocation + 1) * 8;
            preload = (p[0] >> 32) & 0xffff;
            ftz = fp::Ftz((flags >> 17) & 3);
            code = p[1];
            return (flags & ~0x01f60100u) == (8u | (stage << 4)) &&
                   ((flags >> 17) & 3) != 3 && !(regs & 15) && regs <= 128 &&
                   preload <= 255 && code && code < limit && !(code & 7) && !p[2] && !p[3];
        }

        template <typename Memory>
        bool run(Memory& transfer, size_t size, ShaderCache& cache, GraphicsState& state,
                 ShaderThread& lane) const
        {
            cache.graphics = &state;
            cache.srt = srt;
            if (cache.park) cache.start_lane();
            return run_shader(transfer, size, code, fau, words, 0, 0, 0,
                              preload, regs, 1, 1, 1, ftz, cache, cache.park ? &lane : nullptr);
        }

        // After a successful run, recognize uniform color programs without
        // speculative fetches. r2 is the only varying preload in a fully
        // covered, single-sample triangle. No interpolants, loads or branches.
        bool uniform_color(const ShaderCache& cache, unsigned cost) const
        {
            if ((preload & 4) || !cost || cost > cache.lines.size()) return false;
            for (unsigned i = 0; i < cost; ++i) {
                const auto& line = cache.lines[(code / 8 + i) % cache.lines.size()];
                if (line.pc != code + 8 * i) return false;
                if (i + 1 == cost) return line.op == v15::Op::BLEND;
                if (line.op != v15::Op::MOV_i32 && line.op != v15::Op::ATEST) return false;
            }
            return false;
        }
    };

    struct Vertex {
        // Mesa nir_lower_viewport_transform emits window x,y,z and 1/clip.w.
        float pos[4] {};
        uint8_t data[max_varying] {}, written[max_varying] {};
        int64_t x, y; // 8 subpixel bits

        template <typename Memory>
        bool execute(Memory& access, const Program& vs, ShaderCache& cache,
                     uint32_t id, unsigned varying_size, ShaderThread& lane,
                     uint8_t (&valid)[sizeof(pos)])
        {
            GraphicsState state;
            state.preload[0] = id;
            // A private pair of IDVS output buffers per invocation makes
            // the internal output index (r2) zero independently of vertex ID.
            state.shader_output = varying_size ? 5 : 1;
            if (!lane.interrupted) std::memset(valid, 0, sizeof(valid));
            auto transfer = [&](uint64_t va, void* bytes, size_t n, bool store, bool exec) {
                if (!store)
                    return va < limit && n <= limit - va && access(va, bytes, n, false, exec);
                if (exec || va < limit) return false;
                const bool generic = va >= GraphicsState::varying_va;
                const size_t offset = va - (generic ? GraphicsState::varying_va : limit);
                const size_t length = generic ? varying_size : sizeof(pos);
                if (offset > length || n > length - offset) return false;
                auto* dst = generic ? data : reinterpret_cast<uint8_t*>(pos);
                std::memcpy(dst + offset, bytes, n);
                std::memset((generic ? written : valid) + offset, 1, n);
                return true;
            };
            if (!vs.run(transfer, GraphicsState::varying_va + varying_size, cache, state, lane))
                return false;
            return lane.interrupted ||
                   (!std::memchr(valid, 0, sizeof(valid)) && !state.discarded && validate());
        }

        bool validate()
        {
            for (float c : pos)
                if (!std::isfinite(c)) return false;
            // Bound fixed-point products and reject eye-plane crossings
            // until homogeneous clipping is available.
            if (std::abs(pos[0]) >= 0x1p20f || std::abs(pos[1]) >= 0x1p20f || pos[3] <= 0)
                return false;
            x = std::llround(pos[0] * 256);
            y = std::llround(pos[1] * 256);
            return true;
        }
    };

    enum class Preload { None, Color, Depth };

    struct Stencil {
        uint16_t ops;
        uint8_t ref, compare_mask, write_mask;

        // v15 Depth/stencil: compare masked reference against stored S,
        // then merge the selected operation through the destination mask.
        bool test(uint8_t& value, bool z) const
        {
            const bool s = passes(ops & 7, ref & compare_mask, value & compare_mask);
            const unsigned op = (ops >> (!s ? 3 : !z ? 6 : 9)) & 7;
            uint8_t next = value;
            switch (op) {
            case 1: next = ref; break;
            case 2: next = 0; break;
            case 3: next = ~value; break;
            case 4: ++next; break;
            case 5: --next; break;
            case 6: if (next != 255) ++next; break;
            case 7: if (next) --next; break;
            }
            value = (value & ~write_mask) | (next & write_mask);
            return s && z;
        }
    };

    struct Draw {
        std::vector<Vertex> vertices;
        size_t heap_offset = 0;
        unsigned first_primitive = 0;

        // Functional packet format: vec4 position and Mesa's VARY_SIZE bytes.
        // Only guest data crosses DMA. Host validity masks and shader state
        // stay private, independent of the hardware's opaque polygon format.
        template <typename Memory>
        bool packets(TilerHeap& heap, Memory& access, bool store)
        {
            if (preload != Preload::None || !heap.bound()) return true;
            const size_t stride = sizeof(Vertex::pos) + varying_size;
            std::vector<uint8_t> data(vertices.size() * stride);
            if (store) heap_offset = heap.length();
            else if (!heap.read(access, heap_offset, data.data(), data.size())) return false;
            uint8_t* p = data.data();
            for (auto& v : vertices) {
                if (store) {
                    std::memcpy(p, v.pos, sizeof(v.pos));
                    std::memcpy(p + sizeof(v.pos), v.data, varying_size);
                } else {
                    std::memcpy(v.pos, p, sizeof(v.pos));
                    std::memcpy(v.data, p + sizeof(v.pos), varying_size);
                    if (!v.validate()) return false;
                }
                p += stride;
            }
            return !store || heap.append(access, data.data(), data.size());
        }
        Program fs;
        GraphicsState::Target target;
        unsigned x0, y0, x1, y1, varying_size, func;
        float minz, maxz;
        bool ccw, cull_front, cull_back, low_cull, high_cull, clamp_bounds;
        bool write_depth, load_color, fan;
        bool test_stencil = false, early_stencil = false, restore_stencil = false;
        Stencil faces[2] {};
        Preload preload = Preload::None;
        bool multisample, per_sample, alpha_to_coverage;
        uint16_t sample_mask;

        template <typename Memory>
        bool setup(Memory& access, const uint32_t* r, uint32_t flags,
                   const Draw* prepass = nullptr)
        {
            // Scissor has inclusive maxima, viewport exclusive maxima.
            x0 = std::max(r[42] & 65535, r[44] & 65535);
            y0 = std::max(r[42] >> 16, r[44] >> 16);
            x1 = std::min((r[43] & 65535) + 1, r[45] & 65535);
            y1 = std::min((r[43] >> 16) + 1, r[45] >> 16);
            std::memcpy(&minz, r + 46, 4);
            std::memcpy(&maxz, r + 47, 4);
            if (!(0 <= minz && minz <= maxz && maxz <= 1)) return false;
            ccw = r[57] & (1u << 16);
            cull_front = r[57] & (1u << 17);
            cull_back = r[57] & (1u << 18);
            multisample = r[57] & (1u << 19);
            per_sample = r[57] & (1u << 11);
            alpha_to_coverage = r[57] & (1u << 22);
            sample_mask = uint16_t(r[58]);
            varying_size = r[51];

            uint32_t z[8], blend[4];
            const uint64_t zs = pair(r + 52), desc = pair(r + 54);
            if (!zs || (zs & 31) || !read(access, zs, z, sizeof(z)) ||
                (z[0] & 15) != 7)
                return false;
            if (preload == Preload::Depth) {
                // Mesa pan_preload_emit_zs: Always, shader depth and/or
                // stencil Replace with both masks enabled, no color output.
                restore_stencil = z[0] >> 31;
                write_depth = z[4] == 0xee800000u;
                if (desc || (!write_depth && (!restore_stencil || z[4] != 0xe4800000u)) ||
                    (restore_stencil ? z[0] != 0xc24f24f7u || z[1] != UINT32_MAX :
                                       (z[0] & (1u << 30)) != 0)) return false;
                func = 7;
                return fs.load(access, r + 2, 2);
            }
            if ((desc & 63) != 1 || !read(access, desc & ~63ULL, blend, sizeof(blend)))
                return false;
            if (preload == Preload::Color) {
                // pan_preload_emit_dcd duplicates the framebuffer's ZS
                // controls in slot 0. Only slot 1 issues ZS_EMIT.
                const bool zwrite = prepass && prepass->write_depth;
                const bool swrite = prepass && prepass->restore_stencil;
                if (z[0] != (swrite ? 0xc24f24f7u : 0x024f24f7u) || z[1] != UINT32_MAX ||
                    z[2] || z[3] || z[4] != (zwrite ? 0xee800000u : 0xe4800000u) ||
                    z[5] || z[6] || z[7]) return false;
                func = 7;
            } else {
                if (z[0] & (1u << 30)) return false; // no general shader stencil export
                test_stencil = z[0] >> 31;
                early_stencil = test_stencil && !(r[57] & 0x30); // Force Early ZS update
                for (unsigned i = 0; i < 2; ++i) {
                    faces[i] = {uint16_t(z[0] >> (4 + 12 * i)), uint8_t(z[2] >> (8 * i)),
                                uint8_t(z[1] >> (16 + 8 * i)), uint8_t(z[1] >> (8 * i))};
                }
                // Fixed-function Z with no depth bias.
                const unsigned clamp = (z[4] >> 23) & 3;
                if ((z[4] & 0x16000000u) != 0x04000000u ||
                    (clamp != 1 && clamp != 2)) return false;
                clamp_bounds = clamp == 2;
                low_cull = (flags & (1u << 16)) && (z[4] & (1u << 22));
                high_cull = (flags & (1u << 17)) && (z[4] & (1u << 22));
                func = z[4] >> 29;
                write_depth = z[4] & (1u << 27);
            }

            // Only RGBA8 supports destination blending. For opaque
            // conversions require a known v15 blend memory format.
            const bool rgba8 = (blend[3] & ~(1u << 20)) == (237u << 12) ||
                               blend[3] == (187u << 12);
            if ((blend[0] & 0x300) != 0x200 ||
                (blend[2] != 0x19 && blend[2] != 0x1a) ||
                (!rgba8 && (graphics::tile_format(blend[3]) == blend[3] ||
                            blend[2] != 0x19 || (blend[0] & 1))))
                return false;
            load_color = blend[0] & 1;
            target.constant = blend[0] >> 16;
            target.equation = blend[1];
            target.blend = pair(blend + 2);
            target.format = blend[3];
            return fs.load(access, r + 2, 2);
        }
    };

    std::vector<Draw> draws;
    unsigned vertex_count = 0;

    // A cut in a fan shares the hub and the last rim vertex with the
    // next triangle. Keep their outputs, including varying validity.
    struct Fan {
        unsigned first, count, varying;
        Vertex hub, rim;
    };
    std::unique_ptr<Fan> continuation;

    // The logical stream owns the saved invocation, even when firmware
    // rebinds it to another channel. No stack pointers or DMA mappings persist.
    struct Invocation {
        ShaderThread lane {};
        unsigned remaining = 0;
        void start(ShaderCache& cache, const bool* park, unsigned budget = ShaderCache::slice_size) const
        {
            if (lane.interrupted) cache.remaining = remaining;
            if (park) cache.start_slice(park, budget);
        }
    };
    struct VertexJob : Invocation {
        Draw draw {};
        Program vs {};
        unsigned index = 0;
        uint8_t valid[sizeof(Vertex::pos)] {};
    };
    struct FragmentJob : Invocation {
        unsigned batch = 0, primitive = 0, x = 0, y = 0, sample = 0, passing = 0;
        uint64_t budget = 1u << 29;
        GraphicsState state;
        GraphicsState::Location locations[3] {};
        GraphicsState::Varying coordinates;
        std::vector<Color> colors;
        std::vector<uint16_t> dirty;
    };
    std::unique_ptr<VertexJob> vertex;
    std::unique_ptr<FragmentJob> fragment;

    // Edge equations use 8-bit subpixel offsets and the top-left convention in a
    // Y-down framebuffer. Preserve the winding and provoking vertex.
    struct Edge {
        int64_t dx, dy, x, y;
        bool inclusive;

        Edge(const Vertex& a, const Vertex& b, int sign)
            : dx(sign * (b.x - a.x)), dy(sign * (b.y - a.y)), x(a.x), y(a.y),
              inclusive(dy < 0 || (!dy && dx > 0)) {}

        int64_t eval(int64_t px, int64_t py) const { return dx * (py - y) - dy * (px - x); }
    };

    static bool passes(unsigned func, float z, float old)
    {
        const bool pass[] = {false, z < old, z == old, z <= old, z > old, z != old, z >= old, true};
        return pass[func];
    }

    template <typename Memory, typename Pixel>
    bool triangle(Memory& access, const Draw& d, unsigned id, unsigned width, unsigned height,
                  ShaderCache& cache, FragmentJob& job, Pixel& pixel)
    {
        auto v = [&](unsigned i) -> const Vertex& {
            return d.vertices[d.fan ? (i ? id + i : 0) : 3 * id + i];
        };
        const int64_t area = Edge(v(0), v(1), 1).eval(v(2).x, v(2).y);
        const bool front = (area < 0) == d.ccw;
        if (!area || (front ? d.cull_front : d.cull_back)) return true;
        if ((d.test_stencil || d.restore_stencil) && !samples.stencil) return false;
        const auto& face = d.faces[!front];
        const bool late_stencil = d.test_stencil && !d.early_stencil;
        const int sign = area < 0 ? -1 : 1;
        const Edge e[] = {{v(1), v(2), sign}, {v(2), v(0), sign}, {v(0), v(1), sign}};
        auto lo = [](int64_t x) { return unsigned(std::max<int64_t>(x, 0) / 256); };
        const unsigned x0 = std::max(d.x0, lo(std::min({v(0).x, v(1).x, v(2).x})));
        const unsigned y0 = std::max(d.y0, lo(std::min({v(0).y, v(1).y, v(2).y})));
        const unsigned x1 = std::min({width, d.x1, lo(std::max({v(0).x, v(1).x, v(2).x})) + 1});
        const unsigned y1 = std::min({height, d.y1, lo(std::max({v(0).y, v(1).y, v(2).y})) + 1});
        if (x1 <= x0 || y1 <= y0) return true;
        const uint64_t work = uint64_t(x1 - x0) * (y1 - y0) * samples.count;
        if (!job.lane.interrupted) {
            if (work > job.budget) return false;
            job.budget -= work;
        }

        auto& state = job.state;
        auto& colors = job.colors;
        auto& dirty = job.dirty;
        state.sample_mask = (1u << samples.count) - 1;
        state.sample_positions = samples.pointer;
        state.alpha_to_coverage = d.alpha_to_coverage;
        const unsigned enabled = state.sample_mask & d.sample_mask;
        if (!enabled) return true;
        state.preload[3] = !front;
        state.preload[6] = d.first_primitive + id;
        state.packet_size = d.varying_size;
        state.provoking_vertex = 2;
        auto& locations = job.locations;
        for (unsigned i = 0; i < 3; ++i)
            state.packets[i] = {v(i).data, v(i).written};
        state.locations = locations;
        state.location_count = 3;
        const bool preframe = d.preload != Preload::None;
        state.varyings = preframe ? &job.coordinates : nullptr;
        state.varying_count = preframe ? 1 : 0;
        if (preframe) {
            // Pre-frame draws have no VS. Attribute 0 is their screen-space
            // varying, fetched during setup from the frame shader's SRT.
            job.coordinates.components = 3;
            job.coordinates.format = 2;
            for (unsigned i = 0; i < 3; ++i)
                std::memcpy(job.coordinates.vertex[i], v(i).pos, sizeof(v(i).pos));
        }
        auto transfer = [&](uint64_t va, void* bytes, size_t n, bool store, bool exec) {
            return !store && va < limit && n <= limit - va && access(va, bytes, n, false, exec);
        };

        // Calculate interpolation at a specific subpixel. Depth is affine
        // in window space, while varyings use reciprocal clip W from the VS.
        const double size = double(std::abs(area));
        auto evaluate = [&](unsigned x, unsigned y, SamplePattern::Position pos,
                            bool test_edges, GraphicsState::Location& loc, float& z) {
            int64_t weights[3];
            double zsum = 0, wsum = 0;
            for (unsigned i = 0; i < 3; ++i) {
                weights[i] = e[i].eval(x * 256 + pos.x, y * 256 + pos.y);
                if (test_edges && (weights[i] < 0 || (!weights[i] && !e[i].inclusive)))
                    return false;
                zsum += double(weights[i]) * v(i).pos[2];
                wsum += double(weights[i]) * v(i).pos[3];
            }
            if (wsum == 0) return false;
            z = float(zsum / size);
            if (test_edges && ((d.low_cull && z < d.minz) || (d.high_cull && z > d.maxz)))
                return false;
            z = d.clamp_bounds ? std::clamp(z, d.minz, d.maxz) : std::clamp(z, 0.f, 1.f);
            for (unsigned i = 0; i < 3; ++i)
                loc.weight[i] = float(double(weights[i]) * v(i).pos[3] / wsum);
            loc.special_mask = 0xc;
            loc.special[2][0] = fp::bits(float(wsum / size));
            loc.special[3][0] = fp::bits(z);
            return true;
        };

        GraphicsState::Location sample_loc[16] {};
        float z[16];
        bool check_uniform = samples.count == 1 && !d.load_color && !d.alpha_to_coverage;
        unsigned uniform_cost = 0;
        for (unsigned y = job.lane.interrupted ? job.y : y0; y < y1; ++y) {
            for (unsigned x = job.lane.interrupted ? job.x : x0; x < x1; ++x) {
                const size_t p = y * width + x;
                const size_t base = p * samples.count;
                unsigned covered = 0, passing = 0, centroid = 0;
                for (unsigned s = 0; s < samples.count; ++s) {
                    const unsigned bit = 1u << s;
                    const auto pos = d.multisample ? samples.positions[s] : SamplePattern::center;
                    if (!(enabled & bit) || !evaluate(x, y, pos, true, sample_loc[s], z[s]))
                        continue;
                    z[s] = samples.depth_value(z[s]);
                    if (!covered) centroid = s;
                    covered |= bit;
                    // Early updates belong to the original invocation. A
                    // resumed pixel must never increment stencil twice.
                    if (job.lane.interrupted) continue;
                    const bool zpass = passes(d.func, z[s], depth[base + s]);
                    if (d.early_stencil) {
                        if (!face.test(stencil[base + s], zpass)) continue;
                        if (d.write_depth) depth[base + s] = z[s];
                    } else if (!late_stencil && !zpass) continue;
                    passing |= bit;
                }
                // Previous samples may already have updated depth for this pixel.
                if (job.lane.interrupted) passing = job.passing;
                if (!passing) continue;
                // A centroid must lie inside the covered part of the pixel.
                // Use one participating sample, independent of depth rejection.
                locations[1] = sample_loc[centroid];
                locations[1].mode = 1;
                locations[1].selector = centroid << 24;
                if (samples.count == 1) locations[0] = sample_loc[0];
                else if (!d.per_sample) {
                    float center_z;
                    if (!evaluate(x, y, SamplePattern::center, false, locations[0], center_z))
                        return false;
                }
                state.preload[2] = x | (y << 16);
                // FS memory writes are forbidden. Replaying pixel-frequency
                // shading with identical inputs lets each sample blend with
                // its own destination. Sample-frequency shading uses its ID.
                for (unsigned s = job.lane.interrupted ? job.sample : 0; s < samples.count; ++s) {
                    const unsigned bit = 1u << s;
                    if (!(passing & bit)) continue;
                    if (d.per_sample) locations[0] = sample_loc[s];
                    const unsigned id = d.per_sample ? s : 0;
                    locations[2] = d.per_sample ? sample_loc[s] : locations[0];
                    locations[2].mode = 2;
                    locations[2].selector = id << 16;
                    state.preload[0] = (centroid << 24) | (id << 16) |
                                       (d.per_sample ? bit : passing);
                    state.preload[1] = d.per_sample ? bit : covered;
                    state.sample_bit = bit;
                    state.alpha_threshold = (s + 0.5f) / samples.count;
                    auto& target = state.target[0];
                    if (uniform_cost && cache.remaining - cache.slice_end >= uniform_cost &&
                        !(cache.park && *cache.park)) {
                        // Charge every invocation and fall back to the interpreter
                        // when a slice ends part way through the next pixel.
                        cache.remaining -= uniform_cost;
                    } else {
                        const unsigned before = cache.remaining;
                        const bool resumed = job.lane.interrupted;
                        if (!resumed) {
                            state.saved = nullptr;
                            state.discarded = state.color_written = state.color_masked = false;
                            state.depth_write = d.preload == Preload::Depth && d.write_depth;
                            state.stencil_replace = d.restore_stencil;
                            state.depth_written = state.stencil_written = false;
                            target = d.target;
                            if (d.load_color) std::memcpy(target.color, colors[base + s].data(), 4);
                        }
                        if (!d.fs.run(transfer, limit, cache, state, job.lane)) return false;
                        if (job.lane.interrupted) {
                            job.x = x;
                            job.y = y;
                            job.sample = s;
                            job.passing = passing;
                            return true;
                        }
                        if (check_uniform && !resumed) {
                            check_uniform = false;
                            if (state.color_written && !state.discarded &&
                                d.fs.uniform_color(cache, before - cache.remaining))
                                uniform_cost = before - cache.remaining;
                        }
                    }
                    if (state.discarded || (state.color_masked && !state.color_written)) {
                        if (preframe) return false;
                        continue;
                    }
                    if (d.preload == Preload::Depth) {
                        // Only a completed ZS_EMIT may restore a sample.
                        if (state.depth_written != d.write_depth ||
                            state.stencil_written != d.restore_stencil || state.color_written ||
                            !(state.depth >= 0.f && state.depth <= 1.f)) return false;
                        if (d.write_depth) depth[base + s] = samples.depth_value(state.depth);
                        if (d.restore_stencil) stencil[base + s] = state.stencil;
                        continue;
                    }
                    if (!state.color_written) return false;
                    if (late_stencil &&
                        !face.test(stencil[base + s], passes(d.func, z[s], depth[base + s])))
                        continue;
                    if (d.write_depth && !d.early_stencil) depth[base + s] = z[s];
                    if (!colors.empty()) std::memcpy(colors[base + s].data(), target.color, 4);
                    if (preframe) continue; // clean tile load, never a writeback by itself
                    if (samples.count > 1) {
                        dirty[p] |= bit;
                    } else {
                        target.format = samples.color_format;
                        if (!pixel(x, y, target)) return false;
                    }
                }
            }
        }
        return true;
    }

    // Mesa pan_preload_emit_pre_frame_dcd(). Each frame shader has a
    // v15 DRAW descriptor and its own screen-space rectangle and resources.
    template <typename Memory>
    bool preload_draw(Memory& access, const uint32_t* frame, Draw& d, bool zs,
                      const Draw* prepass = nullptr)
    {
        uint32_t dcd[32] {};
        const uint64_t address = pair(frame + 46);
        // Force-late ZS or force-early RT0. Both are clean writes and
        // evaluate per sample iff the attachment is multisampled.
        const unsigned ms = samples.count > 1 ? (1u << 19) | (1u << 11) : 0;
        if (!address || (address & 63) || address >= limit ||
            !read(access, address + (zs ? sizeof(dcd) : 0), dcd, sizeof(dcd)) ||
            dcd[0] != (ms | (zs ? 0x23eu : 0x203u)) || dcd[1] != (zs ? 0xffffu : 0x1ffffu) ||
            (dcd[24] & 63) != 4 ||
            dcd[30] || dcd[31]) return false;
        for (unsigned i = 2; i < 24; ++i)
            if ((i < 10 || i >= 14) && dcd[i]) return false;

        // Share the state checks used for ordinary fragment programs.
        uint32_t r[60] {};
        const unsigned width = (frame[30] & 65535) + 1, height = (frame[30] >> 16) + 1;
        r[42] = frame[28];
        r[43] = frame[29];
        r[45] = (height << 16) | width;
        r[47] = fp::bits(1.f);
        std::copy_n(dcd + 10, 4, r + 52); // depth/stencil and blend
        std::copy_n(dcd, 2, r + 57);
        std::copy_n(dcd + 24, 2, r + 2); // SRT
        std::copy_n(dcd + 26, 2, r + 18); // SPD
        d.preload = zs ? Preload::Depth : Preload::Color;
        if (!d.setup(access, r, 0, prepass) || d.func != 7 || d.load_color ||
            (d.write_depth || d.restore_stencil) != zs) return false;
        d.fan = true;
        d.vertices.resize(4);
        // The uploaded strip is TL, TR, BL, BR. Reorder to a fan while
        // retaining the uploaded coordinates for LD_VAR interpolation.
        constexpr unsigned fan[] = {0, 1, 3, 2};
        for (unsigned i = 0; i < 4; ++i) {
            auto& v = d.vertices[fan[i]];
            uint32_t coords[4] {};
            if (!graphics::attribute(access, limit, d.fs.srt, 0, i, 0, false, 2, 4, 4,
                                     d.fs.ftz, coords)) return false;
            std::memcpy(v.pos, coords, sizeof(coords));
            if (!v.validate() || v.pos[0] != float(i & 1 ? width : 0) ||
                v.pos[1] != float(i & 2 ? height : 0) || v.pos[2] != 0.f || v.pos[3] != 1.f)
                return false;
        }
        return true;
    }

public:
    bool paused() const { return vertex || fragment; }

    // Only the interrupted fan survives a partial fragment job. The next
    // framebuffer may have its own clear, depth and sample state.
    std::unique_ptr<Tiler> next_pass()
    {
        auto next = std::make_unique<Tiler>();
        next->continuation = std::move(continuation);
        return next;
    }

    template <typename Memory>
    bool preload_frame(Memory& access, const uint32_t* frame)
    {
        const unsigned mode = frame[32] & 0x1ff;
        const bool color = (mode & 7) == 2, zs = (mode >> 3) == 5;
        // Validate both slots before changing the draw list. Execute the
        // ZS prepass first, then the intersecting color load and geometry.
        Draw depth_draw {}, color_draw {};
        if (paused() || !mode || mode != ((color ? 2u : 0u) | (zs ? 5u << 3 : 0u)) ||
            (zs && !preload_draw(access, frame, depth_draw, true)) ||
            (color && !preload_draw(access, frame, color_draw, false, zs ? &depth_draw : nullptr)))
            return false;
        if (color && !draws.empty()) draws.insert(draws.begin(), std::move(color_draw));
        if (zs) draws.insert(draws.begin(), std::move(depth_draw));
        return true;
    }

    template <typename Memory>
    TilerHeap::Result reserve(Memory& access, const uint32_t* r, uint64_t supplied,
                              unsigned first = 0)
    {
        if (first > r[33] || r[33] > max_vertices - vertex_count || r[51] > max_varying ||
            draws.size() >= max_draws)
            return TilerHeap::Result::Fault;
        if (continuation && (first != continuation->first || r[33] != continuation->count ||
                             r[51] != continuation->varying || !(r[58] & 0xffff)))
            return TilerHeap::Result::Fault;
        const size_t count = r[33] >= 3 && (r[58] & 0xffff)
                             ? r[33] - first + (continuation ? 2 : 0) : 0;
        return heap.reserve(access, pair(r + 40), count * (sizeof(Vertex::pos) + r[51]), supplied);
    }

    template <typename Memory>
    bool split(Memory& access, const uint32_t* r, uint64_t word, unsigned& prefix)
    {
        const unsigned mode = (uint32_t(word) | r[56]) & ~0x478300u;
        if (mode != 12 && (mode != 8 || r[33] % 3)) return false;
        const unsigned step = mode == 12 ? 1 : 3;
        unsigned groups;
        if (!heap.split(access, step * (sizeof(Vertex::pos) + r[51]), groups)) return false;
        // Prefix counts newly shaded vertices. Reserve room for both
        // carried vertices in the new heap before accepting another one.
        prefix = groups * step;
        if (prefix < 3) {
            prefix = 0;
            return heap.length() != 0;
        }
        if (continuation) prefix -= 2;
        return true;
    }

    template <typename Memory>
    bool draw(Memory& access, const uint32_t* r, uint64_t word, const bool* park = nullptr,
              unsigned first = 0, unsigned prefix = 0)
    {
        // Gallium pan_csf.c submits RUN_IDVS2 with malloc and early vertex
        // shading. No instancing, primitive restart, OQ, VRS or MRT here.
        const unsigned flags = uint32_t(word) | r[56];
        const unsigned type = (flags >> 8) & 7;
        const unsigned count = prefix ? prefix : r[33] - first;
        const unsigned mode = flags & ~0x478300u;
        const bool fan = mode == 12;
        const unsigned shared = continuation ? 2 : 0;
        if ((word >> 32) != 0x0c000002 || (!fan && mode != 8) || type > 3 ||
            r[32] || r[34] != 1 || r[37] || r[51] > max_varying || (r[57] & 0x0320c000u) ||
            (r[58] >> 16) != 1 || r[59] || r[33] > max_vertices - vertex_count ||
            first > r[33] || count > r[33] - first || (prefix && count == r[33] - first) ||
            (continuation && (!fan || first != continuation->first)) ||
            (fan && first && !continuation) || ((first || prefix) && count + shared < 3) ||
            (!fan && count % 3) || draws.size() >= max_draws) return false;
        if (count + shared < 3 || !(r[58] & 0xffff)) return true;

        const unsigned stride = type ? 1u << (type - 1) : 0;
        const uint64_t indices = pair(r + 48);
        if (stride && (!indices || (indices & (stride - 1)) || indices > limit ||
                       r[50] > limit - indices || uint64_t(r[35]) + r[33] > r[50] / stride))
            return false;
        auto job = vertex ? std::move(vertex) : std::make_unique<VertexJob>();
        auto& d = job->draw;
        if (job->lane.interrupted) {
            if (!park || d.vertices.size() != count + shared || job->index >= count) return false;
        } else {
            d.fan = fan;
            d.first_primitive = fan ? first - shared : first / 3;
            if (!d.setup(access, r, flags) || !job->vs.load(access, r, 3)) return false;
            d.vertices.resize(count + shared);
            if (continuation) {
                d.vertices[0] = continuation->hub;
                d.vertices[1] = continuation->rim;
            }
        }
        auto cache = std::make_unique<ShaderCache>();
        job->start(*cache, park);
        for (unsigned i = job->index; i < count; ++i) {
            uint32_t id = stride ? 0 : first + i;
            if (!job->lane.interrupted && stride &&
                !read(access, indices + (uint64_t(r[35]) + first + i) * stride, &id, stride))
                return false;
            if (!d.vertices[i + shared].execute(access, job->vs, *cache, id + r[36],
                                                d.varying_size, job->lane, job->valid))
                return false;
            if (job->lane.interrupted) {
                job->index = i;
                job->remaining = cache->remaining;
                vertex = std::move(job);
                return false;
            }
        }
        if (!d.packets(heap, access, true)) return false;
        if (fan && prefix)
            continuation = std::make_unique<Fan>(Fan{first + count, r[33], r[51],
                                                     d.vertices.front(), d.vertices.back()});
        else continuation.reset();
        draws.push_back(std::move(d));
        vertex_count += count + shared;
        return true;
    }

    template <typename Memory, typename Pixel>
    bool rasterize(Memory& access, unsigned width, unsigned height, Pixel& pixel,
                   const bool* park = nullptr)
    {
        if (!width || !height || width > 8192 || height > 8192 ||
            !samples.count || samples.count > 16 || (samples.count & (samples.count - 1)) ||
            width * height > (1u << 24) / samples.count ||
            !std::isfinite(depth_clear)) return false;
        if (draws.empty()) {
            depth.clear();
            stencil.clear();
            return true;
        }

        // Destination blending needs a clear or an executed color preload.
        // Preserve all earlier writes across draws in this fragment job.
        auto job = fragment ? std::move(fragment) : std::make_unique<FragmentJob>();
        auto& colors = job->colors;
        auto& dirty = job->dirty;
        const size_t entries = width * height * samples.count;
        const bool load = std::any_of(draws.begin(), draws.end(),
                                      [](const Draw& d) { return d.load_color; });
        const size_t slot = draws.front().preload == Preload::Depth ? 1 : 0;
        if (load && !color_cleared &&
            (slot == draws.size() || draws[slot].preload != Preload::Color)) return false;
        if (job->lane.interrupted) {
            if (!park || depth.size() != entries || job->batch >= draws.size() ||
                stencil.size() != (samples.stencil ? entries : 0)) return false;
        } else {
            if (samples.count > 1 || load) {
                Color clear;
                std::memcpy(clear.data(), clear_color, 4);
                colors.assign(entries, clear);
            }
            if (samples.count > 1) dirty.resize(width * height);
            depth.assign(entries, samples.depth_value(depth_clear));
            stencil.assign(samples.stencil ? entries : 0, samples.stencil_clear);
        }
        unsigned slice = ShaderCache::slice_size;
        for (unsigned batch = job->batch; batch < draws.size(); ++batch) {
            Draw& d = draws[batch];
            if (d.preload != Preload::Depth &&
                graphics::tile_format(d.target.format) != samples.color_format) return false;
            if (!job->lane.interrupted && !d.packets(heap, access, false)) return false;
            auto cache = std::make_unique<ShaderCache>();
            job->start(*cache, park, slice);
            const size_t triangles = d.fan ? d.vertices.size() - 2 : d.vertices.size() / 3;
            for (unsigned i = job->lane.interrupted ? job->primitive : 0; i < triangles; ++i) {
                if (!triangle(access, d, i, width, height, *cache, *job, pixel))
                    return false;
                if (job->lane.interrupted) {
                    job->batch = batch;
                    job->primitive = i;
                    job->remaining = cache->remaining;
                    fragment = std::move(job);
                    return false;
                }
            }
            // A change of shader invalidates the caches, not the time slice.
            slice = cache->remaining - cache->slice_end;
        }
        // Resolve once, after the last draw. Covered samples from earlier
        // primitives and untouched clear samples participate in the average.
        GraphicsState::Target out;
        out.format = samples.color_format;
        for (size_t p = 0; p < dirty.size(); ++p) {
            if (!dirty[p]) continue;
            const auto* src = colors.data() + p * samples.count;
            if (samples.layered) {
                for (unsigned s = 0; s < samples.count; ++s) {
                    if (!(dirty[p] & (1u << s))) continue;
                    out.sample = s;
                    std::memcpy(out.color, src[s].data(), 4);
                    if (!pixel(p % width, p / width, out)) return false;
                }
            } else {
                // An incomplete pixel with no clear needs a preload shader.
                if (!color_cleared && dirty[p] != (1u << samples.count) - 1) return false;
                if (out.format == (187u << 12)) {
                    for (unsigned c = 0; c < 4; ++c) {
                        unsigned sum = 0;
                        for (unsigned s = 0; s < samples.count; ++s) sum += src[s][c];
                        out.color[c] = (sum + samples.count / 2) / samples.count;
                    }
                } else {
                    // Averaging the bytes of a floating or packed texel
                    // corrupts it. Convert each sample independently.
                    image::Pixel view {};
                    if (!view.decode(out.format) || view.bytes > sizeof(Color)) return false;
                    float sum[4] {};
                    uint32_t v[4];
                    for (unsigned s = 0; s < samples.count; ++s) {
                        Color sample = src[s];
                        if (!view.convert(sample.data(), v, false)) return false;
                        for (unsigned c = 0; c < view.channels; ++c) {
                            float value;
                            std::memcpy(&value, v + c, 4);
                            sum[c] += value;
                        }
                    }
                    for (unsigned c = 0; c < view.channels; ++c) v[c] = fp::bits(sum[c] / samples.count);
                    if (!view.convert(out.color, v, true)) return false;
                }
                if (!pixel(p % width, p / width, out)) return false;
            }
        }
        draws.clear();
        vertex_count = 0;
        return true;
    }
};

} // namespace tmex
