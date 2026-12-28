// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace tmex {

// Mesa v15.xml Tiler Context + Tiler Heap, Linux panthor_heap.c. All pointers
// (including the kernel-allocated chunks) belong to the submitting GPU VM.
// One chunk stays resident in the heap descriptor. Keep the in-flight chain
// reachable there across OOM and CSG abort. FINISH_FRAGMENT transfers only
// the completed sublist to Linux's reclaimable free list.
class TilerHeap {
    static constexpr uint64_t limit = 1ULL << 48;
    static constexpr unsigned header = 64;
    struct Descriptor {
        uint32_t type, size;
        uint64_t base, bottom, top;
    };
    static_assert(sizeof(Descriptor) == 32);
    uint64_t context = 0, tile = 0, descriptor = 0;
    unsigned chunk_size = 0;
    size_t used = 0, pending = 0;
    std::vector<uint64_t> chunks;
    uint64_t first = 0, last = 0, unused = 0;
    bool finished = false, returned = false, failed = false;

    static uint64_t base(uint64_t chunk) { return chunk & ~4095ULL; }
    size_t capacity() const { return chunk_size - header; }

    // Link updates touch distinct GPU mappings. A failed DMA can follow
    // earlier successful writes. Only a new pass may rebind from guest state.
    bool fail()
    {
        failed = true;
        return false;
    }

    bool available(uint64_t chunk) const
    {
        const uint64_t va = base(chunk);
        if (!va || va > limit - chunk_size || (chunk & 4095) != (chunk_size >> 12)) return false;
        auto overlaps = [&](uint64_t addr, size_t len) {
            return addr < va + chunk_size && va < addr + len;
        };
        if (overlaps(context, 32) || overlaps(descriptor, 32) || overlaps(tile, 128)) return false;
        for (auto active : chunks)
            if (overlaps(base(active), chunk_size)) return false;
        return true;
    }

    template <typename Memory>
    bool resident_matches(Memory& mem) const
    {
        uint64_t ptr;
        Descriptor d;
        return mem(tile + 24, &ptr, 8, false, false) && ptr == descriptor &&
               mem(descriptor, &d, sizeof(d), false, false) &&
               d.type == 0x29 && d.size == chunk_size && d.base == base(chunks.back()) &&
               d.top == d.base + chunk_size && d.bottom >= d.base + header && d.bottom <= d.top;
    }

    template <typename Memory>
    bool bind(Memory& mem, uint64_t va)
    {
        if (tile) return tile == va;
        if (!va || (va & 63) || va > limit - 128 ||
            (context < va + 128 && va < context + 32)) return false;
        Descriptor d;
        if (!mem(va + 24, &descriptor, 8, false, false) || !descriptor ||
            (descriptor & 31) || descriptor > limit - sizeof(d) ||
            descriptor == context || (descriptor >= va && descriptor < va + 128) ||
            !mem(descriptor, &d, sizeof(d), false, false) || d.type != 0x29 ||
            (d.size & 4095) || d.size < (128u << 10) || d.size > (8u << 20) ||
            (d.base & 4095) || d.bottom < d.base + header || d.bottom > d.top ||
            d.top != d.base + d.size)
            return false;
        tile = va;
        chunk_size = d.size;
        const auto resident = d.base | (d.size >> 12);
        if (!available(resident)) return false;
        chunks.push_back(resident);
        return true;
    }

    template <typename Memory>
    bool transfer(Memory& mem, size_t offset, uint8_t* bytes, size_t len, bool store) const
    {
        while (len) {
            const size_t index = offset / capacity(), start = offset % capacity();
            const size_t n = std::min(capacity() - start, len);
            if (index >= chunks.size() ||
                !mem(base(chunks[index]) + header + start, bytes, n, store, false)) return false;
            bytes += n;
            offset += n;
            len -= n;
        }
        return true;
    }

public:
    enum class Result { Ready, Grow, Fault };

