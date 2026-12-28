// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "tmex_csf.h"
#include "tmex_channel.h"
#include "tmex_framebuffer.h"
#include "tmex_tiler.h"
#include <algorithm>
#include <cstdio>
#include <memory>

namespace tmex {

// Functional AM interface from panthor/am/panthor_fw_iface.h. This runs the
// public queue protocol in QBox, not the instructions of Arm's MCU binary.
class Scheduler {
    static constexpr uint32_t SHARED = 0x04000000;
    static constexpr uint32_t GLOBAL = 1u << 31, LOAD_AS = 1u << 26, SYNC = 1u << 28;
    static constexpr uint32_t CS_FATAL = 1u << 30;
    uint32_t in = 0, out = 0, user = 0, groups = 0, streams = 0;
    struct Array {
        uint32_t va, reserved, size, stride;
        uint64_t at(unsigned id) const { return va + uint64_t(id) * stride; }
    } inputs {}, outputs {}, inserts {}, extracts {}, contexts {};
    struct Progress {
        uint64_t pc;
        bool signalled = false;
        bool grow = false, denied = false;
    };
    struct Frame {
        uint64_t addr, pos, end, mask, start;
    };
    static constexpr unsigned nregs = Channel::reg_count;
    struct Execution {
        uint32_t regs[nregs] {};
        Frame stack[6] {}; // Kernel, four nested CALLs, one OOM handler.
        unsigned handler_depth = 0, interrupted_count = 0;
        uint64_t interrupted_idvs = 0;
        unsigned first_vertex = 0, vertex_prefix = 0;
        unsigned depth = 0, budget = 8192, dispatches = 0;
        bool graphics = false;
        HeapGrowth growth;
        uint32_t condition = 0;
        uint64_t offset = 0, target = 0;
        unsigned as = 0, ctx = 0;
        uint64_t dispatch_word = 0;
        Compute::Continuation compute;
        std::unique_ptr<Framebuffer::Frame> frame;
    };
    enum class Pass { Idle, Drawing, Tiled, Ready, Rendered };
    struct Stream {
        // Panthor reserves the final four SRs for the kernel job wrapper.
        std::array<uint32_t, nregs - 4> user_regs {};
        Pass pass = Pass::Idle;
        std::unique_ptr<Tiler> tiler;
        std::unique_ptr<Execution> wait;
        uint64_t heap = 0, handler = 0;
        uint32_t completed = 0;
        bool faulted = false;
        uint32_t handler_bytes = 0, resources = 0;
        uint8_t slot[3] {}, stream_mask = 0xff, wait_mask = 0;

        bool runnable() const
        {
            return wait && (wait->compute.active() || (tiler && tiler->paused()));
        }
    };
    std::array<std::array<Stream, 8>, 15> queues {};
    std::array<unsigned, 15> ctx_ids {}, jasids {};
    std::array<uint64_t, 15> epochs {};
    uint64_t active = 0, wake = 0;
    uint32_t cores = 0;
    unsigned warnings = 0;
    ClockSample clock;

