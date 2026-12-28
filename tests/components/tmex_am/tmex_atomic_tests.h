// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <cstring>
#include <gtest/gtest.h>
#include <tmex_atomic.h>

namespace {

class TmexAtomic : public ::testing::Test
{
protected:
    uint32_t r[64] {};
    uint64_t cell = 0, cell_addr = 0;
    unsigned reads = 0, writes = 0;
    bool deny_store = false;

    bool run(uint64_t word)
    {
        auto pair = [&](unsigned index, uint64_t& address) {
            unsigned reg = word & 127;
            if (index || (reg & 1) || reg >= 64) return false;
            address = r[reg] | (uint64_t(r[reg + 1]) << 32);
            return true;
        };
        auto access = [&](uint64_t addr, void* data, size_t bytes, bool store, bool exec) {
            if (store) ++writes;
            else ++reads;
            if (addr != cell_addr || (bytes != 4 && bytes != 8) || exec || (store && deny_store))
                return false;
            if (store) std::memcpy(&cell, data, bytes);
            else std::memcpy(data, &cell, bytes);
            return true;
        };
        return tmex::execute_atomic(tmex::v15::decode(word), word, r, (word >> 40) & 255,
                                    64, pair, pair, access, cell_addr + 16);
    }
};

TEST_F(TmexAtomic, MesaAssemblerAndOldValue)
{
    // Panfrost valhall/test/assembler-cases-v15.txt
    cell = 0x12345678ffffffffULL;
    ASSERT_TRUE(run(0x07280c0100000032ULL)); // ATOM1_RETURN.i32.ainc
    EXPECT_EQ(r[12], UINT32_MAX);
    EXPECT_EQ(cell, 0x1234567800000000ULL);
    ASSERT_TRUE(run(0x072c0c8102000032ULL)); // ATOM.i32.aadd
    EXPECT_EQ(cell, 0x12345678ffffffffULL);
    r[12] = 37;
    ASSERT_TRUE(run(0x07240cc10f370030ULL)); // ATOM_RETURN.i32.axchg
    EXPECT_EQ(r[55], UINT32_MAX);
    EXPECT_EQ(r[12], 37u);
    EXPECT_EQ(cell, 0x1234567800000025ULL);
    ASSERT_TRUE(run(0x0328000000000032ULL)); // ATOM1 without a return
    EXPECT_EQ(r[0], 0u);
    EXPECT_EQ(uint32_t(cell), 38u);
}

TEST_F(TmexAtomic, GlobalIndexAndAddressCarry)
{
    // A byte offset above 127 crosses the low 32-bit word of the GPU VA.
    cell_addr = 0x100000000ULL;
    r[50] = 0xffffff04;
    for (unsigned index = 0; index < 2048; ++index) {
        ASSERT_TRUE(run(0x03280c010000fc32ULL));
        ASSERT_EQ(r[12], index);
    }
    EXPECT_EQ(cell, 2048u);
    EXPECT_EQ(reads, 2048u);
    EXPECT_EQ(writes, 2048u);
}

TEST_F(TmexAtomic, Arithmetic)
{
    for (unsigned wide : {0u, 1u}) {
        const uint64_t sign = wide ? 1ULL << 63 : 1ULL << 31;
        const uint64_t initial = sign + 6;
        r[12] = 3;
        const uint64_t op = wide ? 0x03240cca200e0032ULL : 0x03240cc1000e0032ULL;
        const uint64_t results[] = { initial, 3, 3, initial, 2, sign + 7, sign + 5, 3 };
        for (unsigned i = 0; i < 8; ++i) {
            cell = initial;
            ASSERT_TRUE(run(op | (uint64_t(8 + i) << 24)));
            EXPECT_EQ(cell, results[i]);
            EXPECT_EQ(r[14] | (uint64_t(r[15]) << 32), initial);
        }
        const uint64_t implicit = wide ? 0x03280c0220000032ULL : 0x03280c0100000032ULL;
        const uint64_t one_results[] = { initial + 1, initial - 1, initial, 1, initial + 1 };
        for (unsigned i = 0; i < 5; ++i) {
            cell = initial;
            ASSERT_TRUE(run(implicit | (uint64_t(i) << 24)));
            EXPECT_EQ(cell, one_results[i]);
            EXPECT_EQ(r[12] | (uint64_t(r[13]) << 32), initial);
        }
        r[13] = 0;
    }
    cell = UINT64_MAX;
    r[12] = 2;
    ASSERT_TRUE(run(0x032c0c8222000032ULL)); // ATOM.i64.aadd
    EXPECT_EQ(cell, 1u);
    ASSERT_TRUE(run(0x03240cca220e0032ULL)); // ATOM_RETURN.i64.aadd
    EXPECT_EQ(cell, 3u);
    EXPECT_EQ(r[14], 1u);
    EXPECT_EQ(r[15], 0u);
}

TEST_F(TmexAtomic, CompareExchange)
{
    cell = 8;
    r[12] = 123;
    r[13] = 7;
    ASSERT_TRUE(run(0x03280cc20f0e0032ULL)); // Mesa va_pack.c
    EXPECT_EQ(r[14], 8u);
    EXPECT_EQ(writes, 0u);
    r[13] = 8;
    ASSERT_TRUE(run(0x032c0cc20f0e0032ULL)); // Mesa asm.py
    EXPECT_EQ(cell, 123u);
    EXPECT_EQ(r[14], 8u);
    cell = 0x10000007bULL;
    r[13] = 4;
    r[14] = 123;
    r[15] = 0;
    ASSERT_TRUE(run(0x03280ccc2f0e0032ULL));
    EXPECT_EQ(cell, 0x10000007bULL);
    EXPECT_EQ(r[15], 1u);
    ASSERT_TRUE(run(0x032c0ccc2f0e0032ULL));
    EXPECT_EQ(cell, 0x40000007bULL);
    EXPECT_EQ(r[15], 1u);
}

TEST_F(TmexAtomic, RejectWithoutResult)
{
    EXPECT_FALSE(run(0x03280c0105000032ULL)); // reserved op
    EXPECT_FALSE(run(0x032c0c810f000032ULL)); // exchange must return
    EXPECT_FALSE(run(0x03280c0120000032ULL)); // wrong register count
    EXPECT_FALSE(run(0x03240cca22400032ULL)); // output outside register file
    EXPECT_FALSE(run(0x03283ecc2f0e0032ULL)); // compare operand outside register file
    EXPECT_FALSE(run(0x03280c0220000432ULL)); // unaligned
    r[50] = r[51] = UINT32_MAX;
    EXPECT_FALSE(run(0x03280c0100000132ULL)); // wrapping address
    EXPECT_EQ(reads, 0u);
    cell = 17;
    r[50] = r[51] = 0;
    r[12] = 4;
    EXPECT_FALSE(run(0x03280c0100000832ULL)); // DMA read error
    deny_store = true;
    EXPECT_FALSE(run(0x03280c0100000032ULL)); // DMA write error
    EXPECT_EQ(r[12], 4u);
    EXPECT_EQ(cell, 17u);
    EXPECT_EQ(reads, 2u);
    EXPECT_EQ(writes, 1u);
}

} // namespace