    bool bound() const { return tile != 0; }
    uint64_t tiler_context() const { return tile; }
    bool complete() const { return returned; }
    size_t length() const { return used; }

    template <typename Memory>
    bool begin(Memory& mem, uint64_t heap)
    {
        uint64_t head;
        if (failed || context || !heap || (heap & 31) || heap > limit - 32) return false;
        if (!mem(heap, &head, 8, false, false)) return fail();
        context = heap;
        return true;
    }

    // Reserve before executing vertices so an OOM retry cannot replay shader
    // side effects. The first chain is the one provided by TILER_HEAP_CREATE.
    // Only the free list at heap_ctx[0] is subject to Linux heap purge.
    template <typename Memory>
    Result reserve(Memory& mem, uint64_t va, size_t bytes, uint64_t supplied = 0)
    {
        auto fault = [&]() { fail(); return Result::Fault; };
        if (failed || !context || finished || bytes > (8u << 20) - used ||
            (pending ? !supplied || bytes != pending : supplied != 0) ||
            !bind(mem, va) || (supplied && !resident_matches(mem)))
            return fault();
        pending = 0;
        while (used + bytes > capacity() * chunks.size()) {
            // The chain is resident -> completed -> unused initial chunks.
            // A new pass can reuse this entire chain after a previous group
            // was killed. Never issue cleanup DMA through a released JASID.
            const uint64_t tail = base(last ? last : chunks.back());
            uint64_t next, free_next = 0;
            if (!mem(tail, &next, 8, false, false) || (last && next != unused))
                return fault();
            const bool initial = next != 0;
            const bool reuse = !next && !supplied;
            if (supplied) {
                if (next) return fault();
                next = supplied;
                supplied = 0;
            } else if (reuse) {
                if (!mem(context, &next, 8, false, false)) return fault();
                if (!next) {
                    pending = bytes;
                    return Result::Grow;
                }
            }
            if (!available(next)) return fault();
            chunks.push_back(next);
            if (!mem(base(next), &free_next, 8, false, false) ||
                (free_next && ((!initial && !reuse) || !available(free_next))))
                return fault();
            if (!reuse) {
                uint64_t head;
                if (!mem(context, &head, 8, false, false) ||
                    (head && (head == free_next || !available(head)))) return fault();
            }
            first = chunks[chunks.size() - 2];
            if (!last) last = first;
            unused = initial ? free_next : 0;
            const auto va_next = base(next);
            uint64_t pointers[] = {va_next, va_next + header, va_next + chunk_size};
            // Unlink before rotating, then publish the resident last. Losing
            // an unpublished BO until heap destruction is preferable to a
            // cycle or a simultaneously reclaimable and resident chunk.
            if ((initial && !mem(tail, &unused, 8, true, false)) ||
                (reuse && !mem(context, &free_next, 8, true, false)) ||
                !mem(va_next, &first, 8, true, false) ||
                !mem(descriptor + 8, pointers, sizeof(pointers), true, false))
                return fault();
        }
        return supplied ? fault() : Result::Ready;
    }

    template <typename Memory>
    bool append(Memory& mem, uint8_t* data, size_t bytes)
    {
        if (failed || pending || finished || chunks.empty() || bytes > capacity() * chunks.size() - used ||
            used + bytes < capacity() * (chunks.size() - 1)) return false;
        const uint64_t current = base(chunks.back());
        const size_t tail = used + bytes - capacity() * (chunks.size() - 1);
        uint64_t cursor = current + header + tail;
        if (!transfer(mem, used, data, bytes, true) ||
            !mem(descriptor + 16, &cursor, 8, true, false)) return fail();
        used += bytes;
        return true;
    }

    template <typename Memory>
    bool read(Memory& mem, size_t offset, uint8_t* data, size_t bytes)
    {
        if (failed || !finished || returned || offset > used || bytes > used - offset) return false;
        if (!transfer(mem, offset, data, bytes, false)) return fail();
        return true;
    }