    // prepare_job_instrs() wraps the user stream in CALL and SYNC_ADD64.
    // Preserve nested CALLs and execution limits while blocked on a sync object.
    template <typename Memory>
    bool run(Memory& mem, Stream& queue, unsigned group, unsigned as, unsigned ctx, uint64_t base, uint32_t size,
             uint64_t& extract, uint64_t insert, Progress& progress, Channel* channel = nullptr)
    {
        if (!size || base > (1ULL << 48) - size || (size & (size - 1)) || ((base | extract | insert) & 7) ||
            insert < extract || insert - extract > size) return false;
        Execution fresh;
        fresh.as = as;
        fresh.ctx = ctx;
        auto saved = std::move(queue.wait);
        auto& state = saved ? *saved : fresh;
        auto& root = state.stack[0];
        if (saved) {
            if (channel && (state.as != as || state.ctx != ctx)) return false;
            if (root.addr != base || root.mask != size - 1 || root.start != extract || root.end > insert)
                return false;
            root.end = insert;
        } else {
            root = {base, extract, insert, size - 1, extract};
            std::copy(queue.user_regs.begin(), queue.user_regs.end(), state.regs);
        }
        auto& r = state.regs;
        auto pair = [&](unsigned reg) { return r[reg] | (uint64_t(r[reg + 1]) << 32); };
        auto put_pair = [&](unsigned reg, uint64_t value) {
            r[reg] = value;
            r[reg + 1] = value >> 32;
        };
        auto& depth = state.depth;
        // A broken handler is an unhandled tiler OOM. Clear this marker
        // when saving a parked stream, and after a successful return.
        progress.denied = state.interrupted_idvs != 0;
        const unsigned stream = channel ? channel->stream : 0;
        auto parked = [&]() {
            return channel && (channel->command != 2 || channel->stream != stream || channel->irq);
        };
        bool park = false;
        auto access = [&](uint64_t va, void* data, size_t len, bool store, bool exec) {
            const bool ok = mem(as, va, data, len, store, exec);
            // SystemC can schedule the MCU during a DMA operation.
            if (parked()) park = true;
            return ok;
        };
        auto save = [&]() {
            progress.denied = false;
            queue.wait = saved ? std::move(saved) : std::make_unique<Execution>(std::move(state));
            return true;
        };
        for (;;) {
            if (parked()) return save();
            auto& [addr, pos, end, mask, start] = state.stack[depth];
            if (pos == end) {
                if (!depth) {
                    if (channel) {
                        std::copy_n(r, channel->regs.size(), channel->regs.begin());
                        channel->linear = {};
                    }
                    std::copy_n(r, queue.user_regs.size(), queue.user_regs.begin());
                    extract = pos;
                    return true;
                }
                if (depth == state.handler_depth) {
                    // The handler itself must run a partial fragment, recycle
                    // its chunks without advancing FRAG_END, and restore SRs.
                    if (queue.pass != Pass::Rendered || !queue.tiler || r[33] != state.interrupted_count ||
                        !queue.tiler->heap.complete() ||
                        queue.tiler->heap.tiler_context() != pair(40)) return false;
                    auto next = queue.tiler->next_pass();
                    if (!next->heap.begin(access, queue.heap)) return false;
                    queue.tiler = std::move(next);
                    queue.pass = Pass::Drawing;
                    state.handler_depth = 0;
                }
                --depth;
                continue;
            }
            uint64_t word;
            progress.pc = addr + (pos & mask);
            if (channel)
                channel->linear = depth ? std::array<uint64_t, 3>{addr, addr + end, progress.pc}
                                        : std::array<uint64_t, 3>{};
            if (!state.budget || !access(progress.pc, &word, 8, false, false)) return false;
            if (parked()) return save();
            if (state.growth.input && word != state.growth.instruction) return false;
            if (!state.handler_depth && state.interrupted_idvs) {
                if (word != state.interrupted_idvs) return false;
                state.interrupted_idvs = 0;
                progress.denied = false;
            }
            if ((state.compute.active() || (queue.tiler && queue.tiler->paused())) &&
                word != state.dispatch_word) return false;
            --state.budget;
            unsigned dst = (word >> 48) & 255, x = (word >> 40) & 255, y = (word >> 32) & 255;
            const unsigned opcode = word >> 56;
            if (state.handler_depth) {
                // Panfrost v15 csf_oom_handler_init and cs_function_def.
                // No nested OOM, ring commands or endpoint reallocation.
                switch (opcode) {
                case 0: case 128: case 1: case 2: case 3: case 14: case 16:
                case 20: case 21: case 22: case 28: case 36: break;
                case 11: if (word & 1) return false; break;
                default: return false;
                }
            }
            auto trap = [&]() {
                channel->trap = word;
                std::copy_n(r, channel->regs.size(), channel->regs.begin());
                state.stack[depth].pos += 8;
                if (depth) channel->linear[2] += 8;
                return save();
            };
            switch (opcode) {
            case 0: case 128: break; // NOP, ENOP
            case 1:
                if (dst >= nregs || (dst & 1)) return false;
                r[dst] = word;
                r[dst + 1] = (word >> 32) & 0xffff;
                break;
            case 2:
                if (dst >= nregs) return false;
                r[dst] = word;
                break;
            case 3: case 36: case 47: break; // WAIT, FLUSH_CACHE2, ERROR_BARRIER (synchronous)
            case 4: case 44: { // RUN_COMPUTE[_INDIRECT] share SR32..39.
                if (channel && !channel->bindings[0]) return false; // M7 REQ_RESOURCE.Compute binds 0x34028.
                if (!cores || ++state.dispatches > 4 || dst > 1 || y || (word & 0xff000000) ||
                    (opcode == 4 ? !(word & 0x3fff) || ((word >> 14) & 3) == 3 : !(word & 0xffff)))
                    return false;
                const auto result = Compute::dispatch(access, r, 1ULL << 48, 1u << 26, x, clock,
                                                      &state.compute, channel ? &park : nullptr);
                if (result == Compute::PAUSED) {
                    // Resume the same RUN_COMPUTE without charging its CS budget twice.
                    if (!state.compute.threads.empty() && !state.compute.next) {
                        const auto& t = state.compute.threads[state.compute.lane];
                        std::fprintf(stderr, "TMEx CSF: AS%u CS%u yield lane=%u pc=%#llx steps=%u\n",
                                     as, stream, state.compute.lane, (unsigned long long)t.resume, t.steps);
                    }
                    state.dispatch_word = word;
                    ++state.budget;
                    --state.dispatches;
                    return save();
                }
                if (result != Compute::DONE) return false;
                if (channel) std::fprintf(stderr, "TMEx CSF: AS%u RUN_COMPUTE pc=%#llx\n",
                                          as, (unsigned long long)progress.pc);
                break;
            }
            case 16: // ADD_IMM32
                if (dst >= nregs || x >= nregs || y) return false;
                r[dst] = r[x] + uint32_t(word);
                break;
            case 17: // ADD_IMM64
                if (dst >= nregs || x >= nregs || ((dst | x) & 1) || y) return false;
                put_pair(dst, pair(x) + int64_t(int32_t(word)));
                break;
            case 18: case 57: { // ARITH_REG32/64
                const bool wide = opcode == 57;
                if (dst >= nregs || x >= nregs || y >= nregs || (wide && ((dst | x | y) & 1)) ||
                    (word & 0xffffff)) return false;
                const uint64_t a = wide ? pair(x) : r[x], b = wide ? pair(y) : r[y];
                uint64_t value;
                switch ((word >> 24) & 255) {
                case 0: value = std::min(a, b); break;
                case 1: value = a + b; break;
                case 2: value = a - b; break;
                default: return false;
                }
                if (wide) put_pair(dst, value);
                else r[dst] = value;
                break;
            }
            case 19: { // LOGIC_OP32, including indexed BIT_SET32 and BIT_CLEAR32.
                if (dst >= nregs || x >= nregs || y >= nregs || (uint32_t(word) & ~31u)) return false;
                if ((word & 16) && r[y] >= 32) return false;
                const uint32_t a = r[x], b = (word & 16) ? (1u << r[y]) : r[y];
                r[dst] = ((word & 1) ? a & b : 0) | ((word & 2) ? a & ~b : 0) |
                         ((word & 4) ? ~a & b : 0) | ((word & 8) ? ~a & ~b : 0);
                break;
            }
            case 20: case 21: { // LOAD_MULTIPLE / STORE_MULTIPLE pack selected registers.
                const unsigned regs = (word >> 16) & 0xffff;
                if (x >= nregs || (x & 1) || !regs || dst >= nregs ||
                    (dst > nregs - 16 && (regs >> (nregs - dst)))) return false;
                uint64_t ptr = pair(x) + int16_t(word);
                if (ptr & 3) return false;
                for (unsigned i = 0; i < 16; ++i) {
                    if (!(regs & (1u << i))) continue;
                    if (!access(ptr, &r[dst + i], 4, opcode == 21, false)) return false;
                    ptr += 4;
                }
                break;
            }
            case 22: { // BRANCH displacement counts words from the next PC.
                if (x >= nregs) return false;
                const int32_t v = int32_t(r[x]);
                const bool take[] = { v <= 0, v > 0, v == 0, v != 0, v < 0, v >= 0, true };
                const unsigned cond = (word >> 28) & 15;
                if (cond >= 7) return false;
                if (take[cond]) {
                    const int delta = (int16_t(word) + 1) * 8;
                    if (delta < 0 ? pos - start < unsigned(-delta) : end - pos < unsigned(delta))
                        return false;
                    pos += delta;
                    continue;
                }
                break;
            }
            case 23: // SET_SB_ENTRY
                if (word & 0x00ffffffffffff88ULL) return false;
                queue.slot[0] = word & 7;
                queue.slot[1] = (word >> 4) & 7;
                break;
            case 26: { // NEXT_SB_ENTRY. All eligible slots retire synchronously.
                if (dst >= nregs || x || (y & ~0x13u) || uint32_t(word) || !queue.stream_mask) return false;
                const unsigned slot = __builtin_ctz(unsigned(queue.stream_mask));
                if (y & 3) queue.slot[(y & 3) - 1] = slot;
                r[dst] = y & 16 ? 1u << slot : slot;
                break;
            }
            case 27: case 28: { // SET_STATE, SET_STATE_IMM32
                if (dst || (opcode == 27 ? x >= nregs || uint32_t(word) : x != 0)) return false;
                const uint32_t value = opcode == 27 ? r[x] : uint32_t(word);
                if (y < 3 && value < 8) queue.slot[y] = value;
                else if (y == 8 && value <= 255) queue.stream_mask = value;
                else if (y == 9 && value <= 255) queue.wait_mask = value;
                else return false;
                break;
            }
            case 40: { // STORE_STATE. A fault terminates this stream before later stores.
                if (x >= nregs || (x & 1) || (dst & ~0x17u) || (word & 0xff000000) || y > 3) return false;
                const uint64_t ptr = pair(x) + int16_t(word);
                uint64_t value = y == 0 ? clock.timestamp : y == 1 ? clock.cycles : 0;
                if ((ptr & 7) || !access(ptr, &value, 8, true, false)) return false;
                break;
            }
            case 25: // SET_EXCEPTION_HANDLER (tiler OOM registration)
                if (dst || x >= nregs || y >= nregs || (x & 1) || uint32_t(word) != 2 ||
                    ((pair(x) | r[y]) & 7) || pair(x) > (1ULL << 48) - r[y]) return false;
                queue.handler = pair(x);
                queue.handler_bytes = r[y];
                break;
            case 34: // REQ_RESOURCE
                if (uint32_t(word) & ~31u) return false;
                queue.resources = uint32_t(word);
                if (channel) return trap();
                break;
            case 48: // HEAP_SET
                if (queue.pass != Pass::Idle || dst || x >= nregs || (x & 1) || y || uint32_t(word) ||
                    (pair(x) & 31) || pair(x) >= (1ULL << 48)) return false;
                if (queue.heap != pair(x)) queue.completed = 0;
                queue.heap = pair(x);
                break;
            case 49: { // HEAP_OPERATION. Scoreboards retire synchronously.
                if (!queue.heap || (dst & ~0x17u) || x || (word & 0xff00ffffu)) return false;
                if (y == 0 && queue.pass == Pass::Idle) {
                    auto tiler = std::make_unique<Tiler>();
                    if (!tiler->heap.begin(access, queue.heap)) return false;
                    queue.tiler = std::move(tiler);
                    queue.pass = Pass::Drawing;
                } else if (y == 1 && queue.pass == Pass::Tiled) {
                    queue.pass = Pass::Ready;
                } else if (y == 3 && queue.pass == Pass::Rendered) {
                    auto tiler = std::move(queue.tiler);
                    if (!tiler || (!tiler->heap.complete() && !tiler->heap.recycle(access, 0, 0)))
                        return false;
                    ++queue.completed;
                    queue.pass = Pass::Idle;
                } else return false;
                break;
            }
            case 12: { // RUN_IDVS2
                if (queue.pass != Pass::Drawing || (queue.resources & 12) != 12 ||
                    (channel && !channel->bindings[2])) return false;
                uint64_t supplied = 0;
                bool partial = state.vertex_prefix != 0;
                if (state.growth.input) {
                    switch (state.growth.poll(mem, supplied)) {
                    case HeapGrowth::Response::Waiting:
                        ++state.budget;
                        return save();
                    case HeapGrowth::Response::Granted:
                        std::fprintf(stderr, "TMEx: AS%u tiler chunk granted %#llx\n", as,
                                     (unsigned long long)supplied);
                        break;
                    case HeapGrowth::Response::Denied:
                        if (queue.handler && queue.handler_bytes && !state.handler_depth &&
                            (queue.resources & 2) && (!channel || channel->bindings[1])) {
                            partial = true;
                            break;
                        }
                        [[fallthrough]];
                    case HeapGrowth::Response::Fault:
                        std::fprintf(stderr, "TMEx: AS%u tiler heap growth failed\n", as);
                        progress.denied = true;
                        return false;
                    }
                }
                // DMA may yield to a CSG termination. Keep the active job alive.
                auto tiler = std::move(queue.tiler);
                if (!tiler) return false;
                if (partial) {
                    progress.denied = true;
                    if (!tiler->paused() && !tiler->split(access, r, word, state.vertex_prefix))
                        return false;
                }
                // A resumed vertex shader already owns its packet reservation.
                const auto reserved = partial || tiler->paused() ? TilerHeap::Result::Ready
                    : tiler->reserve(access, r, supplied, state.first_vertex);
                if (reserved == TilerHeap::Result::Grow) {
                    queue.tiler = std::move(tiler);
                    state.growth.instruction = word;
                    progress.grow = true;
                    ++state.budget;
                    return save(); // Keep PC on this draw and EXTRACT on its parent CALL.
                }
                if (reserved != TilerHeap::Result::Ready) {
                    progress.denied = supplied != 0;
                    return false;
                }
                if ((!partial || state.vertex_prefix) &&
                    !tiler->draw(access, r, word, &park, state.first_vertex, state.vertex_prefix)) {
                    if (!tiler->paused()) return false;
                    queue.tiler = std::move(tiler);
                    state.dispatch_word = word;
                    ++state.budget;
                    return save();
                }
                if (partial) {
                    if (!tiler->heap.finish(access)) return false;
                    queue.tiler = std::move(tiler);
                    queue.pass = Pass::Ready;
                    // The parent PC still points to this IDVS. Run Mesa's
                    // handler, including its SR spill and restore, via DMA.
                    state.first_vertex += state.vertex_prefix;
                    state.vertex_prefix = 0;
                    state.interrupted_idvs = word;
                    state.interrupted_count = r[33];
                    state.handler_depth = ++depth;
                    state.stack[depth] = {queue.handler, 0, queue.handler_bytes, UINT64_MAX, 0};
                    std::fprintf(stderr, "TMEx: AS%u tiler OOM handler %#llx, %u bytes after %u vertices\n",
                                 as, (unsigned long long)queue.handler, queue.handler_bytes,
                                 state.first_vertex);
                    continue;
                }
                state.first_vertex = 0;
                queue.tiler = std::move(tiler);
                // Mesa chains 32 KiB command buffers for batched draws. Allow
                // eight such buffers per interval without replenishing on JUMP.
                if (!state.graphics) state.budget += 32768 - 8192;
                state.graphics = true;
                if (channel) std::fprintf(stderr, "TMEx CSF: AS%u RUN_IDVS2 vertices=%u\n", as, r[33]);
                break;
            }
            case 9: { // FINISH_TILING
                if ((word << 8) || queue.pass != Pass::Drawing) return false;
                auto tiler = std::move(queue.tiler);
                if (!tiler || !tiler->heap.finish(access)) return false;
                queue.tiler = std::move(tiler);
                queue.pass = Pass::Tiled;
                break;
            }
            case 14: { // RUN_FRAGMENT2 also submits standalone clears.
                if ((queue.pass != Pass::Ready && queue.pass != Pass::Idle) ||
                    !(queue.resources & 2) || (channel && !channel->bindings[1])) return false;
                auto tiler = std::move(queue.tiler);
                if (!tiler) tiler = std::make_unique<Tiler>();
                if (tiler->heap.bound() && tiler->heap.tiler_context() != pair(36)) return false;
                if (!state.frame) state.frame = std::make_unique<Framebuffer::Frame>();
                if (!Framebuffer::render(access, r, word, *tiler, state.frame.get(), &park)) {
                    if (!tiler->paused()) return false;
                    queue.tiler = std::move(tiler);
                    state.dispatch_word = word;
                    ++state.budget;
                    return save();
                }
                state.frame.reset();
                if (queue.pass == Pass::Ready) {
                    queue.tiler = std::move(tiler);
                    queue.pass = Pass::Rendered;
                }
                if (channel) std::fprintf(stderr, "TMEx CSF: AS%u RUN_FRAGMENT2 %ux%u\n",
                                          as, (r[30] & 65535) + 1, (r[30] >> 16) + 1);
                break;
            }
            case 11: { // FINISH_FRAGMENT
                if (queue.pass != Pass::Rendered || (dst & ~0x17u) || x >= nregs || y >= nregs ||
                    ((x | y) & 1) || (word & 0xff00fffeu)) return false;
                auto tiler = std::move(queue.tiler);
                if (!tiler || !tiler->heap.recycle(access, pair(x), pair(y))) return false;
                if (pair(x)) std::fprintf(stderr, "TMEx: AS%u recycled tiler chunks %#llx..%#llx\n",
                                           as, (unsigned long long)pair(x), (unsigned long long)pair(y));
                if (word & 1) {
                    ++queue.completed;
                    queue.pass = Pass::Idle;
                } else queue.tiler = std::move(tiler);
                break;
            }
            case 33: // JUMP replaces the current user stream, never the kernel ring.
                if (!depth || x >= nregs || y >= nregs || (x & 1) || ((pair(x) | r[y]) & 7))
                    return false;
                if (pair(x) > (1ULL << 48) - r[y]) return false;
                addr = pair(x);
                pos = 0;
                end = r[y];
                continue;
            case 32: // CALL
                if (depth >= 4 || x >= nregs || y >= nregs || (x & 1) ||
                    ((pair(x) | r[y]) & 7) || pair(x) > (1ULL << 48) - r[y]) return false;
                // Panthor batches independent jobs in the kernel ring. Nested
                // CALLs share a job limit and all jobs share the command budget.
                if (!depth) state.dispatches = 0;
                pos += 8;
                state.stack[++depth] = {pair(x), 0, r[y], UINT64_MAX, 0};
                continue;
            case 37: case 38: case 39: case 51: case 52: case 53: { // SYNC_ADD/SET/WAIT
                // panthor_mmu.c maps system sync offsets into power-of-two
                // runs of 16 KiB in the firmware VM (AS0).
                const bool wide = opcode >= 51, add = opcode == 37 || opcode == 51;
                const bool wait = opcode == 39 || opcode == 53;
                const unsigned bytes = wide ? 8 : 4;
                if (x >= nregs || y >= nregs || (x & 1) || (wide && (y & 1)) ||
                    (word & (wait ? 6u : 2u)))
                    return false;
                const uint64_t offset = pair(x), page = offset >> 14;
                const unsigned cond = (word >> 28) & 15;
                // Panthor sync objects include an error word and 64-bit padding.
                if ((offset & (2 * bytes - 1)) || (wait && (dst || (word & 0xffffffe) ||
                    (cond != 0 && cond != 1 && cond != 5)))) return false;
                // The M7 checks the sync object, parks unsatisfied streams and
                // decides when to release the trap. It owns the AS0 mapping.
                if (channel) return trap();
                uint32_t pages;
                if (!mem(0, contexts.at(ctx) + 256, &pages, 4, false, false) ||
                    page >= pages) return false;
                unsigned idx = 0;
                while ((2ULL << idx) <= page + 1) ++idx;
                uint64_t va, v = 0;
                const uint64_t delta = offset - (((1ULL << idx) - 1) << 14);
                if (!mem(0, contexts.at(ctx) + idx * 8, &va, 8, false, false) ||
                    !va || va > UINT64_MAX - delta ||
                    ((add || wait) && !mem(0, va + delta, &v, bytes, false, false))) return false;
                const uint64_t target = wide ? pair(y) : r[y];
                if (wait) {
                    uint32_t error;
                    if ((word & 1) && (va + delta > UINT64_MAX - bytes ||
                        !mem(0, va + delta + bytes, &error, 4, false, false) || error)) return false;
                    if (cond == 0 ? v <= target : cond == 1 ? v > target : v >= target) {
                        state.condition = 0;
                        break;
                    }
                    state.condition = (1u << 31) | (wide ? 1u << 30 : 0) | (cond << 24);
                    state.offset = offset;
                    state.target = target;
                    ++state.budget; // A pending wait has not retired.
                    return save();
                }
                v += target;
                if (!mem(0, va + delta, &v, bytes, true, false)) return false;
                progress.signalled = true;
                // A later stream can satisfy an earlier wait on the same sync object.
                for (unsigned g = 0; g < groups; ++g) {
                    // SYNC_ADD/SET scope 2 signals only the issuing CSG.
                    if ((word & 4) && g != group) continue;
                    if (!(active & (1ULL << g)) || ctx_ids[g] != ctx) continue;
                    for (const auto& peer : queues[g])
                        if (peer.wait && peer.wait->condition && peer.wait->offset == offset) wake |= 1ULL << g;
                }
                break;
            }
            default:
                if (warnings++ < 8) std::fprintf(stderr, "TMEx: unhandled CS opcode %#x\n",
                                                 unsigned(word >> 56));
                return false;
            }
            pos += 8;
        }
    }

