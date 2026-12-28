// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>
#include "tmex_shader.h"
#include "tmex_mmu.h"

namespace tmex {
// QBox submission aperture. The stream and descriptors use Panfrost genxml/v15.xml.
struct Compute {
    enum Status : uint32_t { DONE = 1, BAD_STREAM = 2, BAD_SHADER = 4, NO_WINDOW = 8, MMU_FAULT = 16, PAUSED = 32 };
    struct Continuation {
        unsigned next = 0, remaining = 0;
        ClockSample clock;
        std::array<uint64_t, 14> inputs {};
        std::vector<ShaderThread> threads;
        unsigned lane = 0;
        bool active() const { return next != 0 || !threads.empty(); }
    };

    static constexpr unsigned SIZE = 65536;
    static constexpr unsigned MAX_THREADS = 2048;
    std::array<uint8_t, SIZE> memory {};
    Mmu mmu;
    uint32_t base = 0, count = 0, status = 0, mask = 0;

    void reset()
    {
        mmu = {};
        memory.fill(0);
        base = count = status = mask = 0;
    }

    template <typename Memory>
    static Status dispatch(Memory& access, const uint32_t* sr, uint64_t limit,
                           unsigned max_invocations = 1u << 23, unsigned selectors = 0, ClockSample clock = {},
                           Continuation* resume = nullptr, const bool* park = nullptr)
    {
        // Consume once. A fault or cancellation must never leave a resumable cursor.
        auto saved = resume ? std::exchange(*resume, {}) : Continuation {};
        // Mesa pandecode_run_compute[_indirect]: four pairs per descriptor kind.
        if (sr[32] || (sr[33] & (1u << 30)) || sr[34] || sr[35] || sr[36]) return BAD_STREAM;
        const unsigned wx = (sr[33] & 1023) + 1, wy = ((sr[33] >> 10) & 1023) + 1;
        const unsigned wz = ((sr[33] >> 20) & 1023) + 1;
        const unsigned lanes = wx * wy * wz;
        // Rusticl can tile a multidimensional grid up to the kernel's thread limit.
        if (wx > 256 || wy > 256 || wz > 256 || lanes > MAX_THREADS ||
            !sr[37] || !sr[38] || !sr[39] ||
            sr[37] > max_invocations / wx || sr[38] > max_invocations / wy || sr[39] > max_invocations / wz) return BAD_STREAM;
        const unsigned nx = sr[37] * wx, ny = sr[38] * wy, nz = sr[39] * wz;
        if (ny > max_invocations / nx || nz > max_invocations / (nx * ny)) return BAD_STREAM;

        auto descriptor = [&](unsigned base, unsigned shift) {
            const unsigned reg = base + 2 * ((selectors >> shift) & 3);
            return (uint64_t(sr[reg + 1]) << 32) | sr[reg];
        };
        const uint64_t shader = descriptor(16, 2), uniforms = descriptor(8, 6);
        const uint64_t spd = shader & ~31ULL;
        const uint64_t fau = uniforms & 0xffffffffffffffULL;
        const unsigned words = uniforms >> 56;
        if (limit < 32 || spd > limit - 32 || (fau & 7) || fau > limit ||
            words > (limit - fau) / 8)
            return BAD_STREAM;
        uint64_t program[4];
        if (!access(spd, program, sizeof(program), false, false)) return MMU_FAULT;
        const uint64_t desc = program[0];
        const unsigned preload = (desc >> 32) & 0xffff;
        // Panfrost supplies a plain SPD address. A packed pointer may
        // additionally specify the same allocation in its low five bits.
        const unsigned allocation = (desc >> 20) & 31;
        const unsigned regs = (allocation + 1) * 8;
        const unsigned ftz = (desc >> 17) & 3;
        if (ftz == 3 || (uint32_t(desc) & ~(3u << 17)) != (0x18u | (allocation << 20)) ||
            ((shader & 31) && (shader & 31) != allocation) ||
            regs > 128 || (regs & 15) || preload > 255 || program[2] || program[3]) return BAD_STREAM;
        const uint64_t code = program[1];
        ShaderCache cache;
        // Rusticl 3D indexing takes about 120 instructions per item. Keep
        // the original dispatch ceiling even for an 8192 x 8192 image.
        const auto budget = std::min<uint64_t>(128ULL * nx * ny * nz, 1u << 30);
        cache.remaining = std::max(cache.remaining, unsigned(budget));
        cache.clock = saved.active() ? saved.clock : clock;
        cache.srt = descriptor(0, 0);
        const uint64_t local = descriptor(24, 4);
        uint64_t storage[4] {};
        if (local) {
            if ((local & 63) || local > limit - sizeof(storage)) return BAD_STREAM;
            if (!access(local, storage, sizeof(storage), false, false)) return MMU_FAULT;
            const unsigned wls = storage[0] >> 32;
            if (storage[3] || (uint32_t(storage[0]) & ~31u) || (wls & ~0x1f1fu)) return BAD_STREAM;
            if ((wls & 31) != 31) {
                const unsigned scale = wls >> 8;
                cache.wls = storage[2];
                if (scale < 8 || !cache.wls || (cache.wls & 4095) || cache.wls >= limit) return BAD_STREAM;
                const uint64_t bytes = 1ULL << (scale - 1);
                if (bytes > limit - cache.wls || bytes > (1ULL << 32) - uint32_t(cache.wls)) return BAD_STREAM;
            } else if (storage[2] || wls != 31) return BAD_STREAM;
            if (storage[1]) {
                if ((storage[1] >> 48) != 0x1000) return BAD_STREAM;
                cache.tls = (storage[1] & 0xffffffffffffULL) << 8;
                cache.stack_size = 16ULL << (storage[0] & 31);
                if (!cache.tls || (cache.tls & 4095) || cache.tls > limit ||
                    lanes * cache.stack_size > limit - cache.tls) return BAD_STREAM;
            } else if (storage[0] & 31) return BAD_STREAM;
        }

        // Re-fetch through the current address space, retaining no translations across a yield.
        const std::array<uint64_t, 14> inputs {shader, uniforms, local, cache.srt, selectors, desc, code,
                                               storage[0], storage[1], storage[2], sr[33], nx, ny, nz};
        const unsigned groups = sr[37] * sr[38] * sr[39];
        if (saved.active()) {
            if (saved.inputs != inputs || saved.next >= groups) return BAD_STREAM;
            if (!saved.threads.empty() && (saved.threads.size() != lanes || saved.lane >= lanes ||
                !saved.threads[saved.lane].interrupted)) return BAD_STREAM;
            cache.remaining = saved.remaining;
        }

        // Keep both work and instruction bounds. A single busy lane must not
        // starve a stream that can satisfy its wait.
        if (resume) cache.start_slice(park);
        const unsigned end = resume ? saved.next + std::min(groups - saved.next, 4096u / lanes) : groups;
        auto threads = std::move(saved.threads);
        unsigned first = threads.empty() ? 0 : saved.lane;
        threads.resize(lanes);
        for (unsigned group = saved.next; group < end; ++group) {
            const unsigned row = group / sr[37];
            const unsigned x = (group % sr[37]) * wx, y = (row % sr[38]) * wy, z = (row / sr[38]) * wz;
            do {
                for (unsigned base = first & ~15u; base < lanes; base += 16) {
                    auto* warp = threads.data() + base;
                    const unsigned n = std::min(16u, lanes - base);
                    for (;;) {
                        for (unsigned j = first % 16; j < n; ++j) {
                            const unsigned i = base + j;
                            if (resume) cache.start_lane();
                            if (!run_shader(access, limit, code, fau, words,
                                            x + i % wx, y + i / wx % wy, z + i / (wx * wy),
                                            preload, regs, wx, wy, wz, fp::Ftz(ftz),
                                            cache, &warp[j])) return BAD_SHADER;
                            if (warp[j].interrupted) {
                                if (!resume) return BAD_SHADER;
                                *resume = {group, cache.remaining, cache.clock, inputs, std::move(threads), i};
                                return PAUSED;
                            }
                            if (warp[j].resume != warp->resume || warp[j].collective != warp->collective)
                                return BAD_SHADER;
                        }
                        first = 0;
                        if (!warp->collective) break;
                        ShaderThread::exchange(warp, n);
                    }
                    if (base && threads[base - 1].resume != warp->resume) return BAD_SHADER;
                }
            } while (threads.back().resume);
        }
        if (end < groups) {
            *resume = {end, cache.remaining, cache.clock, inputs, {}};
            return PAUSED;
        }
        return DONE;
    }

