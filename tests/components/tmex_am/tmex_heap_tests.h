// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "tmex_aw_tests.h"
#include <tmex_heap.h>

namespace {
using Heap = tmex::TilerHeap;

struct HeapMemory {
    static constexpr uint64_t context = 0x800000004000ULL, tile = 0x3000, desc = 0x3200;
    static constexpr size_t size = 128 * 1024, payload = size - 64;
    static constexpr uint64_t a = 0x800000010000ULL, b = a + size, c = b + size;
    static constexpr uint64_t pages = size >> 12;
    uint64_t head = 0, descriptor[4] = {(uint64_t(size) << 32) | 0x29, a, a + 64, a + size};
    uint64_t completed[2] {}, pointer = desc;
    std::vector<uint8_t> data = std::vector<uint8_t>(3 * size);
    bool writable = true;
    unsigned writes = 0;

    bool operator()(uint64_t va, void* p, size_t n, bool store, bool exec)
    {
        if (exec || (store && !writable)) return false;
        uint8_t* addr;
        if (va == context && n == 8) addr = reinterpret_cast<uint8_t*>(&head);
        else if (va >= desc && n <= 32 && va - desc <= 32 - n)
            addr = reinterpret_cast<uint8_t*>(descriptor) + (va - desc);
        else if (va == tile + 24 && n == 8 && !store) addr = reinterpret_cast<uint8_t*>(&pointer);
        else if (va == tile + 40 && n == 16) addr = reinterpret_cast<uint8_t*>(completed);
        else if (va >= a && n <= data.size() && va - a <= data.size() - n)
            addr = data.data() + (va - a);
        else return false;
        if (store) {
            ++writes;
            std::memcpy(addr, p, n);
        } else std::memcpy(p, addr, n);
        return true;
    }