    template <typename Memory>
    bool notify_groups(Memory& mem, uint64_t changed, uint32_t& jobs)
    {
        auto read = [&](uint64_t addr, auto& v) { return mem(0, addr, &v, sizeof(v), false, false); };
        auto write = [&](uint64_t addr, auto v) { return mem(0, addr, &v, sizeof(v), true, false); };
        uint64_t irqs, seen, pending, done;
        if (!read(out + 1024, irqs) || !read(in + 1024, seen) ||
            !read(out + 272, pending) || !read(in + 272, done) ||
            !write(out + 1024, (irqs & ~changed) | (~seen & changed)) ||
            !write(out + 272, (pending & ~1ULL) | (~done & 1ULL))) return false;
        jobs |= 1;
        return true;
    }

    template <typename Memory>
    bool request_chunk(Memory& mem, unsigned group, unsigned cs)
    {
        auto& queue = queues[group][cs];
        const auto epoch = epochs[group];
        const auto ci = inputs.at(group) + 256 + cs * 128;
        const auto co = outputs.at(group) + 256 + cs * 256;
        auto wait = std::move(queue.wait);
        if (!wait || !wait->growth.request(mem, ci, co, queue.heap, queue.completed) ||
            epoch != epochs[group])
            return false;
        queue.wait = std::move(wait);
        std::fprintf(stderr, "TMEx: CSG%u CS%u CS_TILER_OOM heap=%#llx pass=%u\n",
                     group, cs, (unsigned long long)queue.heap, queue.completed + 1);
        return true;
    }