    template <typename Bus>
    Status execute(Bus& bus)
    {
        mmu.fault = 0;
        mmu.fault_va = 0;
        auto access = [&](uint64_t va, void* data, size_t len, bool write, bool execute) {
            if (mmu.ttbr)
                return mmu.transfer(bus, va, static_cast<uint8_t*>(data), len, write, execute);
            if (va >= SIZE || len > SIZE - va) return false;
            if (write) std::memcpy(memory.data() + va, data, len);
            else std::memcpy(data, memory.data() + va, len);
            return true;
        };
        // One direct dispatch per doorbell. No indirect jumps or unbounded work.
        if (!count || count > 256 || (base & 7) || base > SIZE - count * 8)
            return BAD_STREAM;
        std::array<uint32_t, 40> sr {};
        for (unsigned i = 0; i < count; ++i) {
            uint64_t word;
            if (!access(base + 8 * i, &word, 8, false, false)) return MMU_FAULT;
            const unsigned dest = (word >> 48) & 255;
            switch (word >> 56) {
            case 0: // NOP
                if (word) return BAD_STREAM;
                break;
            case 1: // MOVE48
                if (dest >= sr.size() || (dest & 1)) return BAD_STREAM;
                sr[dest] = uint32_t(word);
                sr[dest + 1] = (word >> 32) & 0xffff;
                break;
            case 2: // MOVE32
                if (dest >= sr.size() || (word & 0xffff00000000ULL)) return BAD_STREAM;
                sr[dest] = uint32_t(word);
                break;
            case 4: { // RUN_COMPUTE, task axis X, descriptor set 0
                if (i + 1 != count || word != 0x0400000000000001ULL ||
                    sr[0] || sr[1] || sr[24] || sr[25] || sr[33]) return BAD_STREAM;
                Status result = dispatch(access, sr.data(), SIZE, 4096);
                return mmu.fault ? MMU_FAULT : result;
            }
            default: return BAD_STREAM;
            }
        }
        return BAD_STREAM;
    }
};
} // namespace tmex