    void link(uint64_t va, uint64_t next) { std::memcpy(data.data() + (va - a), &next, 8); }
    uint64_t link(uint64_t va)
    {
        uint64_t next;
        std::memcpy(&next, data.data() + (va - a), 8);
        return next;
    }
};

TEST(TmexHeap, PreallocatedChainAndReuseWithChunkBoundaries)
{
    HeapMemory m;
    m.link(m.a, m.b | m.pages);
    m.link(m.b, m.c | m.pages);
    std::vector<uint8_t> bytes(m.payload * 2 + 16, 0x5a);
    for (unsigned pass = 0; pass < 2; ++pass) {
        Heap heap;
        ASSERT_TRUE(heap.begin(m, m.context));
        ASSERT_EQ(heap.reserve(m, m.tile, bytes.size()), Heap::Result::Ready);
        EXPECT_EQ(m.head, 0u);
        ASSERT_TRUE(heap.append(m, bytes.data(), bytes.size()));
        EXPECT_EQ(m.descriptor[1], pass ? m.a : m.c);
        EXPECT_EQ(m.descriptor[2], m.descriptor[1] + 80);
        EXPECT_EQ(m.descriptor[3], m.descriptor[1] + m.size);
        for (unsigned n = 0; n < 3; ++n) {
            EXPECT_EQ(m.data[n * m.size + 63], 0u);
            EXPECT_EQ(m.data[n * m.size + 64], 0x5au);
        }
        ASSERT_TRUE(heap.finish(m));
        const uint64_t first = m.b | m.pages, last = (pass ? m.c : m.a) | m.pages;
        EXPECT_EQ(m.completed[0], first);
        EXPECT_EQ(m.completed[1], last);
        uint8_t out[2] {};
        ASSERT_TRUE(heap.read(m, m.payload - 1, out, 2));
        EXPECT_EQ(out[0], 0x5a);
        EXPECT_EQ(out[1], 0x5a);
        EXPECT_FALSE(heap.read(m, bytes.size() - 1, out, 2));
        EXPECT_FALSE(heap.recycle(m, last, first));
        EXPECT_EQ(m.head, 0u);
        ASSERT_TRUE(heap.recycle(m, first, last));
        EXPECT_EQ(m.descriptor[2], m.descriptor[1] + 64);
        EXPECT_EQ(m.head, first);
        EXPECT_EQ(m.link(m.b), last);
        EXPECT_FALSE(heap.recycle(m, first, last));
        EXPECT_FALSE(heap.read(m, 0, out, 2));
    }
}

TEST(TmexHeap, IncrementalPassRecyclesChunksGrantedBeforeDenial)
{
    HeapMemory m;
    Heap heap;
    const size_t primitive = 3 * 32, bytes = 12312 * 32;
    unsigned primitives;
    ASSERT_TRUE(heap.begin(m, m.context));
    ASSERT_EQ(heap.reserve(m, m.tile, bytes), Heap::Result::Grow);
    ASSERT_EQ(heap.reserve(m, m.tile, bytes, m.b | m.pages), Heap::Result::Grow);
    ASSERT_TRUE(heap.split(m, primitive, primitives));
    EXPECT_EQ(primitives, 2 * m.payload / primitive);
    std::vector<uint8_t> data(primitive * primitives, 0x6f);
    ASSERT_TRUE(heap.append(m, data.data(), data.size()));
    ASSERT_TRUE(heap.finish(m));
    ASSERT_TRUE(heap.recycle(m, m.a | m.pages, m.a | m.pages));
    EXPECT_EQ(m.head, m.a | m.pages);
    EXPECT_EQ(m.descriptor[1], m.b);
    Heap next;
    ASSERT_TRUE(next.begin(m, m.context));
    ASSERT_EQ(next.reserve(m, m.tile, bytes - data.size()), Heap::Result::Ready);
    EXPECT_EQ(m.head, 0u);
    EXPECT_EQ(m.descriptor[1], m.a);
}

TEST(TmexHeap, RefuseIncrementalPassWithoutProgressOrOnStaleDescriptor)
{
    for (unsigned mode = 0; mode < 3; ++mode) {
        HeapMemory m;
        Heap heap;
        unsigned primitives;
        ASSERT_TRUE(heap.begin(m, m.context));
        if (mode) ASSERT_EQ(heap.reserve(m, m.tile, m.size), Heap::Result::Grow);
        if (mode == 2) m.descriptor[1] = m.b;
        EXPECT_FALSE(heap.split(m, mode == 1 ? 0 : 96, primitives));
        EXPECT_FALSE(heap.finish(m));
        EXPECT_EQ(m.writes, 0u);
    }
}

TEST(TmexHeap, RequestOneNewMappingPerExhaustion)
{
    HeapMemory m;
    Heap heap;
    const auto bytes = m.payload * 2 + 1;
    ASSERT_TRUE(heap.begin(m, m.context));
    ASSERT_EQ(heap.reserve(m, m.tile, bytes), Heap::Result::Grow);
    EXPECT_EQ(m.writes, 0u);
    ASSERT_EQ(heap.reserve(m, m.tile, bytes, m.b | m.pages), Heap::Result::Grow);
    EXPECT_EQ(heap.length(), 0u);
    ASSERT_EQ(heap.reserve(m, m.tile, bytes, m.c | m.pages), Heap::Result::Ready);
    std::vector<uint8_t> packets(bytes, 0xff);
    ASSERT_TRUE(heap.append(m, packets.data(), bytes));
    ASSERT_TRUE(heap.finish(m));
    m.link(m.b, m.c | m.pages); // A third-party write replaced the interior link.
    EXPECT_FALSE(heap.recycle(m, m.completed[0], m.completed[1]));
    EXPECT_EQ(m.head, 0u);
}

TEST(TmexHeap, AbortDuringGrowthPreservesTheResidentChain)
{
    HeapMemory m;
    {
        Heap pending;
        ASSERT_TRUE(pending.begin(m, m.context));
        ASSERT_EQ(pending.reserve(m, m.tile, 2 * m.size), Heap::Result::Grow);
        ASSERT_EQ(pending.reserve(m, m.tile, 2 * m.size, m.b | m.pages), Heap::Result::Grow);
        // No cleanup writes after a CSG termination. Linux retains both BOs.
    }
    EXPECT_EQ(m.descriptor[1], m.b);
    EXPECT_EQ(m.link(m.b), m.a | m.pages);
    EXPECT_EQ(m.link(m.a), 0u);
    {
        Heap replacement;
        ASSERT_TRUE(replacement.begin(m, m.context));
        ASSERT_EQ(replacement.reserve(m, m.tile, m.size), Heap::Result::Ready);
        std::vector<uint8_t> bytes(m.size, 0x5a);
        ASSERT_TRUE(replacement.append(m, bytes.data(), bytes.size()));
        ASSERT_TRUE(replacement.finish(m));
        // Terminate before FINISH_FRAGMENT, with a partially used chunk.
    }
    Heap final_pass;
    ASSERT_TRUE(final_pass.begin(m, m.context));
    ASSERT_EQ(final_pass.reserve(m, m.tile, m.size), Heap::Result::Ready);
    ASSERT_TRUE(final_pass.finish(m));
    ASSERT_TRUE(final_pass.recycle(m, m.completed[0], m.completed[1]));
    EXPECT_EQ(m.descriptor[1], m.b);
    EXPECT_EQ(m.link(m.b), 0u);
    EXPECT_EQ(m.head, m.a | m.pages);
}

TEST(TmexHeap, InterruptedLinkUpdatesNeverReplayOrDoubleOwnAChunk)
{
    enum Path { Initial, Reuse, Grant, Return };
    for (Path path : {Initial, Reuse, Grant, Return}) {
        unsigned stores = path == Return ? 4 : path == Grant ? 2 : 3;
        for (unsigned stop = 1; stop <= stores; ++stop) {
            for (bool committed : {false, true}) {
                SCOPED_TRACE(::testing::Message() << path << "/" << stop << "/" << committed);
                HeapMemory m;
                Heap heap;
                ASSERT_TRUE(heap.begin(m, m.context));
                if (path == Reuse) m.head = m.b | m.pages;
                else if (path == Grant) {
                    ASSERT_EQ(heap.reserve(m, m.tile, m.size), Heap::Result::Grow);
                } else m.link(m.a, m.b | m.pages);
                if (path == Return) {
                    ASSERT_EQ(heap.reserve(m, m.tile, m.size), Heap::Result::Ready);
                    ASSERT_TRUE(heap.finish(m));
                }

                // Fail on either side of one DMA write. A cancelled worker
                // cannot roll back or retry through the old address space.
                unsigned count = 0;
                bool stopped = false;
                auto dma = [&](uint64_t va, void* p, size_t n, bool wr, bool exec) {
                    EXPECT_FALSE(stopped);
                    if (wr && ++count == stop) {
                        if (committed) EXPECT_TRUE(m(va, p, n, wr, exec));
                        stopped = true;
                        return false;
                    }
                    return m(va, p, n, wr, exec);
                };
                if (path == Return) {
                    ASSERT_FALSE(heap.recycle(dma, m.completed[0], m.completed[1]));
                } else {
                    const uint64_t supplied = path == Grant ? m.b | m.pages : 0;
                    ASSERT_EQ(heap.reserve(dma, m.tile, m.size, supplied), Heap::Result::Fault);
                }
                ASSERT_TRUE(stopped);
                EXPECT_EQ(heap.reserve(dma, m.tile, m.size), Heap::Result::Fault);
                EXPECT_FALSE(heap.append(dma, m.data.data(), 1));
                EXPECT_FALSE(heap.finish(dma));
                EXPECT_FALSE(heap.recycle(dma, m.completed[0], m.completed[1]));

                // A detached BO can remain owned solely by Linux. All links
                // that a replacement group can see must remain disjoint.
                unsigned seen = 0;
                for (auto root : {m.descriptor[1] | m.pages, m.head}) {
                    for (uint64_t link = root; link; link = m.link(link & ~4095ULL)) {
                        ASSERT_TRUE(link == (m.a | m.pages) || link == (m.b | m.pages));
                        unsigned bit = link == (m.a | m.pages) ? 1 : 2;
                        ASSERT_FALSE(seen & bit);
                        seen |= bit;
                    }
                }
                Heap fresh;
                ASSERT_TRUE(fresh.begin(m, m.context));
                EXPECT_EQ(fresh.reserve(m, m.tile, m.size),
                          seen == 3 ? Heap::Result::Ready : Heap::Result::Grow);
            }
        }
    }
}

TEST(TmexHeap, RejectStaleGrantAndChangedResidentBeforeSplicing)
{
    for (unsigned mode = 0; mode < 5; ++mode) {
        SCOPED_TRACE(mode);
        HeapMemory m;
        Heap heap;
        ASSERT_TRUE(heap.begin(m, m.context));
        if (mode) ASSERT_EQ(heap.reserve(m, m.tile, m.size), Heap::Result::Grow);
        if (mode == 1) m.pointer += 32;
        if (mode == 2) m.descriptor[1] = m.c;
        if (mode == 3) m.head = m.b | m.pages;
        EXPECT_EQ(heap.reserve(m, m.tile, m.size + (mode == 4), m.b | m.pages),
                  Heap::Result::Fault);
        EXPECT_FALSE(heap.finish(m));
        EXPECT_EQ(m.writes, 0u);
    }
}

TEST(TmexHeap, CursorFaultDoesNotAdvanceHostPacketCount)
{
    HeapMemory m;
    Heap heap;
    ASSERT_TRUE(heap.begin(m, m.context));
    ASSERT_EQ(heap.reserve(m, m.tile, 1), Heap::Result::Ready);
    uint8_t byte = 0x7f;
    auto dma = [&](uint64_t va, void* p, size_t n, bool wr, bool exec) {
        return !(wr && va == m.desc + 16) && m(va, p, n, wr, exec);
    };
    EXPECT_FALSE(heap.append(dma, &byte, 1));
    EXPECT_EQ(m.data[64], byte);
    EXPECT_EQ(heap.length(), 0u);
    EXPECT_FALSE(heap.append(m, &byte, 1));
    EXPECT_FALSE(heap.finish(m));
    EXPECT_EQ(m.writes, 1u);
}

TEST(TmexHeap, RejectBadLinksAndUnmappedOrReadOnlyChunks)
{
    HeapMemory m;
    for (uint64_t link : {m.a | m.pages, (m.a + 4096) | m.pages, m.b | 1, m.b,
                          m.c + m.size + m.pages, (uint64_t(1) << 48) | m.pages}) {
        Heap heap;
        m.link(m.a, link);
        ASSERT_TRUE(heap.begin(m, m.context));
        EXPECT_EQ(heap.reserve(m, m.tile, m.size), Heap::Result::Fault);
    }
    m.link(m.a, m.b | m.pages);
    m.link(m.b, m.a | m.pages);
    Heap cycle;
    ASSERT_TRUE(cycle.begin(m, m.context));
    EXPECT_EQ(cycle.reserve(m, m.tile, m.size), Heap::Result::Fault);
    m.writable = false;
    Heap ro;
    ASSERT_TRUE(ro.begin(m, m.context));
    ASSERT_EQ(ro.reserve(m, m.tile, 1), Heap::Result::Ready);
    uint8_t byte = 42;
    EXPECT_FALSE(ro.append(m, &byte, 1));
    EXPECT_EQ(m.writes, 0u);
}

TEST_F(TmexTiler, PartialTriangleListsDoNotReplayOrSkipIndices)
{
    HeapMemory m;
    sr[33] = 4104;
    sr[40] = m.tile;
    sr[48] = 0x10000;
    sr[50] = sr[33] * 2;
    unsigned reads = 0;
    auto dma = [&](uint64_t va, void* p, size_t n, bool store, bool exec) {
        if (!store && !exec && n == 2 && va >= sr[48] && va < sr[48] + sr[50]) {
            EXPECT_EQ(va, sr[48] + 2 * reads);
            va = 0x600 + 2 * (reads++ % 6);
        }
        return m(va, p, n, store, exec) || (*this)(va, p, n, store, exec);
    };
    ASSERT_TRUE(tiler.heap.begin(dma, m.context));
    ASSERT_EQ(tiler.reserve(dma, sr, 0), Heap::Result::Grow);
    unsigned prefix;
    ASSERT_TRUE(tiler.split(dma, sr, idvs, prefix));
    ASSERT_EQ(prefix, 4092u);
    ASSERT_TRUE(tiler.draw(dma, sr, idvs, nullptr, 0, prefix));
    ASSERT_EQ(reads, prefix);
    ASSERT_TRUE(tiler.heap.finish(dma));
    ASSERT_TRUE(tiler.heap.recycle(dma, 0, 0));
    tmex::Tiler next;
    ASSERT_TRUE(next.heap.begin(dma, m.context));
    ASSERT_EQ(next.reserve(dma, sr, 0, prefix), Heap::Result::Ready);
    ASSERT_TRUE(next.draw(dma, sr, idvs, nullptr, prefix));
    EXPECT_EQ(reads, sr[33]);
    EXPECT_EQ(next.heap.length(), (sr[33] - prefix) * 32u);
}

TEST_F(TmexTiler, PartialFanCarriesShadedVerticesAndPrimitiveId)
{
    HeapMemory m;
    constexpr uint64_t fan = idvs | 4; // Triangle fan, 16-bit indices
    sr[33] = 4095;
    sr[40] = m.tile;
    sr[48] = 0x10000;
    sr[50] = sr[33] * 2;
    unsigned reads = 0;
    auto dma = [&](uint64_t va, void* p, size_t n, bool store, bool exec) {
        if (!store && !exec && n == 2 && va >= 0x10000 && va < 0x10000 + sr[50]) {
            EXPECT_EQ(va, sr[48] + 2 * reads);
            // Triangles 4091 and 4092 form a quad. All others degenerate.
            const uint16_t index = reads == 0 ? 0 : reads < 4093 ? 1 : reads - 4091;
            std::memcpy(p, &index, 2);
            ++reads;
            return true;
        }
        return m(va, p, n, store, exec) || (*this)(va, p, n, store, exec);
    };
    auto pixel = [&](unsigned x, unsigned y, const tmex::GraphicsState::Target& target) {
        ++count[y * 4 + x];
        std::memcpy(rgba + y * 4 + x, target.color, 4);
        return true;
    };
    ASSERT_TRUE(tiler.heap.begin(dma, m.context));
    ASSERT_EQ(tiler.reserve(dma, sr, 0), Heap::Result::Grow);
    unsigned prefix;
    ASSERT_TRUE(tiler.split(dma, sr, fan, prefix));
    ASSERT_EQ(prefix, 4094u);
    ASSERT_TRUE(tiler.draw(dma, sr, fan, nullptr, 0, prefix));
    ASSERT_EQ(reads, prefix);
    ASSERT_TRUE(tiler.heap.finish(dma));
    ASSERT_TRUE(tiler.rasterize(dma, 4, 4, pixel));
    ASSERT_TRUE(tiler.heap.recycle(dma, 0, 0));

    // Only one new vertex remains. Re-fetching either shared vertex
    // now gives an invalid clip W. Blue must be zero for primitive 4092.
    std::memset(mem + 0x800 / 4, 0, 3 * 32);
    mem[0x224 / 4] |= 1u << 6;
    const uint64_t fs[] = {
        0x37100244ba000000ULL, 0x006c06fffff00406ULL, // LD_VAR and IADD_IMM r6, r6, -4092
        0x0060040000590006ULL, 0x3f1b0284320000f0ULL, // U32_TO_F32 r4, r6 and BLEND
    };
    std::memcpy(mem + 0x500 / 4, fs, sizeof(fs));
    auto next = tiler.next_pass();
    ASSERT_TRUE(next->heap.begin(dma, m.context));
    EXPECT_EQ(next->reserve(dma, sr, 0), Heap::Result::Fault);
    --sr[33];
    EXPECT_EQ(next->reserve(dma, sr, 0, prefix), Heap::Result::Fault);
    ++sr[33];
    sr[51] = 0;
    EXPECT_EQ(next->reserve(dma, sr, 0, prefix), Heap::Result::Fault);
    sr[51] = 16;
    ASSERT_EQ(next->reserve(dma, sr, 0, prefix), Heap::Result::Ready);
    ASSERT_TRUE(next->draw(dma, sr, fan, nullptr, prefix));
    EXPECT_EQ(next->heap.length(), 3u * 32);
    EXPECT_EQ(reads, sr[33]);

    // A new triangle list in this same pass must not inherit a hub or
    // rim. Use a degenerate triangle to leave the gradient unchanged.
    sr[33] = 3;
    sr[48] = 0x600;
    sr[50] = 6;
    const uint16_t list[] = {3, 3, 3};
    std::memcpy(mem + 0x600 / 4, list, sizeof(list));
    ASSERT_EQ(next->reserve(dma, sr, 0), Heap::Result::Ready);
    ASSERT_TRUE(next->draw(dma, sr, idvs));
    EXPECT_EQ(next->heap.length(), 6u * 32);
    ASSERT_TRUE(next->heap.finish(dma));
    ASSERT_TRUE(next->rasterize(dma, 4, 4, pixel));
    ASSERT_TRUE(next->heap.recycle(dma, 0, 0));
    for (unsigned i = 0; i < 16; ++i) {
        EXPECT_EQ(count[i], 1u);
        EXPECT_EQ(rgba[i], 0xff000000u | ((2 * (i % 4) + 1) * 255 + 4) / 8 |
                           ((((2 * (i / 4) + 1) * 255 + 4) / 8) << 8));
    }
}

TEST_F(TmexTiler, PartialFanWaitsForOneCompleteTriangle)
{
    for (unsigned room : {0u, 1u, 2u, 3u}) {
        HeapMemory m;
        tmex::Tiler t;
        sr[40] = m.tile;
        sr[33] = 4095;
        std::vector<uint8_t> previous(m.payload - room * 32);
        ASSERT_TRUE(t.heap.begin(m, m.context));
        ASSERT_EQ(t.heap.reserve(m, m.tile, previous.size()), Heap::Result::Ready);
        ASSERT_TRUE(t.heap.append(m, previous.data(), previous.size()));
        ASSERT_EQ(t.reserve(m, sr, 0), Heap::Result::Grow);
        unsigned prefix;
        ASSERT_TRUE(t.split(m, sr, idvs | 4, prefix));
        EXPECT_EQ(prefix, room < 3 ? 0u : 3u);
        EXPECT_EQ(t.heap.length(), previous.size());
    }
}

TEST_F(TmexTiler, FragmentShadingReadsGuestHeapPackets)
{
    HeapMemory m;
    auto dma = [&](uint64_t va, void* p, size_t n, bool store, bool exec) {
        return m(va, p, n, store, exec) || (*this)(va, p, n, store, exec);
    };
    sr[40] = m.tile;
    ASSERT_TRUE(tiler.heap.begin(dma, m.context));
    ASSERT_EQ(tiler.reserve(dma, sr, 0), Heap::Result::Ready);
    ASSERT_TRUE(tiler.draw(dma, sr, idvs));
    ASSERT_TRUE(tiler.heap.finish(dma));
    EXPECT_EQ(tiler.heap.length(), 6 * 32u);
    // Change only the varying data between the jobs, leaving positions intact.
    const float red[] = {1, 0, 0, 1};
    for (unsigned i = 0; i < 6; ++i)
        std::memcpy(m.data.data() + 64 + i * 32 + 16, red, sizeof(red));
    unsigned pixels = 0;
    auto pixel = [&](unsigned, unsigned, const tmex::GraphicsState::Target& t) {
        ++pixels;
        return t.color[0] == 255 && !t.color[1] && !t.color[2] && t.color[3] == 255;
    };
    ASSERT_TRUE(tiler.rasterize(dma, 4, 4, pixel));
    EXPECT_EQ(pixels, 16u);
    EXPECT_TRUE(tiler.heap.recycle(dma, 0, 0));
}

class TmexHeapQueue : public TmexFirmwareStreams {
protected:
    HeapMemory m;
    static constexpr unsigned ci = 4096, co = 7168, input = ci + 64, output = co + 64;