    template <typename Memory>
    bool service(Memory& mem, unsigned index, bool& notify, bool retry)
    {
        const auto ci = inputs.at(index), co = outputs.at(index);
        auto read = [&](uint64_t addr, auto& v) { return mem(0, addr, &v, sizeof(v), false, false); };
        auto write = [&](uint64_t addr, auto v) { return mem(0, addr, &v, sizeof(v), true, false); };
        uint32_t req, ack, config, db, cs_irq, cs_ack;
        if (!read(ci, req) || !read(co, ack) || !read(ci + 80, config) ||
            !read(ci + 8, db) || !read(ci + 12, cs_ack) || !read(co + 12, cs_irq)) return false;
        const uint64_t bit = 1ULL << index;
        const unsigned count = config >> 28;
        const unsigned ctx = (config >> 16) & 4095;
        uint32_t state = req & 7;
        if (state > 3 || count > streams) return false;
        const uint32_t before = ack;
        ack = (ack & (LOAD_AS | SYNC)) | (req & 0xe7);
        if (state == 0 || state == 2) {
            active &= ~bit;
            if (!state) queues[index] = {};
        } else if (!(active & bit)) {
            // A fresh START can reuse a suspended slot. Never inherit its pending CALLs.
            if (state == 1 || ctx_ids[index] != ctx) queues[index] = {};
            // Linux binds a VM to one JASID, even across multiple groups.
            unsigned used = 1, as = 0;
            for (unsigned i = 0; i < groups; ++i) {
                if (!(active & (1ULL << i))) continue;
                used |= 1u << jasids[i];
                if (ctx_ids[i] == ctx) as = jasids[i];
            }
            if (!as) {
                as = 1;
                while (used & (1u << as)) ++as;
            }
            if (as > 15 || !write(co + 36, as)) return false;
            ctx_ids[index] = ctx;
            jasids[index] = as;
            active |= bit;
            ack = (ack & ~LOAD_AS) | (~req & LOAD_AS);
        } else if (!((ack ^ req) & LOAD_AS)) {
            if (ctx != ctx_ids[index]) return false;
            for (unsigned i = 0; i < count; ++i) {
                auto& queue = queues[index][i];
                if (retry && (!queue.wait || !queue.wait->condition)) continue;
                const auto stream = ci + 0x100 + i * 0x80, result = co + 0x100 + i * 0x100;
                const auto ui = inserts.at(index) + i * 64, uo = extracts.at(index) + i * 64;
                uint64_t insert, extract, base;
                uint32_t size, status, events;
                if (!read(ui, insert) || !read(uo, extract) ||
                    !read(result, status) || !read(stream, events)) return false;
                // Linux acknowledges an event by copying its bit. A later
                // group on this slot may inherit either polarity of CS_FATAL.
                if (insert == extract || queue.faulted || ((status ^ events) & CS_FATAL)) continue;
                if (!read(stream + 16, base) || !read(stream + 24, size)) return false;
                const bool blocked = queue.wait && queue.wait->condition;
                Progress progress {base};
                const bool ok = run(mem, queue, index, jasids[index], ctx, base, size, extract, insert, progress);
                // A completed fence must notify Linux even when the next job waits.
                if (progress.signalled) {
                    ack = (ack & ~SYNC) | (~req & SYNC);
                    notify = true;
                }
                if (blocked && (!ok || !queue.wait || !queue.wait->condition) &&
                    (!write(result + 72, 0u) || !write(result + 96, 0u))) return false;
                if (!ok) {
                    queue.wait.reset();
                    queue.faulted = true;
                    if (!write(result + 132, progress.denied ? 0x60u : 0x49u) ||
                        !write(result + 64, progress.pc) ||
                        !write(result, status ^ CS_FATAL)) return false;
                    cs_irq = (cs_irq & ~(1u << i)) | (~cs_ack & (1u << i));
                } else if (progress.grow) {
                    if (!request_chunk(mem, index, i)) return false;
                    cs_irq = (cs_irq & ~(1u << i)) | (~cs_ack & (1u << i));
                } else if (queue.wait && queue.wait->growth.input) {
                    continue;
                } else if (queue.runnable()) {
                    // A shader slice is runnable without a SYNC_WAIT event.
                    runnable |= bit;
                    continue;
                } else if (queue.wait) {
                    // panthor_am_fw_cs_output_iface, CS_STATUS_BLOCKED_REASON_SYNC_WAIT.
                    const auto& w = *queue.wait;
                    if (!write(result + 64, progress.pc) ||
                        !write(result + 72, w.condition) || !write(result + 80, w.offset) ||
                        !write(result + 88, uint32_t(w.target)) || !write(result + 100, uint32_t(w.target >> 32)) ||
                        !write(result + 96, 3u)) return false;
                    continue;
                } else {
                    if (!write(uo, extract)) return false;
                    ack = (ack & ~SYNC) | (~req & SYNC);
                }
                notify = true;
            }
        }
        notify |= ack != before;
        return write(co + 12, cs_irq) && write(co + 8, db) && write(co, ack);
    }

public:
    uint32_t status = 0;
    uint64_t runnable = 0;
    bool mcu_controls_global = false;

