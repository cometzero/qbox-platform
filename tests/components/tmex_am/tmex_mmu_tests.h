// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <array>
#include <cstring>
#include <gtest/gtest.h>
#include <tmex_mmu.h>
#include <tmex_as.h>

namespace {

class TmexMmu : public testing::Test
{
protected:
    tmex::Mmu mmu;
    std::array<uint8_t, 0x9000> ram {};
    uint8_t data[4] { 1, 2, 3, 4 };

    void put(unsigned offset, uint64_t pte)
    {
        for (unsigned i = 0; i < 8; ++i) ram[offset + i] = uint8_t(pte >> (i * 8));
    }

    void SetUp() override
    {
        mmu.ttbr = 0x1000;
        put(0x1000, 0x2003 | (1ULL << 55)); // Panthor SW_SYNC bit
        put(0x2000, 0x3003);
        put(0x3000, 0x4003);
        put(0x4000, 0x8e43);
        put(0x4008, 0x6e43);
    }

public:
    bool operator()(uint64_t pa, uint8_t* bytes, size_t len, bool write)
    {
        if (pa >= ram.size() || len > ram.size() - pa) return false;
        if (write) std::memcpy(ram.data() + pa, bytes, len);
        else std::memcpy(bytes, ram.data() + pa, len);
        return true;
    }
};

TEST_F(TmexMmu, CrossPageDma)
{
    ASSERT_TRUE(mmu.transfer(*this, 4094, data, 4, true));
    EXPECT_EQ(ram[0x8ffe], 1);
    EXPECT_EQ(ram[0x8fff], 2);
    EXPECT_EQ(ram[0x6000], 3);
    EXPECT_EQ(ram[0x6001], 4);
    put(0x4008, 0);
    EXPECT_FALSE(mmu.transfer(*this, 4094, data, 4, false));
    EXPECT_EQ(mmu.fault, 0x2c3u);
    EXPECT_EQ(mmu.fault_va, 4096u);
    put(0x4008, 0x7e43);
    ASSERT_TRUE(mmu.transfer(*this, 4094, data, 4, false));
    EXPECT_EQ(data[1], 2);
    EXPECT_EQ(data[2], 0);
    EXPECT_EQ(mmu.fault, 0u);
}

TEST_F(TmexMmu, DoorbellTranslations)
{
    unsigned calls = 0;
    auto bus = [&](uint64_t pa, uint8_t* bytes, size_t len, bool write) {
        ++calls;
        return (*this)(pa, bytes, len, write);
    };
    tmex::Mmu::Translations cache;
    put(0x4000, 0x8ec3 | (1ULL << 54));
    ASSERT_TRUE(mmu.transfer(bus, 0, data, 4, false, false, &cache));
    EXPECT_EQ(calls, 5u);
    ram[0x8004] = 37;
    ASSERT_TRUE(mmu.transfer(bus, 4, data, 4, false, false, &cache));
    EXPECT_EQ(calls, 6u);
    EXPECT_EQ(data[0], 37u);
    EXPECT_FALSE(mmu.transfer(bus, 4, data, 4, true, false, &cache));
    EXPECT_EQ(mmu.fault, 0x3cbu);
    EXPECT_FALSE(mmu.transfer(bus, 4, data, 4, false, true, &cache));
    EXPECT_EQ(mmu.fault, 0x1cbu);
    mmu.ttbr = 0x5000;
    EXPECT_FALSE(mmu.transfer(bus, 4, data, 4, false, false, &cache));
    mmu.ttbr = 0x1000;
    put(0x4000, 0x6e43);
    tmex::Mmu::Translations next;
    ASSERT_TRUE(mmu.transfer(bus, 4, data, 4, false, false, &next));
    EXPECT_EQ(data[0], 0u);
}

TEST_F(TmexMmu, AccessPermissions)
{
    put(0x4000, 0x8ec3 | (3ULL << 53));
    EXPECT_FALSE(mmu.transfer(*this, 0, data, 4, true));
    EXPECT_EQ(mmu.fault, 0x3cbu);
    EXPECT_FALSE(mmu.transfer(*this, 0, data, 4, false, true));
    EXPECT_EQ(mmu.fault, 0x1cbu);
    EXPECT_TRUE(mmu.transfer(*this, 0, data, 4, false));
    put(0x4000, 0x8a43);
    EXPECT_FALSE(mmu.transfer(*this, 0, data, 4, false));
    EXPECT_EQ(mmu.fault, 0x2dbu);
    put(0x4000, 0x8e03);
    EXPECT_FALSE(mmu.transfer(*this, 0, data, 4, false));
    mmu.privileged = true;
    EXPECT_TRUE(mmu.transfer(*this, 0, data, 4, false, true));
    put(0x3000, 0x4003 | (1ULL << 62));
    EXPECT_FALSE(mmu.transfer(*this, 0, data, 4, true));
    EXPECT_EQ(mmu.fault, 0x3cbu);
}

TEST_F(TmexMmu, ReducedVaAndBlockMapping)
{
    mmu.va_bits = 39;
    mmu.ttbr = 0x2000;
    put(0x2008, 0x3003);
    put(0x3018, 0xe41);
    const uint64_t va = (1ULL << 30) | (3ULL << 21) | 0x8050;
    ASSERT_TRUE(mmu.transfer(*this, va, data, 4, true));
    EXPECT_EQ(ram[0x8050], 1);
    put(0x3018, 0x1e41);
    EXPECT_FALSE(mmu.transfer(*this, va, data, 4, true));
    EXPECT_EQ(mmu.fault, 0x3c2u);
    EXPECT_FALSE(mmu.transfer(*this, (1ULL << 39) - 2, data, 4, false));
    EXPECT_EQ(mmu.fault, 0x2e0u);
}

TEST_F(TmexMmu, RejectInvalidTableAndBusAddresses)
{
    mmu.pa_bits = 40;
    put(0x3000, (1ULL << 40) | 3);
    EXPECT_FALSE(mmu.transfer(*this, 0, data, 4, false));
    EXPECT_EQ(mmu.fault, 0x2e6u);
    put(0x3000, 0x9003);
    EXPECT_FALSE(mmu.transfer(*this, 0, data, 4, false));
    EXPECT_EQ(mmu.fault, 0x280u);
    put(0x3000, 0x4003);
    put(0x4000, 0x9e43);
    EXPECT_FALSE(mmu.transfer(*this, 0, data, 4, true));
    EXPECT_EQ(mmu.fault, 0x380u);
    put(0x1000, 0xe41);
    EXPECT_FALSE(mmu.transfer(*this, 0, data, 4, false));
    EXPECT_EQ(mmu.fault, 0x2c0u);
}

} // namespace