    void prepare()
    {
        ring[0][0] = 0x0148000000000000ULL | m.context;
        ring[0][1] = 0x3000480000000000ULL; // HEAP_SET
        ring[0][2] = 0x220000000000000fULL; // REQ_RESOURCE
        ring[0][3] = 0x3100000000000000ULL; // VT_START
        ring[0][4] = 0x0128000000000000ULL | m.tile;
        ring[0][5] = 0x0221000000001008ULL; // 4104 vertices
        ring[0][6] = 0x0233000000000010ULL;
        ring[0][7] = 0x023a00000001ffffULL;
        ring[0][8] = 0x0c00000200000208ULL;
    }

public:
    bool operator()(unsigned as, uint64_t va, void* p, size_t n, bool store, bool exec)
    {
        return (as == 1 && m(va, p, n, store, exec)) ||
               TmexFirmwareStreams::operator()(as, va, p, n, store, exec);
    }

    void check_request(uint32_t previous = 0)
    {
        EXPECT_EQ(page[output], previous ^ tmex::HeapGrowth::oom);
        EXPECT_EQ(page[output + 48], 1u);
        EXPECT_EQ(page[output + 49], 0u);
        EXPECT_EQ(page[output + 51], 0u);
        EXPECT_EQ(page[output + 52], uint32_t(m.context));
        EXPECT_EQ(page[output + 53], m.context >> 32);
        EXPECT_EQ(page[co + 3], 1u);
        EXPECT_EQ(page[2048 + 256] ^ page[1024 + 256], 1u);
        EXPECT_EQ(page[2048 + 68] ^ page[1024 + 68], 1u);
        EXPECT_EQ(page[13312], 0u);
        EXPECT_EQ(m.writes, 0u);
        uint32_t irq = 0;
        ASSERT_TRUE(aw.access(0x1000, false, irq));
        EXPECT_TRUE(irq & 1);
    }
};

TEST_F(TmexHeapQueue, ChannelWaitsForAckThenSignalsDeniedGrowth)
{
    prepare();
    auto& ch = start(0, 9);
    ASSERT_TRUE(aw.execute(*this, ch, 1));
    ASSERT_EQ(ch.irq, tmex::Channel::TRAP);
    ch.bindings[2] = 0x80000000;
    ch.irq = 0;
    ASSERT_TRUE(aw.execute(*this, ch, 2));
    check_request();
    EXPECT_FALSE(ch.ready);
    EXPECT_EQ(bank.heap_waiters(), 1u);
    EXPECT_EQ(ch.irq, 0u);
    ASSERT_TRUE(aw.execute(*this, ch, 3));
    check_request();
    page[input] = tmex::HeapGrowth::oom; // Both response pointers are zero.
    page[ci + 3] = 1;
    ASSERT_TRUE(aw.execute(*this, ch, 4));
    EXPECT_TRUE(page[output] & (1u << 30));
    EXPECT_EQ(page[output + 33], 0x60u);
    EXPECT_EQ(page[co + 3], 0u);
    EXPECT_FALSE(ch.ready);
    EXPECT_EQ(bank.heap_waiters(), 0u);
    EXPECT_EQ(page[13312], 0u);
    ASSERT_TRUE(aw.execute(*this, ch, 5)); // A stale retry cannot replay the CALL.
    EXPECT_EQ(ch.irq, 0u);
    EXPECT_EQ(page[13312], 0u);
}

TEST_F(TmexHeapQueue, OneDrawCanBlockTwiceWithoutReplayingTheFirstGrant)
{
    prepare();
    ring[0][5] = 0x0221000000002004ULL; // 8196 vertices need three chunks.
    auto& ch = start(0, 9);
    ASSERT_TRUE(aw.execute(*this, ch, 1));
    ch.bindings[2] = 0x80000000;
    ch.irq = 0;
    ASSERT_TRUE(aw.execute(*this, ch, 2));
    check_request();
    uint64_t pair[] = {m.b | m.pages, m.b | m.pages};
    std::memcpy(page.data() + input + 8, pair, sizeof(pair));
    page[input] = page[output];
    page[ci + 3] = page[co + 3];
    ASSERT_TRUE(aw.execute(*this, ch, 3));
    ASSERT_TRUE(ch.waiting_heap);
    EXPECT_EQ(page[input] ^ page[output], tmex::HeapGrowth::oom);
    EXPECT_EQ(page[ci + 3] ^ page[co + 3], 1u);
    EXPECT_EQ(m.descriptor[1], m.b);
    EXPECT_EQ(m.link(m.b), m.a | m.pages);
    const unsigned writes = m.writes;
    ASSERT_TRUE(aw.execute(*this, ch, 4)); // The previous grant is still in the mailbox.
    ASSERT_TRUE(ch.waiting_heap);
    EXPECT_EQ(m.writes, writes);
    std::memset(page.data() + input + 8, 0, sizeof(pair));
    page[input] = page[output];
    page[ci + 3] = page[co + 3];
    ASSERT_TRUE(aw.execute(*this, ch, 5));
    EXPECT_FALSE(ch.waiting_heap);
    EXPECT_EQ(page[output + 33], 0x60u);
    EXPECT_EQ(page[13312], 0u);
    EXPECT_EQ(m.writes, writes);
    EXPECT_EQ(m.link(m.b), m.a | m.pages);
}

TEST_F(TmexHeapQueue, TerminateDuringOomPublicationStopsFurtherDma)
{
    prepare();
    auto& ch = start(0, 9);
    ASSERT_TRUE(aw.execute(*this, ch, 1));
    ch.bindings[2] = 0x80000000;
    ch.irq = 0;
    const auto before = aw.group_epoch(0);
    bool stopped = false;
    auto dma = [&](unsigned as, uint64_t va, void* p, size_t n, bool store, bool exec) {
        EXPECT_FALSE(stopped);
        if (!as && store && va == 0x04000000 + 4 * output + 192) {
            aw.terminate(0);
            bank.terminate(0);
            stopped = true;
            return false;
        }
        return (*this)(as, va, p, n, store, exec);
    };
    ASSERT_TRUE(aw.execute(dma, ch, 2));
    EXPECT_TRUE(stopped);
    EXPECT_NE(aw.group_epoch(0), before);
    EXPECT_EQ(bank.heap_waiters(), 0u);
    EXPECT_EQ(page[co + 3], 0u);
    EXPECT_EQ(page[output], 0u);
    EXPECT_EQ(page[13312], 0u);
}

TEST_F(TmexHeapQueue, SecondDenialTogglesBothPreviouslyAcknowledgedEvents)
{
    prepare();
    auto& ch = start(0, 9);
    constexpr uint32_t fatal = 1u << 30;
    page[input] = page[output] = fatal | tmex::HeapGrowth::oom;
    ASSERT_TRUE(aw.execute(*this, ch, 1));
    ch.bindings[2] = 0x80000000;
    ch.irq = 0;
    ASSERT_TRUE(aw.execute(*this, ch, 2));
    check_request(page[input]);
    page[input] = page[output];
    page[ci + 3] = 1;
    ASSERT_TRUE(aw.execute(*this, ch, 3));
    EXPECT_EQ(page[input] ^ page[output], fatal);
    EXPECT_EQ(page[output + 33], 0x60u);
    EXPECT_EQ(page[13312], 0u);
}

TEST_F(TmexHeapQueue, FunctionalSchedulerRejectsMismatchedGrowthReply)
{
    aw.reset();
    aw.set_window(true, 1);
    page = {};
    tmex_m7_layout(page);
    ASSERT_TRUE(aw.service(*this, 0x3100, 2));
    page[1024 + 6] = page[1024 + 64] = page[1024 + 128] = page[1024 + 384] = 1;
    page[ci] = 1;
    page[ci + 20] = 1u << 28;
    ASSERT_TRUE(aw.service(*this, 0x80000, 1));
    page[ci] = page[co];
    page[1024 + 256] = page[2048 + 256];
    page[1024 + 68] = page[2048 + 68];
    prepare();
    start(0, 9);
    constexpr uint32_t fatal = 1u << 30;
    page[input] = page[output] = fatal; // A prior group acknowledged its fatal.
    ASSERT_TRUE(aw.service(*this, 0x90000, 1));
    check_request(fatal);
    page[input] = page[output];
    page[input + 8] = 0x30020;
    page[input + 10] = 0x40020;
    ASSERT_TRUE(aw.service(*this, 0x90000, 1));
    EXPECT_EQ(page[input] ^ page[output], fatal);
    EXPECT_EQ(page[output + 33], 0x60u);
    EXPECT_EQ(page[13312], 0u);
    page[input] = page[output];
    ring[0][0] = 0;
    ASSERT_TRUE(aw.service(*this, 0x90000, 1));
    EXPECT_EQ(page[input], page[output]); // No retry before termination.
    EXPECT_EQ(page[13312], 0u);
}

TEST(TmexHeap, DoorbellWakeTracksOnlyLiveWaiters)
{
    tmex::Channels channels;
    auto& ch = channels.streams[2];
    ch.stream = 0x101;
    ch.command = 2;
    ch.waiting_heap = true;
    const auto latched = channels.heap_waiters();
    ASSERT_EQ(latched, 4u);
    ch.command = 4;
    EXPECT_EQ(channels.heap_waiters(), 0u);
    ch.command = 2;
    channels.terminate(0);
    EXPECT_EQ(channels.heap_waiters(), latched);
    channels.terminate(1);
    EXPECT_EQ(channels.heap_waiters() & latched, 0u);
    ch.waiting_heap = true;
    uint32_t replacement = 0x100;
    ASSERT_TRUE(ch.access(0x34000, true, replacement));
    EXPECT_EQ(channels.heap_waiters(), 0u);
    ch.waiting_heap = true;
    uint32_t save = 6;
    ASSERT_TRUE(ch.access(0x34020, true, save));
    EXPECT_FALSE(ch.waiting_heap);
}
} // namespace