    template <typename Memory>
    uint32_t start(Memory& mem, bool firmware_groups = false)
    {
        *this = {};
        status = 3;
        // Only use the public AM control table in the mapped shared section.
        uint32_t table[92];
        if (!mem(0, SHARED, table, sizeof(table), false, false)) {
            std::fputs("TMEx: AS0 shared control DMA fault\n", stderr);
            return 0;
        }
        groups = table[8];
        streams = table[9];
        in = table[12];
        out = table[16];
        user = table[20];
        std::fprintf(stderr, "TMEx: AM interface %#x:%#x groups=%u streams=%u in=%#x out=%#x\n",
                     table[1], table[0], groups, streams, in, out);
        if (((firmware_groups || table[0] || table[1]) && (table[1] != 2 || !(table[0] & GLOBAL))) ||
            groups < 3 || groups > 4096 ||
            !streams || streams > 8 || !in || !out || !user || table[14] < 2048 ||
            table[18] < 1536 || table[22] < 4) return 0;
        std::memcpy(&inputs, table + 24, sizeof(Array));
        std::memcpy(&outputs, table + 28, sizeof(Array));
        std::memcpy(&inserts, table + 32, sizeof(Array));
        std::memcpy(&extracts, table + 36, sizeof(Array));
        std::memcpy(&contexts, table + 80, sizeof(Array));
        if (!contexts.va || contexts.size < 260 || contexts.stride < contexts.size ||
            contexts.at(4096) > (1ULL << 32)) return 0;
        for (Array a : {inputs, outputs, inserts, extracts})
            if (!a.va || !a.size || a.stride < a.size ||
                a.at(groups) > (1ULL << 32)) return 0;
        if (inputs.size < 256 + streams * 128 || outputs.size < 256 + streams * 256 ||
            inserts.size < streams * 64 || extracts.size < streams * 64) return 0;
        // CSG_PRIV_HW is assigned by the scheduler. Its state fits in one
        // 4 KiB page per group. Keep the shared layout's 16 KiB slot alignment.
        if (!table[44] || (table[44] & 4095)) return 0;
        uint32_t hw[2] = {4096, 16384};
        groups = std::min(groups, 15u);
        uint32_t cs_features = (7u << 16) | (8u << 8) | (nregs - 1); // Compute, fragment, tiler, 8 SBs.
        if (!mem(0, SHARED + 184, hw, sizeof(hw), true, false) ||
            !mem(0, SHARED + 32, &groups, 4, true, false) ||
            !mem(0, SHARED + 16, &cs_features, 4, true, false)) return 0;
        uint32_t connected = 1;
        if (!mem(0, user, &connected, 4, true, false)) return 0;
        // Keep the live M7's AM revision. Only the C++ group scheduler
        // should publish the functional model's own version.
        if (firmware_groups) {
            std::fputs("TMEx: M7 group scheduler active\n", stderr);
        } else {
            uint64_t version = (2ULL << 32) | GLOBAL | (1u << 16);
            if (!mem(0, SHARED, &version, 8, true, false)) return 0;
            std::fputs("TMEx: QBox AM functional scheduler 0.1 started\n", stderr);
        }
        status = 1;
        return GLOBAL;
    }