    template <typename Memory>
    bool split(Memory& mem, size_t primitive_bytes, unsigned& primitives)
    {
        // A zero reply can end this pass between draws. If even a new pass
        // would not fit the draw, process only complete primitives now.
        if (!pending || failed || !resident_matches(mem)) return fail();
        const size_t total = capacity() * chunks.size();
        primitives = primitive_bytes && pending > total ? (total - used) / primitive_bytes : 0;
        if (!used && !primitives) return fail();
        pending = 0;
        return true;
    }

    template <typename Memory>
    bool finish(Memory& mem)
    {
        if (failed || pending || !context || finished) return false;
        if (bound()) {
            uint64_t completed[] = {first, last};
            if (!mem(tile + 40, completed, sizeof(completed), true, false)) return fail();
        }
        finished = true;
        return true;
    }

    template <typename Memory>
    bool recycle(Memory& mem, uint64_t top, uint64_t bottom)
    {
        if (failed || !finished || returned || top != first || bottom != last) return false;
        if (first) {
            if (!resident_matches(mem)) return fail();
            // Never splice arbitrary register values or a modified interior
            // link into the kernel's list of reclaimable GPU allocations.
            for (size_t i = 0; i < chunks.size(); ++i) {
                uint64_t link;
                if (!mem(base(chunks[i]), &link, 8, false, false) ||
                    link != (i ? chunks[i - 1] : unused)) return fail();
            }
            uint64_t head;
            if (!mem(context, &head, 8, false, false) ||
                (head && (head == unused || !available(head))) ||
                !mem(base(chunks.back()), &unused, 8, true, false) ||
                !mem(base(last), &head, 8, true, false) ||
                !mem(context, &first, 8, true, false)) return fail();
        }
        if (bound()) {
            uint64_t cursor = base(chunks.back()) + header;
            if (!mem(descriptor + 16, &cursor, 8, true, false)) return fail();
        }
        returned = true;
        return true;
    }
};

// panthor/am/panthor_fw_iface.h. The AP allocates one kernel BO and
// publishes heap_start == heap_end before acknowledging CS_TILER_OOM.
// Only these queue-control transactions use the firmware address space.
struct HeapGrowth {
    static constexpr uint32_t oom = 1u << 26;
    uint64_t input = 0, instruction = 0;
    uint32_t ticket = 0;

    enum class Response { Waiting, Granted, Denied, Fault };

    template <typename Memory>
    bool request(Memory& mem, uint64_t ci, uint64_t co, uint64_t heap, uint32_t passes)
    {
        uint32_t req, ack;
        if (input || !mem(0, ci, &req, 4, false, false) ||
            !mem(0, co, &ack, 4, false, false) || ((req ^ ack) & oom)) return false;
        // Each supported stream has one pending tiler and no older fragments.
        uint32_t vt[2] = {passes + 1, passes};
        ack ^= oom;
        if (!mem(0, co + 192, vt, 8, true, false) ||
            !mem(0, co + 204, &passes, 4, true, false) ||
            !mem(0, co + 208, &heap, 8, true, false) ||
            !mem(0, co, &ack, 4, true, false)) return false;
        input = ci;
        ticket = ack & oom;
        return true;
    }

    template <typename Memory>
    Response poll(Memory& mem, uint64_t& chunk)
    {
        uint32_t req;
        uint64_t pair[2];
        if (!input || !mem(0, input, &req, 4, false, false)) return Response::Fault;
        if ((req & oom) != ticket) return Response::Waiting;
        if (!mem(0, input + 32, pair, sizeof(pair), false, false) || pair[0] != pair[1])
            return Response::Fault;
        input = instruction = 0;
        chunk = pair[0];
        return chunk ? Response::Granted : Response::Denied;
    }
};

} // namespace tmex