TEST(TmexAddressSpaces, UpdateAndFaultIrq)
{
    tmex::AddressSpaces spaces;
    auto write = [&](unsigned reg, uint32_t data) { ASSERT_TRUE(spaces.access(reg, true, data)); };
    auto read = [&](unsigned reg) {
        uint32_t data = 0;
        EXPECT_TRUE(spaces.access(reg, false, data));
        return data;
    };
    std::array<uint8_t, 0x6000> dram {};
    auto bus = [&](uint64_t pa, uint8_t* data, size_t len, bool store) {
        if (pa >= dram.size() || len > dram.size() - pa) return false;
        if (store) std::memcpy(dram.data() + pa, data, len);
        else std::memcpy(data, dram.data() + pa, len);
        return true;
    };
    for (unsigned i = 1; i <= 4; ++i) {
        uint64_t pte = (i + 1) * 4096 | (i == 4 ? 0xe43 : 3);
        std::memcpy(dram.data() + i * 4096, &pte, 8);
    }
    write(0x2800, 0x1000);
    write(0x2830, (7 << 6) | 6);
    write(0x2818, 1);
    uint8_t byte = 0x3a;
    ASSERT_TRUE(spaces.transfer(bus, 0, 0x124, &byte, 1, true));
    EXPECT_EQ(dram[0x5124], 0x3a);
    EXPECT_FALSE(spaces.transfer(bus, 0, 0x1000, &byte, 1, false));
    EXPECT_FALSE(spaces.transfer(bus, 0, 0x2000, &byte, 1, true));
    ASSERT_TRUE(spaces.transfer(bus, 0, 0x124, &byte, 1, false));
    EXPECT_EQ(read(0x281c), 0x2c3u);
    EXPECT_EQ(read(0x2820), 0x1000u);
    EXPECT_FALSE(spaces.irq());
    write(0x2008, 1);
    EXPECT_TRUE(spaces.irq());
    write(0x2004, 1);
    EXPECT_FALSE(spaces.irq());
}