    // The same CSG can migrate between physical channels. Discard its
    // continuations only on TERMINATE, not on channel save or park.
    uint64_t group_epoch(unsigned group) const
    {
        return group < epochs.size() ? epochs[group] : 0;
    }

    void terminate(unsigned group)
    {
        if (group >= queues.size()) return;
        ++epochs[group];
        queues[group] = {};
    }

    // Execute only the ring selected and started by the MCU. It owns group
    // ACKs, EXTRACT and sync notifications. The tiler reports allocation
    // requests via the Linux AM ABI until M7 iterator OOM IRQs are modeled.
    template <typename Memory>
    bool execute(Memory& mem, Channel& ch, ClockSample sample, unsigned index, uint32_t& jobs)
    {
        auto read = [&](uint64_t addr, auto& v) { return mem(0, addr, &v, sizeof(v), false, false); };
        uint32_t req, ack, config, size;
        uint64_t base, posted, extract, present;
        if (!mcu_controls_global || status != 1 || ch.command != 2 || ch.irq ||
            !read(in + 24, cores) || !read(in + 1536, present)) return false;
        ch.ready = false;
        const unsigned stream = ch.stream, id = stream >> 8, cs = stream & 255;
        if (id >= groups || cs >= streams || !(present & (1ULL << id)) ||
            !read(inputs.at(id), req) || !read(outputs.at(id), ack) ||
            !read(inputs.at(id) + 80, config) || (config >> 28) > streams || cs >= (config >> 28))
            return false;
        const auto descriptor = inputs.at(id) + 0x100 + cs * 128;
        if (!read(descriptor + 16, base) || base != ch.pointer(0) ||
            !read(descriptor + 24, size) || !read(inserts.at(id) + cs * 64, posted) ||
            !read(extracts.at(id) + cs * 64, extract)) return false;
        const unsigned as = ch.config & 15;
        if (!(req & 1) || ((req ^ ack) & (LOAD_AS | 7)) || !as ||
            !size || base + size != ch.pointer(2) ||
            ch.pointer(4) != base + (extract & (size - 1)) ||
            ch.pointer(6) - base >= size || (posted & 7) ||
            posted < extract || posted - extract > size) return false;
        // Linux can append while the M7 handles a trap. Drain only the prefix
        // programmed into the channel, even when the producer wraps the ring.
        const uint64_t ahead = (posted - (ch.pointer(6) - base)) & (size - 1);
        if (ahead > posted - extract) return false;
        const uint64_t insert = posted - ahead;
        const bool work = insert != extract;
        auto& queue = queues[id][cs];
        if (queue.faulted) return true;
        if (!queue.wait || !queue.wait->growth.input)
            std::fprintf(stderr, "TMEx CSF: channel%u CSG%u req=%#x ack=%#x AS%u cfg=%#x "
                     "base=%#llx size=%#x extract=%#llx insert=%#llx posted=%#llx cs=%u\n",
                     index, id, req, ack, as, config, (unsigned long long)base, size,
                     (unsigned long long)extract, (unsigned long long)insert,
                     (unsigned long long)posted, cs);
        clock = sample;
        const auto epoch = epochs[id];
        auto transfer = [&](unsigned vm, uint64_t va, void* data, size_t len, bool store, bool exec) {
            return epochs[id] == epoch && mem(vm, va, data, len, store, exec) && epochs[id] == epoch;
        };
        Progress progress {base};
        const bool ok = run(transfer, queue, id, as, (config >> 16) & 4095, base, size,
                            extract, insert, progress, &ch);
        if (epochs[id] != epoch) {
            queue = {};
            return true;
        }
        if (progress.grow || progress.denied) {
            if (ch.stream == stream) ch.waiting_heap = progress.grow;
            const auto co = outputs.at(id);
            const auto result = co + 256 + 256 * cs;
            uint32_t requested, seen;
            if (!read(co + 12, requested) || !read(inputs.at(id) + 12, seen)) return false;
            if (progress.grow) {
                if (!request_chunk(transfer, id, cs)) return epochs[id] != epoch;
            } else {
                uint32_t status, fatal = 0x60; // DRM_PANTHOR_EXCEPTION_OUT_OF_MEMORY
                queue.faulted = true;
                if (!read(result, status)) return false;
                status ^= CS_FATAL;
                if (!transfer(0, result + 132, &fatal, 4, true, false) ||
                    !transfer(0, result + 64, &progress.pc, 8, true, false) ||
                    !transfer(0, result, &status, 4, true, false)) return false;
            }
            requested = (requested & ~(1u << cs)) | (~seen & (1u << cs));
            if (!transfer(0, co + 12, &requested, 4, true, false) ||
                !notify_groups(transfer, 1ULL << id, jobs)) return false;
            if (progress.denied) return true; // Await CSG termination.
        }
        if (!ok) {
            std::fprintf(stderr, "TMEx CSF: stopped at pc=%#llx\n", (unsigned long long)progress.pc);
            return false;
        }
        if (ch.command != 2 || ch.irq || ch.stream != stream) return true;
        ch.waiting_heap = queue.wait && queue.wait->growth.input;
        if (ch.waiting_heap || queue.runnable()) {
            std::copy_n(queue.wait->regs, ch.regs.size(), ch.regs.begin());
            ch.ready = !ch.waiting_heap;
            return true;
        }
        // Only a signal or EMPTY can put the AP ahead of EXTRACT. In
        // particular, don't hide a doorbell that can satisfy a SYNC_WAIT.
        const uint32_t bit = 2u << id;
        if ((config >> 28) > 1) ch.shared |= bit;
        const unsigned op = ch.trap >> 56;
        if (work && (!queue.wait || op == 37 || op == 38 || op == 51 || op == 52))
            ch.draining[cs] |= bit;
        else if (queue.wait && (op == 39 || op == 53))
            ch.draining[cs] &= ~bit;
        if (queue.wait) {
            ch.irq = Channel::TRAP;
            std::fprintf(stderr, "TMEx CSF: IRQ%u trap=%#llx\n", 18 + index, (unsigned long long)ch.trap);
        } else {
            ch.ring[4] = ch.ring[6];
            ch.ring[5] = ch.ring[7];
            ch.irq = Channel::EMPTY;
            std::fprintf(stderr, "TMEx CSF: IRQ%u ring drained\n", 18 + index);
        }
        return true;
    }

