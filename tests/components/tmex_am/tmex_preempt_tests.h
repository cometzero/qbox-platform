// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <gtest/gtest.h>
#include <tmex_csf.h>

TEST(TmexV15, PreemptAtWorkgroupBoundary)
{
    using tmex::Compute;
    uint64_t ram[16] {
        0x0000000700300018ULL, 64, 0, 0, 112, 0, 0, 0,
        0x273d0080c00000c0ULL, // barrier across a full warp and three more lanes
        0x033d0402000007c0ULL, // LD_GCLK_U64 r4:r5, system timestamp
        0x0060030000200004ULL, // MOV.i32 r3, r4
        0x3f21009c00000000ULL, // STORE.i128.end global x, y, z and timestamp to u0
    };
    uint32_t sr[40] {};
    sr[8] = 32;
    sr[9] = 1u << 24;
    sr[33] = 18;
    sr[37] = 7;
    sr[38] = 11;
    sr[39] = 7;
    unsigned writes[2] {};
    auto access = [&](uint64_t va, void* data, size_t n, bool store, bool) {
        if (n > sizeof(ram) || va > sizeof(ram) - n) return false;
        if (!store) {
            std::memcpy(data, reinterpret_cast<uint8_t*>(ram) + va, n);
            return true;
        }
        if (va != 112 || n != 16) return false;
        uint32_t v[4];
        std::memcpy(v, data, n);
        if (v[3] > 1) return false;
        const unsigned i = writes[v[3]]++;
        return v[0] == i % 133 && v[1] == i / 133 % 11 && v[2] == i / (133 * 11);
    };
    auto run = [&](Compute::Continuation& cursor, unsigned time) {
        return Compute::dispatch(access, sr, sizeof(ram), 16384, 0, {0, time}, &cursor);
    };
    Compute::Continuation first, second;
    ASSERT_EQ(run(first, 0), Compute::PAUSED);
    ASSERT_TRUE(first.active());
    EXPECT_EQ(writes[0], (4096u / 19) * 19);
    const auto budget = first.remaining;
    ASSERT_EQ(run(second, 1), Compute::PAUSED);
    ASSERT_EQ(run(first, 2), Compute::PAUSED);
    EXPECT_LT(first.remaining, budget);
    ASSERT_EQ(run(first, 3), Compute::DONE);
    EXPECT_FALSE(first.active());
    EXPECT_EQ(writes[0], 133u * 11 * 7);

    // A replaced program must not inherit the old cursor or issue another store.
    ram[1] += 8;
    EXPECT_EQ(run(second, 4), Compute::BAD_STREAM);
    EXPECT_FALSE(second.active());
    EXPECT_EQ(writes[1], (4096u / 19) * 19);
}

TEST(TmexV15, ParkAfterAtomicAndResumePartialCollective)
{
    using tmex::Compute;
    uint64_t ram[48] {
        0x0000000100300018ULL, 64, 0, 0, 256, 0, 0, 0,
        0x0329080100005000ULL, // ATOM1_RETURN.i32.ainc r8, [u0 + 80]
        0x0060023000a00008ULL, // WMASK r2, r8
        0x273d0080c00000c0ULL, // BARRIER
        0x0291040020470000ULL, // r4:r5 = u0 + global_id * 4
        0x3f20029900000004ULL, // STORE.i32.end r2, [r4:r5]
    };
    uint32_t sr[40] {};
    sr[8] = 32;
    sr[9] = 1u << 24;
    sr[33] = 18;
    sr[37] = sr[38] = sr[39] = 1;
    unsigned writes = 0, requests = 0;
    bool park = false;
    auto access = [&](uint64_t va, void* data, size_t n, bool store, bool) {
        if (n > sizeof(ram) || va > sizeof(ram) - n) return false;
        auto* p = reinterpret_cast<uint8_t*>(ram) + va;
        if (store) {
            ++writes;
            std::memcpy(p, data, n);
        } else {
            std::memcpy(data, p, n);
            if (va == 336) {
                ++requests;
                park = requests == 2 || requests == 19;
            }
        }
        return true;
    };
    Compute::Continuation saved;
    auto run = [&] { return Compute::dispatch(access, sr, sizeof(ram), 4096, 0, {}, &saved, &park); };
    for (unsigned lane : {1u, 18u}) {
        ASSERT_EQ(run(), Compute::PAUSED);
        ASSERT_TRUE(saved.active());
        ASSERT_EQ(saved.next, 0u);
        ASSERT_EQ(saved.lane, lane);
        ASSERT_EQ(saved.threads.size(), 19u);
        EXPECT_EQ(saved.threads[lane].resume, 72u);
        EXPECT_EQ(saved.threads[lane].regs[8], lane);
        EXPECT_EQ(saved.threads[lane - 1].collective, ram[9]);
        EXPECT_EQ(ram[42], lane + 1);
        EXPECT_EQ(writes, requests);
        park = false;
    }
    ASSERT_EQ(run(), Compute::DONE);
    EXPECT_FALSE(saved.active());
    EXPECT_EQ(writes, 38u);
    EXPECT_EQ(requests, 19u);
    for (unsigned i = 0; i < 19; ++i)
        EXPECT_EQ(uint32_t(ram[32 + i / 2] >> (32 * (i & 1))), i < 16 ? 0xfffeu : 7u);
}

TEST(TmexV15, PreemptLoopAtZeroAndPreserveIssueLimit)
{
    using tmex::Compute;
    uint64_t ram[] {
        0x006c000000000100ULL, // IADD_IMM.i32 r0, r0, #1
        0x2ab80007fffffe00ULL, // BRANCHZ.ne r0, -2
        0, 0, 0x00300018, 0, 0, 0
    };
    uint32_t sr[40] {};
    sr[16] = 32;
    sr[37] = sr[38] = sr[39] = 1;
    auto access = [&](uint64_t va, void* data, size_t n, bool store, bool) {
        if (store || n > sizeof(ram) || va > sizeof(ram) - n) return false;
        std::memcpy(data, reinterpret_cast<uint8_t*>(ram) + va, n);
        return true;
    };
    Compute::Continuation saved;
    auto run = [&] { return Compute::dispatch(access, sr, sizeof(ram), 4096, 0, {}, &saved); };
    EXPECT_EQ(Compute::dispatch(access, sr, sizeof(ram)), Compute::BAD_SHADER);
    ASSERT_EQ(run(), Compute::PAUSED);
    ASSERT_EQ(saved.threads.size(), 1u);
    EXPECT_EQ(saved.threads[0].resume, 0u);
    const unsigned slice = saved.threads[0].steps;
    ASSERT_GT(slice, 0u);
    ASSERT_LT(slice, 32768u);
    for (unsigned issued = slice; issued < 32768; issued += slice) {
        ASSERT_EQ(saved.threads.size(), 1u);
        EXPECT_EQ(saved.threads[0].regs[0], issued / 2);
        EXPECT_EQ(saved.remaining, (1u << 27) - issued);
        ASSERT_EQ(run(), issued + slice < 32768 ? Compute::PAUSED : Compute::BAD_SHADER);
    }
    EXPECT_FALSE(saved.active());

    ASSERT_EQ(run(), Compute::PAUSED);
    ram[5] = 8; // Changing the entry point invalidates even a first-group cursor.
    EXPECT_EQ(run(), Compute::BAD_STREAM);
    EXPECT_FALSE(saved.active());
}