    // GLB_PING is independent of command stream execution. Leave all
    // other global requests pending until the worker drains doorbell 0.
    template <typename Memory>
    void ping(Memory& mem, uint32_t& jobs)
    {
        constexpr uint32_t PING = 1u << 8;
        uint32_t req, mask, ack;
        if (mcu_controls_global || status != 1 || !mem(0, in, &req, 4, false, false) ||
            !mem(0, out, &ack, 4, false, false) || !((req ^ ack) & PING) ||
            !mem(0, in + 4, &mask, 4, false, false)) return;
        ack ^= PING;
        if (mem(0, out, &ack, 4, true, false) && (mask & PING)) jobs |= GLOBAL;
    }

    template <typename Memory>
    bool kick(Memory& mem, unsigned bell, uint32_t& jobs, ClockSample sample)
    {
        runnable = 0;
        clock = sample;
        auto read = [&](uint64_t addr, auto& v) { return mem(0, addr, &v, sizeof(v), false, false); };
        auto write = [&](uint64_t addr, auto v) { return mem(0, addr, &v, sizeof(v), true, false); };
        if ((status != 1 && status != 2) || bell > 63) return false;
        if (status == 2 && bell) return true;
        uint32_t req, mask, ack;
        uint64_t blocks, db, old, present;
        if (!read(in, req) || !read(in + 4, mask) || !read(out, ack) ||
            !read(in + 24, cores) || !read(in + 256, blocks) || !read(in + 512, db) ||
            !read(out + 512, old) || !read(in + 1536, present)) return false;
        // Only the first group block has JASIDs in this 16-AS implementation.
        uint64_t selected = bell ? (1ULL << (bell - 1)) & active : (db ^ old);
        if (selected >> groups || blocks & ~1ULL) return false;
        if (mcu_controls_global) {
            if (status == 2 || (req & 0x7001)) return true;
        } else {
            // GLB_STATE and GLB_HALT are level requests on the global doorbell.
            if (((req >> 12) & 7) > 3) return false;
            const bool halt = req & 0x7001;
            if (halt != (status == 2)) {
                if (!write(user, uint32_t(!halt))) return false;
                status = halt ? 2 : 1;
            }
            // GLB_HALT is signalled by MCU_STATUS, never through the AM ACK.
            const uint32_t next = req & 0xdf78e;
            if (!write(out, next)) return false;
            if ((ack ^ next) & mask) jobs |= GLOBAL;
            if (halt) return true;
        }
        uint64_t changed = 0;
        // Each retry needs a retired SYNC_SET/ADD. Saved command budgets still apply.
        for (unsigned pass = 0; selected; ++pass) {
            if (pass > 8192) return false;
            wake = 0;
            for (unsigned i = 0; i < groups; ++i) {
                bool notify = false;
                if (!(selected & (present | active) & (1ULL << i))) continue;
                if (!service(mem, i, notify, pass != 0)) return false;
                if (notify) changed |= 1ULL << i;
            }
            selected = wake & active;
        }
        if (changed && !notify_groups(mem, changed, jobs)) return false;
        return bell || (write(out + 512, db) && write(out + 256, blocks & 1));
    }
};
} // namespace tmex
