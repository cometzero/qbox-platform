// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <gtest/gtest.h>
#include <tmex_aw.h>

TEST(TmexAw, BidirectionalHandshake)
{
    tmex::Aw aw;
    uint32_t value = 0x604; // ARB_VM_INIT, protocol v3
    ASSERT_TRUE(aw.rg(12, true, value));
    EXPECT_FALSE(aw.irq());
    value = 4; // max shader count in bits 39:32
    ASSERT_TRUE(aw.rg(16, true, value));
    EXPECT_FALSE(aw.irq());
    EXPECT_TRUE(aw.rg(8, false, value));
    EXPECT_EQ(value, 1u);
    value = 31;
    ASSERT_TRUE(aw.access(0x448, true, value));
    EXPECT_TRUE(aw.irq());
    EXPECT_TRUE(aw.access(0x460, false, value));
    EXPECT_EQ(value, 0x604u);
    EXPECT_TRUE(aw.access(0x464, false, value));
    EXPECT_EQ(value, 4u);
    value = 1;
    EXPECT_TRUE(aw.access(0x444, true, value));
    EXPECT_FALSE(aw.irq());
    EXPECT_TRUE(aw.rg(8, false, value));
    EXPECT_EQ(value, 0u);

    value = 0x705; // VM_ARB_INIT ACK
    EXPECT_TRUE(aw.access(0x46c, true, value));
    EXPECT_FALSE(aw.rg_pending());
    value = 0;
    EXPECT_TRUE(aw.access(0x470, true, value));
    EXPECT_TRUE(aw.rg_pending());
    EXPECT_FALSE(aw.access(0x46c, true, value));
    EXPECT_TRUE(aw.rg(0, false, value));
    EXPECT_EQ(value, 0x705u);
    aw.rg_ack();
    EXPECT_TRUE(aw.access(0x468, false, value));
    EXPECT_EQ(value, 0u);
    EXPECT_FALSE(aw.rg_pending());
}

TEST(TmexAw, GrantPowerAndFault)
{
    tmex::Aw aw;
    auto read = [&](unsigned off) {
        uint32_t val = 0;
        EXPECT_TRUE(aw.access(off, false, val, 42));
        return val;
    };
    auto write = [&](unsigned off, uint32_t val) {
        EXPECT_TRUE(aw.access(off, true, val));
    };
    EXPECT_EQ(read(4), 0x0f0e0c05u);
    EXPECT_EQ(read(0x320), 0x10c14000u);
    EXPECT_EQ(read(0x330), 2048u);
    EXPECT_EQ(read(0x334), 256u);
    EXPECT_EQ(read(0x3a00), 0u);
    EXPECT_EQ(read(0x440), 2u);
    write(0x444, 2);
    write(0x448, 31);
    aw.set_window(true, 5);
    EXPECT_TRUE(aw.can_ring(0x80000));
    EXPECT_FALSE(aw.can_ring(0x80004));
    EXPECT_TRUE(aw.can_ring(0x470000));
    EXPECT_FALSE(aw.can_ring(0x480000));
    EXPECT_EQ(read(0x43c), 0x80000001u);
    EXPECT_EQ(read(0x44c), 12u);
    EXPECT_EQ(read(0x3a00), 0x10001u);
    write(0x444, 12);
    EXPECT_FALSE(aw.irq());
    write(0x3808, 8);
    write(0x3828, 0x31);
    EXPECT_EQ(read(0x380c), 8u);
    EXPECT_EQ(read(0x43c), 0x80000004u);
    aw.set_mmu_irq(true);
    write(0x3804, 8);
    EXPECT_TRUE(aw.irq());
    EXPECT_EQ(read(0x43c), 0x80000010u);
    aw.set_mmu_irq(false);
    EXPECT_FALSE(aw.irq());
    write(0x3830, 0x1010101);
    write(0x3828, 0x10);
    EXPECT_EQ(read(0x3908), 0x10001u);
    write(0x3828, 0x820);
    EXPECT_EQ(read(0x3820) & 0x01000100, 0x01000000u);
    write(0x3828, 0x821);
    EXPECT_EQ(read(0x3820) & 0x01000100, 0x00000100u);
    write(0x3088, 3);
    EXPECT_EQ(read(0x3098), 8u);
    auto unmapped = [](auto...) { return false; };
    ASSERT_TRUE(aw.service(unmapped, 0x3100, 2));
    EXPECT_EQ(read(0x3104), 3u);
    EXPECT_EQ(read(0x1000), 0u);
    aw.set_window(false, 0);
    EXPECT_FALSE(aw.can_ring(0x80000));
    EXPECT_EQ(read(0x43c), 1u);
    EXPECT_EQ(read(0x44c), 16u);
    aw.reset();
    EXPECT_FALSE(aw.irq());
    EXPECT_EQ(read(0x43c), 0u);
}

TEST(TmexAw, FirmwareScheduler)
{
    tmex::Aw aw;
    aw.set_window(true, 1);
    std::array<uint32_t, 16384> page {};
    uint64_t ring[112] {};
    constexpr uint32_t base = 0x04000000;
    auto mem = [&](unsigned as, uint64_t va, void* data, size_t len, bool store, bool exec) {
        uint8_t* bytes;
        if (as == 0 && va >= base && len <= sizeof(page) && va - base <= sizeof(page) - len)
            bytes = reinterpret_cast<uint8_t*>(page.data()) + (va - base);
        else if (as == 1 && va >= 0x1000 && len <= sizeof(ring) && va - 0x1000 <= sizeof(ring) - len)
            bytes = reinterpret_cast<uint8_t*>(ring) + (va - 0x1000);
        else return false;
        if (store) std::memcpy(bytes, data, len);
        else std::memcpy(data, bytes, len);
        return true;
    };
    auto read = [&](uint32_t reg) {
        uint32_t value = 0;
        EXPECT_TRUE(aw.access(reg, false, value));
        return value;
    };
    ASSERT_TRUE(aw.service(mem, 0x3100, 2));
    EXPECT_EQ(read(0x3104), 3u); // A blank control table cannot initialize.
    EXPECT_EQ(read(0x1000), 0u);
    EXPECT_EQ(read(0x50), 1u);
    page[44] = 0x50000000; // CSG_PRIV_HW has no size until the scheduler starts.
    page[80] = base + 0x400;
    page[82] = page[83] = 0x140;
    page[258] = base + 0x800; // sync_buf[1] covers the second and third 16 KiB pages.
    page[320] = 2;
    page[520] = 5;
    page[8] = 3; page[9] = 8;
    for (unsigned i = 0; i < 7; ++i) {
        page[12 + i * 4] = base + (i < 3 ? i + 1 : 4 + (i - 3) * 3) * 4096;
        page[14 + i * 4] = page[15 + i * 4] = 4096;
    }
    ASSERT_TRUE(aw.service(mem, 0x3100, 2));
    EXPECT_EQ(read(0x3104), 1u);
    EXPECT_EQ(page[1], 2u);
    EXPECT_EQ(page[0], 0x80010000u);
    EXPECT_EQ(page[46], 4096u);
    EXPECT_EQ(page[47], 16384u);
    EXPECT_EQ(read(0x1000), 1u << 31);
    auto in = &page[1024], out = &page[2048], ci = &page[4096], co = &page[7168];
    in[0] = in[1] = 0x10e;
    uint32_t clear = 1u << 31;
    ASSERT_TRUE(aw.access(0x1004, true, clear));
    aw.ping(mem);
    EXPECT_EQ(out[0], 0x100u);
    EXPECT_EQ(read(0x1000), 1u << 31);
    ASSERT_TRUE(aw.access(0x1004, true, clear));
    aw.ping(mem);
    EXPECT_EQ(read(0x1000), 0u); // No second interrupt without a toggle.
    in[6] = 1;
    in[64] = in[128] = in[384] = 1;
    ci[0] = 1;
    ci[20] = 1u << 28;
    ASSERT_TRUE(aw.service(mem, 0x80000, 1));
    EXPECT_EQ(out[0], in[0]);
    EXPECT_EQ(out[128], 1u);
    EXPECT_EQ(co[0], 1u | (1u << 26));
    EXPECT_EQ(co[9], 1u);
    // A second group in this VM must not invalidate its first JASID.
    in[384] = 7;
    in[128] = 7;
    in[64] = 0;
    ci[1024] = ci[2048] = 1;
    ci[1024 + 20] = ci[20];
    ci[2048 + 20] = ci[20] | (1u << 16);
    ASSERT_TRUE(aw.service(mem, 0x80000, 1));
    EXPECT_EQ(co[1024 + 9], 1u);
    EXPECT_EQ(co[2048 + 9], 2u);
    ci[1024] = ci[2048] = 0;
    in[384] = 1;
    ci[0] = co[0];
    in[64] = in[128] = 0;
    ci[68] = 0x1000;
    ci[70] = 64;
    // Kernel ring and nested dispatch in AS1, system fence in AS0.
    ring[0] = 0x0130000000001080ULL;
    ring[1] = 0x0232000000000080ULL;
    ring[2] = 0x2000303200000000ULL;
    ring[3] = 0x0100000000004020ULL;
    ring[4] = 0x0102000000000007ULL;
    ring[5] = 0x3300000200000001ULL;
    ring[16] = 0x0108000000001100ULL;
    ring[17] = 0x0209000001000000ULL;
    ring[18] = 0x0110000000001123ULL;
    ring[19] = 0x0221000000000000ULL;
    ring[20] = 0x0225000000000001ULL;
    ring[21] = 0x0226000000000001ULL;
    ring[22] = 0x0227000000000001ULL;
    ring[23] = 0x0400000000000001ULL;
    // Count down, pack two non-adjacent registers, then jump past the FAU.
    ring[24] = 0x013c000000001188ULL; // r60:61 points at ring[49].
    ring[25] = 0x023e000000000003ULL;
    ring[26] = 0x02400000000000e0ULL;
    ring[27] = 0x103e3e00ffffffffULL; // --r62
    ring[28] = 0x16003e003000fffeULL; // if (r62 != 0) branch -2
    ring[29] = 0x153e3c0000050000ULL; // store r62, r64
    ring[30] = 0x0144000000001250ULL;
    ring[31] = 0x2100444000000000ULL; // JUMP, length from r64.
    ring[32] = 0x1180; // FAU output address
    ring[36] = 0x0000000300300018ULL;
    ring[37] = 0x1140;
    ring[40] = 0x0061080000200000ULL;
    ring[41] = 0x0061090000200001ULL;
    ring[42] = 0x006d0a000004d2c0ULL;
    ring[43] = 0x3f200a9900000008ULL;
    ring[74] = 0x14423c0000030000ULL; // load r66, r67
    ring[75] = 0x1242424301000000ULL; // r66 += r67
    ring[76] = 0x1342424000000006ULL; // r66 ^= r64
    ring[77] = 0x113c3c0000000090ULL; // pointer += 144
    ring[78] = 0x15423c0000030000ULL; // store r66, r67
    ring[79] = 0x0146000000004010ULL;
    ring[80] = 0x2600464300000000ULL; // SYNC_SET32
    ring[81] = 0x2500464000000000ULL; // SYNC_ADD32
    ring[82] = 0x1700000000000021ULL; // endpoint 1, other 2
    ring[83] = 0x1c00000800000014ULL; // eligible slots 2, 4
    ring[84] = 0x1a48000100000000ULL; // next endpoint -> r72
    ring[85] = 0x1349424800000017ULL; // r73 = r66 | (1 << r72)
    ring[86] = 0x1b00490900000000ULL; // set indirect wait mask from r73
    ring[87] = 0x15483c0000030008ULL;
    ring[88] = 0x28003c0000000010ULL; // store timestamp
    ring[89] = 0x28003c0100000018ULL; // store cycles
    // Indirect compute using alternate SRT, FAU, SPD and TSD registers.
    ring[90] = 0x010a000000001100ULL;
    ring[91] = 0x020b000001000000ULL;
    ring[92] = 0x0112000000001123ULL;
    ring[93] = 0x2c01550000000001ULL;
    ring[94] = 0x1a4a001000000000ULL;
    ring[95] = 0x154a3c0000010020ULL;
    ring[96] = 0x28003c0300000028ULL;
    ring[97] = 0x28003c0200000030ULL;
    ring[98] = 0x1300424800000012ULL; // r0 = r66 & ~(1 << r72)
    ring[99] = 0x15003c0000010024ULL;
    ring[100] = 0x2700464000000000ULL; // SYNC_WAIT32 <= 224
    ring[101] = 0x3500464010000000ULL; // SYNC_WAIT64 > 224
    page[10240] = 48;
    ASSERT_TRUE(aw.service(mem, 0x80000, 1, 12345));
    EXPECT_EQ(page[13312], 0u);
    EXPECT_EQ(co[64 + 16], 0x1320u);
    EXPECT_EQ(co[64 + 18], 0x80000000u);
    EXPECT_EQ(co[64 + 20], 0x4010u);
    EXPECT_EQ(co[64 + 22], 224u);
    EXPECT_EQ(co[64 + 24], 3u);
    EXPECT_EQ(page[516], 448u);
    EXPECT_EQ(co[0], ci[0] ^ (1u << 28));
    ci[0] = co[0]; // No new sync update while the same wait remains unsatisfied.
    ASSERT_TRUE(aw.service(mem, 0x90000, 1, 23456));
    EXPECT_EQ(co[0], ci[0]);
    EXPECT_EQ(page[516], 448u);
    page[516] = 1;
    ASSERT_TRUE(aw.service(mem, 0x90000, 1, 23456));
    EXPECT_EQ(co[64 + 18], 0xc1000000u);
    EXPECT_EQ(page[13312], 0u);
    // A second stream signals the blocked first one, without another CPU kick.
    ci[20] = 2u << 28;
    ci[100] = 0x1340;
    ci[102] = 64;
    ring[104] = 0x0100000000004010ULL;
    ring[105] = 0x01020000000000e1ULL;
    ring[106] = 0x3400000200000000ULL;
    page[10256] = 24;
    ASSERT_TRUE(aw.service(mem, 0x90000, 1, 23456));
    EXPECT_EQ(page[13328], 24u);
    EXPECT_EQ(co[64 + 18], 0u);
    EXPECT_EQ(co[64 + 24], 0u);
    EXPECT_EQ(page[13312], 48u);
    EXPECT_EQ(ring[48], 1234u);
    EXPECT_EQ(ring[49], 0xe000000000ULL);
    EXPECT_EQ(ring[67], 0xe000000000ULL);
    EXPECT_EQ(ring[68], 0x400000002ULL);
    EXPECT_EQ(ring[69], 12345u / 8);
    EXPECT_EQ(ring[70], 24690u);
    EXPECT_EQ(ring[71], 4u);
    EXPECT_EQ(ring[72], 0u);
    EXPECT_EQ(ring[73], 0u);
    EXPECT_EQ(page[516], 225u);
    EXPECT_EQ(page[520], 12u);
    EXPECT_EQ(co[0], ci[0] ^ (1u << 28));
    ring[107] = 0x0100000000007ff8ULL; // Truncated 64-bit object at a 16 KiB boundary.
    ring[108] = 0x3500000210000001ULL;
    page[10256] = 40;
    ASSERT_TRUE(aw.service(mem, 0x90000, 1));
    EXPECT_TRUE(co[128] & (1u << 30));
    EXPECT_EQ(co[128 + 16], 0x1360u);
    EXPECT_EQ(page[13328], 24u);
    ring[6] = 0x0100000000008000ULL; // One page beyond the mapped sync range.
    ring[7] = ring[5];
    page[10240] = 64;
    ASSERT_TRUE(aw.service(mem, 0x90000, 1));
    EXPECT_TRUE(co[64] & (1u << 30));
    EXPECT_EQ(co[64 + 16], 0x1038u);
    EXPECT_EQ(page[13312], 48u);
    EXPECT_EQ(page[520], 12u);
    ci[0] = 0;
    in[384] = 0; // Linux clears CSG_PRESENT before requesting termination.
    in[64] = in[128] = 1;
    ASSERT_TRUE(aw.service(mem, 0x80000, 1));
    EXPECT_EQ(co[0] & 7u, 0u);

    ASSERT_FALSE(aw.service(mem, 0x3100, 3));
    EXPECT_EQ(read(0x3100), 2u);
    ASSERT_TRUE(aw.service(mem, 0x3100, 0x80000002));
    in[0] = 0x2000;
    ASSERT_TRUE(aw.service(mem, 0x80000, 1));
    EXPECT_EQ(read(0x3104), 1u);
    ASSERT_TRUE(aw.service(mem, 0x3100, 2));
    for (auto request : {1u, 0x1000u, 0x2000u, 0x3000u}) {
        uint32_t changed = 1u << 19;
        ASSERT_TRUE(aw.access(0x3024, true, changed));
        in[0] = request;
        ASSERT_TRUE(aw.service(mem, 0x80000, 1));
        EXPECT_EQ(read(0x3104), 2u);
        EXPECT_EQ(read(0x3020) & changed, changed);
        EXPECT_EQ(out[0], request & ~1u);
        EXPECT_EQ(page[3072], 0u);
        in[0] = 0;
        ASSERT_TRUE(aw.service(mem, 0x90000, 1));
        EXPECT_EQ(read(0x3104), 2u);
        ASSERT_TRUE(aw.service(mem, 0x80000, 1));
        EXPECT_EQ(read(0x3104), 1u);
        EXPECT_EQ(page[3072], 1u);
    }
    ASSERT_TRUE(aw.service(mem, 0x3100, 0));
    EXPECT_EQ(read(0x3104), 0u);
    // With a live M7 neither the fast path nor the CSG worker can ACK a PING.
    ASSERT_TRUE(aw.finish_boot(mem, true));
    clear = ~0u; // Retire the previous CSG interrupt too.
    ASSERT_TRUE(aw.access(0x1004, true, clear));
    in[0] = in[1] = 0x10e;
    out[0] = 0;
    aw.ping(mem);
    ASSERT_TRUE(aw.service(mem, 0x80000, 1));
    EXPECT_EQ(out[0], 0u);
    EXPECT_EQ(read(0x1000), 0u);
    for (int i = 0; i < 2; ++i) {
        aw.mcu_job_irq();
        EXPECT_EQ(read(0x1000), 1u << 31);
        ASSERT_TRUE(aw.access(0x1004, true, clear));
    }
    uint32_t disable = 0x10;
    ASSERT_TRUE(aw.mcu_power(0x25430, true, disable));
    aw.mcu_ack(1u << 26);
    EXPECT_TRUE(aw.doorbells_disabled());
    EXPECT_EQ(read(0x3104), 1u);
    aw.mcu_ack((1u << 26) | 0x2000);
    EXPECT_EQ(read(0x3104), 2u);
    uint32_t mirror = 1u << 18, masked = 0;
    ASSERT_TRUE(aw.access(0x3028, true, masked));
    ASSERT_TRUE(aw.service(mem, 0x90000, 1));
    EXPECT_EQ(read(0x3020) & mirror, mirror);
    EXPECT_EQ(read(0x302c), 0u);
    ASSERT_TRUE(aw.access(0x3028, true, mirror));
    EXPECT_EQ(read(0x302c), mirror);
    ASSERT_TRUE(aw.access(0x3024, true, mirror));
    EXPECT_EQ(read(0x302c), 0u);
    EXPECT_EQ(read(0x3104), 2u);
    ASSERT_TRUE(aw.service(mem, 0x3100, 2));
    EXPECT_FALSE(aw.doorbells_disabled());
    EXPECT_FALSE(aw.mirror_doorbell());
    aw.mcu_ack(0);
    EXPECT_EQ(read(0x3104), 1u);
}

TEST(TmexAw, WorkgroupPreload)
{
    // Probe the last invocation of a 2 x 3 grid of 4 x 2 x 2 groups.
    std::array<uint64_t, 32> ram {};
    unsigned fetches = 0;
    auto access = [&](uint64_t addr, void* data, size_t size, bool store, bool exec) {
        if (exec) ++fetches;
        if (size > sizeof(ram) || addr > sizeof(ram) - size) return false;
        auto* p = reinterpret_cast<uint8_t*>(ram.data()) + addr;
        if (store) std::memcpy(p, data, size);
        else std::memcpy(data, p, size);
        return true;
    };
    uint32_t sr[40] {};
    sr[8] = 32;
    sr[9] = 1u << 24;
    sr[16] = 0; // Panfrost uses the allocation from the descriptor.
    sr[33] = (1u << 31) | (1u << 20) | (1u << 10) | 3;
    sr[37] = 2;
    sr[38] = 3;
    sr[39] = 1;
    ram[0] = 0x000000ff00300018ULL;
    ram[1] = 64;
    ram[4] = 192;
    ram[8] = 0x0061080000200000ULL;
    ram[9] = 0x0061090000200001ULL;
    const uint32_t expected[] = {7, 5, 1, 1, 0x10003, 1, 2, 0};
    for (unsigned r = 0; r < 8; ++r) {
        ram[10] = 0x3f20009900000008ULL | (uint64_t(r) << 40);
        ASSERT_EQ(tmex::Compute::dispatch(access, sr, sizeof(ram)), tmex::Compute::DONE);
        EXPECT_EQ(ram[24], expected[r]);
    }
    sr[37] = sr[38] = sr[39] = 1;
    sr[33] = (31u << 10) | 63; // 64 x 32, one automatically sized group.
    ram[10] = 0x3f20049900000008ULL;
    ASSERT_EQ(tmex::Compute::dispatch(access, sr, sizeof(ram)), tmex::Compute::DONE);
    EXPECT_EQ(ram[24], 0x1f003fu);
    for (unsigned shape : {256u, 256u << 10, 256u << 20, (32u << 10) | 63u}) {
        sr[33] = shape;
        EXPECT_EQ(tmex::Compute::dispatch(access, sr, sizeof(ram)), tmex::Compute::BAD_STREAM);
    }
    sr[33] = 31;
    sr[38] = sr[39] = 1;
    sr[37] = 512; // 16384 work-items, the unmodified CTS default.
    ram[10] = 0x3f20009900000008ULL;
    fetches = 0;
    EXPECT_EQ(tmex::Compute::dispatch(access, sr, sizeof(ram)), tmex::Compute::DONE);
    EXPECT_EQ(fetches, 3u);
    EXPECT_EQ(ram[24], 16383u);
    sr[37] = (1u << 18) + 1;
    EXPECT_EQ(tmex::Compute::dispatch(access, sr, sizeof(ram)), tmex::Compute::BAD_STREAM);
    sr[37] = UINT32_MAX;
    EXPECT_EQ(tmex::Compute::dispatch(access, sr, sizeof(ram)), tmex::Compute::BAD_STREAM);

    // Check the saved budget after one slice of the CTS prime grid and a 64M grid.
    sr[33] = (31u << 20) | (63u << 10);
    sr[38] = 1;
    sr[39] = 2;
    for (unsigned width : {281u, 16384u}) {
        sr[37] = width;
        tmex::Compute::Continuation cursor;
        ASSERT_EQ(tmex::Compute::dispatch(access, sr, sizeof(ram), 1u << 26, 0, {}, &cursor),
                  tmex::Compute::PAUSED);
        const unsigned budget = width == 281 ? 128u * 281 * 64 * 64 : 1u << 30;
        EXPECT_EQ(cursor.remaining, budget - 3 * 4096);
        cursor.remaining = 1;
        EXPECT_EQ(tmex::Compute::dispatch(access, sr, sizeof(ram), 1u << 26, 0, {}, &cursor),
                  tmex::Compute::BAD_SHADER);
        EXPECT_FALSE(cursor.active());
    }
}

TEST(TmexV15, ReuseLongShaderAcrossLanes)
{
    // A 256-word shader followed by another entry point at the same cache index.
    std::array<uint64_t, 257> code;
    code.fill(0x006d0000000003c0ULL); // MOV_IMM
    code[255] = code[256] = 0x3c6d0000000003c0ULL; // MOV_IMM.end
    unsigned fetches = 0;
    auto fetch = [&](uint64_t va, void* data, size_t n, bool write, bool exec) {
        if (!exec || write || n != 8 || (va & 7) || va >= sizeof(code)) return false;
        ++fetches;
        std::memcpy(data, &code[va / 8], n);
        return true;
    };
    tmex::ShaderCache cache;
    auto run = [&](unsigned entry) {
        return tmex::run_shader(fetch, sizeof(code), entry * 8, 0, 0, 0, 0, 0, 0,
                                32, 1, 1, 1, tmex::fp::Ftz::Preserve, cache);
    };
    ASSERT_TRUE(run(0));
    ASSERT_TRUE(run(0));
    EXPECT_EQ(fetches, 256u);
    ASSERT_TRUE(run(256));
    EXPECT_EQ(fetches, 257u);
    ASSERT_TRUE(run(0));
    EXPECT_EQ(fetches, 258u);
}

TEST(TmexAw, BranchAndUniformStore)
{
    // Sum 3 + 2 + 1, exiting on zero. The destination is an FAU address.
    std::array<uint64_t, 10> ram = {
        72, 0x006d0000000003c0ULL, // r0 = 3
        0x00e8010000000001ULL,     // r1 += r0
        0x006c00ffffffff00ULL,     // r0--
        0x2ab80027fffffd00ULL,     // branch on r0.h0 != 0 to the add
        0x3f21019900000000ULL,     // store r1 to u0 and end
    };
    auto access = [&](uint64_t addr, void* data, size_t size, bool store, bool) {
        if (size > sizeof(ram) || addr > sizeof(ram) - size) return false;
        auto* p = reinterpret_cast<uint8_t*>(ram.data()) + addr;
        if (store) std::memcpy(p, data, size);
        else std::memcpy(data, p, size);
        return true;
    };
    auto run = [&]() {
        tmex::ShaderCache cache;
        return tmex::run_shader(access, sizeof(ram), 8, 0, 1, 0, 0, 0, 0,
                                32, 1, 1, 1, tmex::fp::Ftz::Preserve, cache);
    };
    ASSERT_TRUE(run());
    EXPECT_EQ(ram[9], 6u);
    ram[1] = 0x006d0000000200c0ULL; // 512 iterations, more than 512 instructions.
    ASSERT_TRUE(run());
    EXPECT_EQ(ram[9], 131328u);
    ram[1] = 0x2ab90017ffffffc0ULL; // Infinite backward branch.
    EXPECT_FALSE(run());
    ram[1] = 0x3f21019900000002ULL; // Uniform outside the descriptor.
    EXPECT_FALSE(run());
}

TEST(TmexV15, AbsoluteIndirectBranch)
{
    // Mesa assembler-cases-v15.txt, BRANCHZI.eq.absolute.wait0 0x0, blend_descriptor_0.w1.
    std::array<uint64_t, 4> code { 0, 0x06b30010800ff1c0ULL, 0, 0x3c6d0000000003c0ULL };
    tmex::GraphicsState fragment;
    auto run = [&](unsigned target, bool graphics = true) {
        fragment.target[0].blend = uint64_t(target) << 32;
        tmex::ShaderCache cache;
        if (graphics) cache.graphics = &fragment;
        auto fetch = [&](uint64_t va, void* dest, size_t n, bool write, bool exec) {
            if (!exec || write || n != 8 || va >= sizeof(code) || (va & 7)) return false;
            std::memcpy(dest, &code[va / 8], n);
            return true;
        };
        return tmex::run_shader(fetch, sizeof(code), 8, 0, 0, 0, 0, 0, 0, 32, 1, 1, 1, tmex::fp::Ftz::Preserve, cache);
    };
    EXPECT_TRUE(run(24));
    EXPECT_FALSE(run(24, false));
    EXPECT_FALSE(run(25));
    EXPECT_FALSE(run(32));
    code[1] &= ~(1ULL << 31);
    EXPECT_FALSE(run(24));
}

TEST(TmexV15, ShiftWidening)
{
    uint64_t code[] = {
        0x016b02705000c0cfULL, // CTS atomic_xor: r2 = 0x1f1e1d1c.b3 & r0
        0x016d037150c000c4ULL, // r3 = 0x01000000.b3 << r0.b0
        0x016f047354c0c8c5ULL, // ARSHIFT_OR.i32 0x80002000.b3 by 1
        0x016f057114c0c8c5ULL, // RSHIFT_OR.i32 0x80002000.b3 by 1
        0x273d0080c00000c0ULL, 0, // BARRIER exposes saved registers
    };
    auto fetch = [&](uint64_t addr, void* data, size_t len, bool store, bool exec) {
        if (store || !exec || len != 8 || (addr & 7) || addr >= sizeof(code)) return false;
        std::memcpy(data, &code[addr / 8], len);
        return true;
    };
    tmex::ShaderThread thread {};
    auto run = [&](unsigned id) {
        tmex::ShaderCache cache;
        thread.resume = 0;
        return tmex::run_shader(fetch, sizeof(code), 0, 0, 0, id, 0, 0, 1, 32, 32, 1, 1,
                                tmex::fp::Ftz::Preserve, cache, &thread);
    };
    for (unsigned i = 0; i < 32; ++i) {
        ASSERT_TRUE(run(i));
        EXPECT_EQ(thread.regs[2], i);
        EXPECT_EQ(thread.regs[3], 1u << i);
        EXPECT_EQ(thread.regs[4], 0xffffffc0u);
        EXPECT_EQ(thread.regs[5], 0x40u);
    }
    code[0] ^= 6ULL << 36; // reserved source width
    EXPECT_FALSE(run(0));
}

TEST(TmexV15, OpcodeInventory)
{
    using namespace tmex::v15;
    EXPECT_EQ(unsigned(Op::Unknown), 225u);
    for (const auto& enc : encodings) {
        auto id = decode(enc.value);
        ASSERT_NE(id, Op::Unknown);
        EXPECT_EQ(&encodings[unsigned(id)], &enc) << enc.name;
        EXPECT_EQ(decode(enc.value | ~enc.mask), id) << enc.name;
    }
    EXPECT_EQ(decode(0x3f20049c00000080ULL), Op::STORE_i128);
    EXPECT_EQ(decode(0x0291002000473c02ULL), Op::SHADDX_u64);
    EXPECT_EQ(decode(0x00f0000000000201ULL), Op::FADD_f32);
}

TEST(TmexV15, MemoryWidthsAndArithmetic)
{
    using tmex::v15::Op;
    std::array<uint64_t, 16> ram {};
    auto access = [&](uint64_t addr, void* data, size_t size, bool store, bool) {
        if (size > sizeof(ram) || addr > sizeof(ram) - size) return false;
        auto* p = reinterpret_cast<uint8_t*>(ram.data()) + addr;
        if (store) std::memcpy(p, data, size);
        else std::memcpy(data, p, size);
        return true;
    };
    auto run = [&]() {
        tmex::ShaderCache cache;
        return tmex::run_shader(access, sizeof(ram), 16, 0, 2, 0, 0, 0, 0, 32, 1, 1, 1, tmex::fp::Ftz::Preserve, cache);
    };
    ram[0] = 64;
    ram[1] = 96;
    ram[8] = 0x12345678abcdef01ULL;
    ram[9] = 0xfedcba9876543210ULL;
    const unsigned widths[] = {1, 2, 3, 4, 6, 8, 12, 16};
    for (unsigned i = 0; i < 8; ++i) {
        ram[2] = tmex::v15::encodings[unsigned(Op::LOAD_i8) + i].value | (1ULL << 48);
        ram[3] = tmex::v15::encodings[unsigned(Op::STORE_i8) + i].value | 0x3c01000000000002ULL;
        ram[12] = ram[13] = 0;
        ASSERT_TRUE(run()) << widths[i];
        std::array<uint64_t, 2> expected {};
        std::memcpy(expected.data(), &ram[8], widths[i]);
        EXPECT_EQ(ram[12], expected[0]);
        EXPECT_EQ(ram[13], expected[1]);
    }
    ram[2] = 0x00f300000000d0d0ULL; // 1.0f + 1.0f
    ram[3] = 0x3f21009900000002ULL;
    ASSERT_TRUE(run());
    EXPECT_EQ(uint32_t(ram[12]), 0x40000000u);
    ram[2] = 0x00610343004c0002ULL; // F32_TO_S32.rtz.neg r3, u1.w0
    ram[1] = 0x40700000; // 3.75
    ram[3] = 0x3f21039900000000ULL;
    ASSERT_TRUE(run());
    EXPECT_EQ(uint32_t(ram[8]), uint32_t(-3));
    ram[2] = 0x0061030000490002ULL; // S32_TO_F32 r3, u1.w0
    ram[1] = uint32_t(-3);
    ASSERT_TRUE(run());
    EXPECT_EQ(uint32_t(ram[8]), 0xc0400000u);
    auto unary = [&](uint64_t word, uint32_t input, uint32_t expected) {
        ram[1] = input;
        ram[2] = word;
        ASSERT_TRUE(run());
        EXPECT_EQ(uint32_t(ram[8]), expected);
    };
    unary(0x0061030010540002ULL, 0xf123abcd, 0xf123);
    unary(0x0061030010440002ULL, 0xf123abcd, 0xfffff123);
    unary(0x0061030020500002ULL, 0xf123abcd, 0x23);
    unary(0x0061030030400002ULL, 0xf123abcd, 0xfffffff1);
    unary(0x0061030341000002ULL, 0x7f800042, 0);          // FLUSH.f32 NaN
    unary(0x0061030341000002ULL, 0xff800000, 0xff7fffff); // -Inf
    unary(0x0061030341000002ULL, 0x80000001, 0x80000000); // signed subnormal
    unary(0x00610303a1010002ULL, 0xfc017c00, 0xfe017bff); // FLUSH.v2f16 quiet NaN, +Inf
    unary(0x0061030000240002ULL, 0, 32);
    unary(0x0061030000240002ULL, 8, 28);
    unary(0x0061034000590002ULL, 0xf123ab03, 0x40400000); // U32_TO_F32.b0
    unary(0x0061035000490002ULL, 0xf123fd03, 0xc0400000); // S32_TO_F32.b1
    unary(0x0061034000280002ULL, 0xf123abfd, 3);
    unary(0x0061030000280002ULL, uint32_t(-3), 3);
    unary(0x00610300002c0002ULL, 0xff001234, 13);
    unary(0x00610300002d0002ULL, 0x80000003, 0xc0000001);
#if defined(__FLT16_MANT_DIG__)
    unary(0x00610300104b0002ULL, 0xc0003c00, 0xc0000000); // F16_TO_F32 from h1
    unary(0x00f7030028000202ULL, 0xc0003c00, 0xc4004000); // [-2,1] + [-2,1]
    unary(0x00f7031028000202ULL, 0xc0003c00, 0);          // subtract
    unary(0x016703402ac00202ULL, 0xc0003c00, 0x44003c00); // FMA
    unary(0x00e7030010050202ULL, 0xc0003c00, 0x3c00c000); // MKVEC
#endif
    ram[1] = 0xffffffff;
    ram[2] = 0x02930000000a0202ULL;
    ram[3] = 0x3f21008a00000000ULL;
    ASSERT_TRUE(run());
    EXPECT_EQ(ram[8], 0xfffffffe00000001ULL);
    ram[2] = 0x03211e1c00000000ULL; // 128-bit load cannot start at r30 with 32 registers.
    EXPECT_FALSE(run());
    ram[2] = tmex::v15::encodings[unsigned(Op::BARRIER)].value | (15ULL << 58);
    EXPECT_FALSE(run()); // A barrier requires a workgroup and the wait flow.
}

TEST(TmexV15, ResourceTable)
{
    std::array<uint64_t, 32> ram {};
    ram[0] = 240;
    ram[1] = 0x038b000a0000c0c0ULL; // LD_PKA.i64 at byte 0 in buffer 0
    ram[2] = 0x3f21008a00000000ULL; // STORE.i64 to u0
    ram[8] = (1ULL << 56) | 128;
    ram[9] = 32;
    ram[16] = (8ULL << 32) | 0x19;
    ram[17] = 192;
    ram[24] = 0x0123456789abcdefULL;
    auto access = [&](uint64_t addr, void* data, size_t size, bool store, bool) {
        if (size > sizeof(ram) || addr > sizeof(ram) - size) return false;
        auto* p = reinterpret_cast<uint8_t*>(ram.data()) + addr;
        if (store) std::memcpy(p, data, size);
        else std::memcpy(data, p, size);
        return true;
    };
    auto run = [&](uint64_t srt = 65) {
        tmex::ShaderCache cache;
        cache.srt = srt;
        cache.clock = {900, 0x123456789ULL};
        return tmex::run_shader(access, sizeof(ram), 8, 0, 1, 0, 0, 0, 0, 32, 1, 1, 1, tmex::fp::Ftz::Preserve, cache);
    };
    ASSERT_TRUE(run());
    EXPECT_EQ(ram[30], ram[24]);
    EXPECT_FALSE(run(64));
    EXPECT_FALSE(run(UINT64_MAX));
    ram[1] = 0x038f00020000c0c0ULL; // LEA_PKA
    ASSERT_TRUE(run());
    EXPECT_EQ(ram[30], 192u);
    ram[1] = 0x038b000a0000c0c0ULL;
    ram[17] = UINT64_MAX;
    EXPECT_FALSE(run());
    ram[17] = 192;
    ram[16] -= 1ULL << 32;
    EXPECT_FALSE(run());
    ram[16] += 1ULL << 32;
    ram[9] = 31;
    EXPECT_FALSE(run());
    ram[1] = 0x006d023e000000c0ULL; // table 62, descriptor table 0
    ram[2] = 0x07890002000082c0ULL; // LD_PKA.i48
    ram[3] = 0x3f21008a00000000ULL;
    ram[9] = 6;
    ASSERT_TRUE(run());
    EXPECT_EQ(ram[30], ram[16]);
    ram[9] = 5;
    EXPECT_FALSE(run());
    ram[1] = 0x033d0002000007c0ULL; // LD_GCLK_U64.system_timestamp
    ram[2] = ram[3];
    ASSERT_TRUE(run());
    EXPECT_EQ(ram[30], 0x123456789ULL);
    ram[1] -= 256;
    ASSERT_TRUE(run());
    EXPECT_EQ(ram[30], 900u);
    ram[1] -= 256;
    EXPECT_FALSE(run());
}

#include "tmex_atomic_tests.h"
#include "tmex_float_tests.h"
#include "tmex_image_tests.h"
#include "tmex_afbc_tests.h"
#include "tmex_integer_tests.h"
#include "tmex_graphics_tests.h"
#include "tmex_tiler_tests.h"
#include "tmex_framebuffer_tests.h"

TEST(TmexV15, WorkgroupBarriers)
{
    using tmex::Compute;
    std::array<uint64_t, 2048> ram {};
    auto access = [&](uint64_t va, void* data, size_t n, bool store, bool) {
        if (n > sizeof(ram) || va > sizeof(ram) - n) return false;
        auto* p = reinterpret_cast<uint8_t*>(ram.data()) + va;
        if (store) std::memcpy(p, data, n);
        else std::memcpy(data, p, n);
        return true;
    };
    uint32_t sr[40] {};
    sr[8] = 32;
    sr[9] = 1u << 24;
    sr[24] = 256;
    sr[33] = 1;
    sr[37] = 2;
    sr[38] = sr[39] = 1;
    ram[0] = 0x0000001100300018ULL;
    ram[1] = 64;
    ram[4] = 512;
    ram[32] = 8ULL << 40; // One 128-byte WLS instance.
    ram[34] = 4096;
    ram[8] = 0x2ab8001000000104ULL; // if (!local_id) skip the write
    ram[9] = 0x43210099000000e6ULL; // store global_id at the WLS base
    ram[10] = 0x273d0080c00000c0ULL; // barrier.slot7.wait
    ram[11] = 0x43210219000000e6ULL; // load WLS into r2
    ram[12] = 0x0291040020470000ULL; // r4:r5 = u0 + global_id * 4
    ram[13] = 0x273d0080c00000c0ULL;
    ram[14] = 0x3f20029900000004ULL; // store r2
    auto dispatch = [&] { return Compute::dispatch(access, sr, sizeof(ram)); };
    ASSERT_EQ(dispatch(), Compute::DONE);
    EXPECT_EQ(ram[64], 0x100000001ULL);
    EXPECT_EQ(ram[65], 0x300000003ULL);
    for (uint64_t invalid : {1ULL << 8, 1ULL << 48, 1ULL << 62}) {
        ram[10] ^= invalid;
        EXPECT_EQ(dispatch(), Compute::BAD_SHADER);
        ram[10] ^= invalid;
    }
    ram[8] += 0x100; // Only lane zero misses the first barrier.
    EXPECT_EQ(dispatch(), Compute::BAD_SHADER);
    ram[8] = 0x43210099000000e2ULL; // private store
    ram[9] = 0x273d0080c00000c0ULL;
    ram[11] = 0x43210219000000e2ULL;
    EXPECT_EQ(dispatch(), Compute::BAD_SHADER);
    ram[33] = (1ULL << 60) | (8192 >> 8);
    sr[33] = 255;
    sr[37] = 1;
    ASSERT_EQ(dispatch(), Compute::DONE);
    EXPECT_EQ(ram[64], 0x100000000ULL);
    EXPECT_EQ(ram[191], 0xff000000feULL);
    ram[33] = (1ULL << 60) | (16384 >> 8);
    EXPECT_EQ(dispatch(), Compute::BAD_STREAM);
    ram[33] = 0;
    ram[34] += 4;
    EXPECT_EQ(dispatch(), Compute::BAD_STREAM);
    sr[24] = sizeof(ram);
    EXPECT_EQ(dispatch(), Compute::BAD_STREAM);
}

TEST(TmexV15, PartialWarp)
{
    using tmex::Compute;
    std::array<uint32_t, 96> ram {};
    auto access = [&](uint64_t va, void* data, size_t n, bool store, bool) {
        if (n > sizeof(ram) || va > sizeof(ram) - n) return false;
        auto* p = reinterpret_cast<uint8_t*>(ram.data()) + va;
        if (store) std::memcpy(p, data, n);
        else std::memcpy(data, p, n);
        return true;
    };
    uint32_t sr[40] {};
    sr[8] = 32;
    sr[9] = 1u << 24;
    sr[33] = 18; // Warp of 16 and a partial warp of 3.
    sr[37] = sr[38] = sr[39] = 1;
    uint64_t words[] = {
        0x0000000100300018ULL, 64, 0, 0, 256, 0, 0, 0,
        0x006d0300000001c0ULL, // r3 = 1
        0x0060023000a00000ULL, // WMASK r2, r0
        0x273d0080c00000c0ULL, // barrier across both warps
        0x0291040020470000ULL, // r4:r5 = u0 + global_id * 4
        0x3f20029900000004ULL  // store r2
    };
    auto dispatch = [&] {
        std::memcpy(ram.data(), words, sizeof(words));
        return Compute::dispatch(access, sr, sizeof(ram));
    };
    ASSERT_EQ(dispatch(), Compute::DONE);
    for (unsigned i = 0; i < 19; ++i) EXPECT_EQ(ram[64 + i], i < 16 ? 0xfffeu : 7u);
    words[9] = 0x00e00231004f0300ULL; // CLPER.xor.umax r2, r0, r3.b0
    ASSERT_EQ(dispatch(), Compute::DONE);
    for (unsigned i = 0; i < 19; ++i) EXPECT_EQ(ram[64 + i], i == 18 ? UINT32_MAX : (i ^ 1));
    words[9] = 0x00e00230000f0300ULL; // broadcast lane 1
    ASSERT_EQ(dispatch(), Compute::DONE);
    EXPECT_EQ(ram[64], 1u);
    EXPECT_EQ(ram[82], 17u);
    words[9] = 0xc0610200002000e2ULL; // lane_id
    ASSERT_EQ(dispatch(), Compute::DONE);
    EXPECT_EQ(ram[82], 2u);
    words[9] = 0x0291020020060000ULL; // SEG_ADD.u64 r2:r3 = u0 + global_id
    ASSERT_EQ(dispatch(), Compute::DONE);
    EXPECT_EQ(ram[82], 274u);
    words[9] |= 1ULL << 39;
    EXPECT_EQ(dispatch(), Compute::BAD_SHADER);
}

static void tmex_m7_layout(std::array<uint32_t, 16384>& page)
{
    constexpr uint32_t base = 0x04000000;
    page[8] = 3;
    page[9] = 8;
    page[44] = 0x50000000;
    page[80] = base + 0x400;
    page[82] = page[83] = 0x140;
    for (unsigned i = 0; i < 7; ++i) {
        page[12 + i * 4] = base + (i < 3 ? i + 1 : 4 + (i - 3) * 3) * 4096;
        page[14 + i * 4] = page[15 + i * 4] = 4096;
    }
}

TEST(TmexAw, FirmwareChannel)
{
    tmex::Aw aw;
    aw.set_window(true, 1);
    std::array<uint32_t, 16384> page {};
    constexpr uint32_t base = 0x04000000;
    uint64_t ring[] = {
        0x220000000000000fULL, 0x0100000000004010ULL, 0x0102000000000001ULL, 0x3300000200000001ULL,
        0x2f00000000000000ULL, 0, 0, 0
    };
    unsigned fetches = 0;
    auto mem = [&](unsigned as, uint64_t va, void* data, size_t len, bool store, bool) {
        if (as == 1 && !store && len == 8 && va >= 0x1000 && va <= 0x1038) {
            std::memcpy(data, &ring[(va - 0x1000) / 8], len);
            ++fetches;
            return true;
        }
        if (as || va < base || len > sizeof(page) || va - base > sizeof(page) - len) return false;
        auto* p = reinterpret_cast<uint8_t*>(page.data()) + (va - base);
        if (store) std::memcpy(p, data, len);
        else std::memcpy(data, p, len);
        return true;
    };
    tmex_m7_layout(page);
    EXPECT_FALSE(aw.finish_boot(mem, true, true)); // No M7 publication.
    page[0] = 0x82000000;
    page[1] = 2;
    ASSERT_TRUE(aw.finish_boot(mem, true, true));
    EXPECT_EQ(page[0], 0x82000000u);
    EXPECT_EQ(page[1], 2u);
    EXPECT_EQ(page[4], 0x7087fu); // Compute, fragment, tiler, 8 SBs, 128 registers.
    uint32_t value = 1;
    ASSERT_TRUE(aw.access(0x1008, true, value));
    EXPECT_FALSE(aw.irq()); // global notification masked
    aw.mcu_group_irq();
    EXPECT_TRUE(aw.irq());
    ASSERT_TRUE(aw.access(0x1004, true, value));
    EXPECT_FALSE(aw.irq());
    ASSERT_TRUE(aw.access(0x1000, false, value));
    EXPECT_EQ(value, 1u << 31);
    auto* ci = &page[4096];
    auto* co = &page[7168];
    page[1024 + 6] = page[1024 + 384] = 1;
    ci[0] = 1;
    ci[20] = 1u << 28;
    ci[68] = 0x1000;
    ci[70] = 64;
    co[0] = 0x4000001;
    co[9] = 1;
    page[10240] = 40;
    tmex::Channel ch;
    auto write = [&](unsigned offset, uint32_t data) { return ch.access(offset, true, data); };
    ASSERT_TRUE(write(0x34034, 1));
    ASSERT_TRUE(write(0x34100, 0x1000));
    ASSERT_TRUE(write(0x34108, 0x1040));
    ASSERT_TRUE(write(0x34110, 0x1000));
    ASSERT_TRUE(write(0x34118, 0x1028));
    EXPECT_FALSE(write(0x34020, 0x77));
    ASSERT_TRUE(write(0x34020, 2));
    EXPECT_FALSE(aw.execute(mem, ch, 0)); // No VM reply yet.
    EXPECT_EQ(fetches, 0u);
    ci[0] = co[0];
    ch.ready = false; // Worker consumed START.
    ASSERT_TRUE(aw.execute(mem, ch, 0));
    EXPECT_EQ(fetches, 1u);
    ASSERT_EQ(ch.irq, tmex::Channel::TRAP);
    EXPECT_EQ(ch.trap, ring[0]);
    ASSERT_TRUE(write(0x3409c, 0x41000000));
    EXPECT_FALSE(ch.ready);
    ASSERT_TRUE(write(0x3409c, tmex::Channel::TRAP));
    EXPECT_FALSE(ch.ready);
    ASSERT_TRUE(write(0x3409c, tmex::Channel::EVENT));
    ASSERT_TRUE(ch.ready);
    ring[0] = 0; // Next lap starts with NOP.
    ASSERT_TRUE(aw.execute(mem, ch, 0));
    EXPECT_EQ(fetches, 4u);
    EXPECT_FALSE(ch.asserted());
    ASSERT_TRUE(write(0x340a0, tmex::Channel::EVENT));
    EXPECT_TRUE(ch.asserted());
    EXPECT_EQ(ch.irq, tmex::Channel::TRAP);
    EXPECT_EQ(ch.trap, ring[3]);
    ASSERT_TRUE(ch.access(0x38000, false, value));
    EXPECT_EQ(value, 0x4010u);
    ASSERT_TRUE(ch.access(0x38008, false, value));
    EXPECT_EQ(value, 1u);
    EXPECT_FALSE(ch.access(0x38200, false, value));
    ASSERT_TRUE(write(0x3409c, tmex::Channel::TRAP));
    ASSERT_TRUE(write(0x3409c, tmex::Channel::EVENT));
    page[10240] = 48; // AP posts another instruction before the M7 resumes.
    EXPECT_TRUE(ch.defer(2));
    EXPECT_TRUE(ch.defer(2));
    EXPECT_FALSE(ch.defer(4));
    EXPECT_EQ(ch.extracted(1), 0u);
    ASSERT_TRUE(aw.execute(mem, ch, 1));
    EXPECT_EQ(fetches, 5u);
    EXPECT_EQ(ch.irq, tmex::Channel::EMPTY);
    EXPECT_EQ(ch.pointer(4), 0x1028u);
    EXPECT_EQ(page[13312], 0u); // Only firmware can publish EXTRACT or the sync ACK.
    EXPECT_EQ(co[0], 0x4000001u);
    EXPECT_FALSE(aw.irq());
    ASSERT_TRUE(write(0x3409c, tmex::Channel::EVENT));
    page[13312] = 40;
    EXPECT_EQ(ch.extracted(0), 2u);
    EXPECT_EQ(ch.extracted(0), 0u);
    EXPECT_FALSE(ch.defer(2));
    ASSERT_TRUE(write(0x34118, 0x1038));
    EXPECT_FALSE(aw.execute(mem, ch, 2)); // Beyond the published tail.
    ASSERT_TRUE(write(0x34118, 0x1040));
    EXPECT_FALSE(aw.execute(mem, ch, 2)); // Outside the ring.
    ASSERT_TRUE(write(0x34118, 0x1030));
    page[10240] = 72; // AP wraps while the channel still points into this lap.
    ASSERT_TRUE(aw.execute(mem, ch, 2));
    EXPECT_EQ(fetches, 6u);
    EXPECT_EQ(ch.pointer(4), 0x1030u);
    ASSERT_TRUE(write(0x3409c, tmex::Channel::EVENT));
    page[13312] = 48;
    ASSERT_TRUE(write(0x34118, 0x1008));
    ASSERT_TRUE(aw.execute(mem, ch, 3));
    EXPECT_EQ(fetches, 9u);
    EXPECT_EQ(ch.pointer(4), 0x1008u);
}

// M7 register/queue harness. The test issues the firmware commands and
// acknowledges traps explicitly, without emulating an answer in the worker.
class TmexFirmwareStreams : public ::testing::Test {
protected:
    tmex::Aw aw;
    tmex::Channels bank;
    std::array<uint32_t, 16384> page {};
    uint64_t ring[2][16] {};
    uint64_t program[16] {
        0x0000000700300018ULL, 64, 0, 0, 112, 0, 0, 0,
        0x3f21009c00000000ULL // STORE.i128.end global x, y, z, r3
    };
    unsigned writes = 0;

    tmex::Channel& compute(unsigned groups)
    {
        ring[0][0] = 0x0108000000000020ULL;
        ring[0][1] = 0x0209000001000000ULL;
        ring[0][2] = 0x0225000000000000ULL | groups;
        ring[0][3] = 0x0226000000000001ULL;
        ring[0][4] = 0x0227000000000001ULL;
        ring[0][5] = 0x0400000000000001ULL;
        ring[0][6] = 0x0204000000000042ULL;
        return start(0, 7);
    }

    void SetUp() override
    {
        aw.set_window(true, 1);
        tmex_m7_layout(page);
        page[0] = 0x82000000;
        page[1] = 2;
        ASSERT_TRUE(aw.finish_boot(*this, true, true));
        page[1024 + 6] = page[1024 + 384] = 1;
        page[4096] = page[7168] = 0x4000001;
        page[4096 + 20] = 2u << 28;
    }

    tmex::Channel& start(unsigned cs, unsigned count)
    {
        const unsigned base = 0x1000 + cs * 128;
        page[4096 + 68 + 32 * cs] = base;
        page[4096 + 70 + 32 * cs] = 128;
        page[10240 + 16 * cs] = count * 8;
        auto& ch = bank.streams[cs];
        ch.stream = cs;
        ch.config = 1;
        ch.ring[0] = ch.ring[4] = base;
        ch.ring[2] = base + 128;
        ch.ring[6] = base + count * 8;
        ch.command = 2;
        return ch;
    }

public:
    bool operator()(unsigned as, uint64_t va, void* data, size_t len, bool store, bool)
    {
        constexpr uint32_t base = 0x04000000;
        if (as == 1 && store && va == 112 && len == 16) {
            uint32_t x;
            std::memcpy(&x, data, sizeof(x));
            return x == writes++;
        }
        if (!as && va >= base && len <= sizeof(page) && va - base <= sizeof(page) - len) {
            auto* p = reinterpret_cast<uint8_t*>(page.data()) + (va - base);
            if (store) std::memcpy(p, data, len);
            else std::memcpy(data, p, len);
        } else if (as == 1 && !store && va >= 0x1000 && va < 0x1100 && !(va & 7) && len == 8) {
            std::memcpy(data, &ring[(va - 0x1000) / 128][(va & 127) / 8], len);
        } else if (as == 1 && !store && len <= sizeof(program) && va <= sizeof(program) - len) {
            std::memcpy(data, reinterpret_cast<const uint8_t*>(program) + va, len);
        } else return false;
        return true;
    }
};

TEST_F(TmexFirmwareStreams, PreservePanvkContextAcrossSubmissions)
{
    auto& ch = start(0, 2);
    ring[0][0] = 0x017a0000fffde2c0ULL; // PanVK CS subqueue context, SR122:123
    ring[0][1] = 0x027f000000000042ULL;
    ASSERT_TRUE(aw.execute(*this, ch, 1));
    uint32_t value = 0;
    ASSERT_TRUE(ch.access(0x381fc, false, value));
    EXPECT_EQ(value, 0x42u);
    EXPECT_FALSE(ch.access(0x38200, false, value));
    auto& sibling = start(1, 1);
    ASSERT_TRUE(aw.execute(*this, sibling, 2, 1));
    EXPECT_EQ(sibling.regs[122], 0u);
    page[13312] = 16;
    page[10240] = 24;
    ring[0][2] = 0x11007a0000000008ULL; // ADD_IMM64
    ch.ring[6] += 8;
    ch.irq = 0;
    ASSERT_TRUE(aw.execute(*this, ch, 3));
    EXPECT_EQ(ch.regs[0], 0xfffde2c8u);
    EXPECT_EQ(ch.regs[127], 0u); // Kernel scratch.
}

TEST_F(TmexFirmwareStreams, RejectInvalidHeapSequenceAndRegisters)
{
    auto& ch = start(0, 1);
    for (uint64_t cmd : {0x0280000000000001ULL, 0x147f000000030000ULL, 0x3100000000000000ULL,
                         0x0900000000000000ULL, 0x0b00565800000001ULL, 0x0e000000381c0000ULL}) {
        ring[0][0] = cmd;
        EXPECT_FALSE(aw.execute(*this, ch, 1));
    }
    start(0, 4);
    ring[0][0] = 0x0148000000000040ULL;
    ring[0][1] = 0x3000480000000000ULL;
    ring[0][2] = 0x3100000000000000ULL;
    ring[0][3] = 0x3100000100000000ULL; // Missing FINISH_TILING.
    EXPECT_FALSE(aw.execute(*this, ch, 2));
}

TEST_F(TmexFirmwareStreams, RenderPassThroughFirmwareChannel)
{
    auto& ch = start(0, 10);
    ring[0][0] = 0x0148000000000040ULL;
    ring[0][1] = 0x3000480000000000ULL;
    ring[0][2] = 0x3100000000000000ULL;
    ring[0][3] = 0x0900000000000000ULL;
    ring[0][4] = 0x3100000100000000ULL;
    ring[0][5] = 0x2200000000000002ULL;
    ring[0][6] = 0x0126000000000200ULL;
    ring[0][7] = 0x0e000000381c0000ULL;
    ring[0][8] = 0x0b00565800000001ULL;
    ring[0][9] = 0x3000480000000000ULL; // May replace the heap after completion.
    uint32_t rgba = 0;
    auto mem = [&](unsigned as, uint64_t va, void* data, size_t size, bool store, bool exec) {
        if (as == 1 && !store && va == 0x200 && size == 64) {
            const uint32_t rt[16] {1u << 26, 0x86888299, 0, 0, 0, 0, 0, 0,
                                   0x400, 0, 64, 0, 0x44332211};
            std::memcpy(data, rt, size);
            return true;
        }
        if (as == 1 && store && va == 0x400 && size == 4) {
            std::memcpy(&rgba, data, size);
            return true;
        }
        return (*this)(as, va, data, size, store, exec);
    };
    ASSERT_TRUE(aw.execute(mem, ch, 1));
    EXPECT_EQ(ch.irq, tmex::Channel::TRAP);
    EXPECT_EQ(rgba, 0u);
    ch.bindings[1] = 0x80000000;
    ch.irq = 0;
    ASSERT_TRUE(aw.execute(mem, ch, 2));
    EXPECT_EQ(ch.irq, tmex::Channel::EMPTY);
    EXPECT_EQ(rgba, 0x44332211u);
}

TEST_F(TmexFirmwareStreams, WaitAndSignalOnSeparateChannels)
{
    auto& waiter = start(1, 5);
    auto& producer = start(0, 3);
    ring[0][0] = ring[1][0] = 0x0100000000004010ULL;
    ring[0][1] = ring[1][1] = 0x0102000000000001ULL;
    ring[0][2] = 0x3300000200000001ULL; // SYNC_ADD64
    ring[1][2] = 0x3500000210000001ULL; // SYNC_WAIT64.gt
    ring[1][3] = 0x2700000250000000ULL; // SYNC_WAIT32.ge
    ring[1][4] = 0x0204000000000042ULL;
    waiter.stream = 2;
    EXPECT_FALSE(aw.execute(*this, waiter, 0, 1)); // CS2 not configured.
    waiter.stream = 1;
    ASSERT_TRUE(aw.execute(*this, waiter, 0, 1));
    ASSERT_EQ(waiter.irq, tmex::Channel::TRAP);
    EXPECT_EQ(waiter.trap, ring[1][2]);
    EXPECT_EQ(waiter.regs[0], 0x4010u);
    EXPECT_EQ(waiter.regs[2], 1u);
    EXPECT_FALSE(bank.defer(2));
    EXPECT_FALSE(aw.execute(*this, waiter, 0, 1)); // M7 has not acknowledged.
    auto command = [&](tmex::Channel& ch, unsigned addr, uint32_t value) {
        return ch.access(addr, true, value);
    };
    const auto ack = tmex::Channel::EVENT | tmex::Channel::TRAP;
    ASSERT_TRUE(command(waiter, 0x34020, 4)); // M7 parks the waiter.
    ASSERT_TRUE(command(waiter, 0x3409c, ack));
    EXPECT_FALSE(waiter.ready);
    ASSERT_TRUE(aw.execute(*this, producer, 1));
    ASSERT_EQ(producer.irq, tmex::Channel::TRAP);
    EXPECT_EQ(producer.trap, ring[0][2]);
    ASSERT_TRUE(command(producer, 0x3409c, ack));
    ASSERT_TRUE(aw.execute(*this, producer, 2));
    ASSERT_EQ(producer.irq, tmex::Channel::EMPTY);
    EXPECT_FALSE(bank.defer(2)); // Shared doorbell still reaches CS1.
    EXPECT_EQ(bank.extracted(0, 1), 0u);
    EXPECT_EQ(bank.extracted(0, 0), 2u);
    EXPECT_EQ(page[13328], 0u);
    ASSERT_TRUE(command(waiter, 0x34020, 2));
    ASSERT_TRUE(aw.execute(*this, waiter, 3, 1));
    ASSERT_EQ(waiter.irq, tmex::Channel::TRAP);
    EXPECT_EQ(waiter.trap, ring[1][3]);
    ASSERT_TRUE(command(waiter, 0x3409c, ack));
    ASSERT_TRUE(aw.execute(*this, waiter, 4, 1));
    EXPECT_EQ(waiter.irq, tmex::Channel::EMPTY);
    EXPECT_EQ(waiter.regs[4], 0x42u);
    EXPECT_EQ(producer.regs[4], 0u);
    EXPECT_EQ(waiter.pointer(4), 0x10a8u);
    EXPECT_EQ(page[13328], 0u); // Only the firmware can publish EXTRACT.
}

TEST_F(TmexFirmwareStreams, PanvkGroupSignalTrapsToFirmware)
{
    auto& ch = start(0, 3);
    ring[0][0] = 0x0142000000001020ULL;
    ring[0][1] = 0x0144000000000001ULL;
    ring[0][2] = 0x3310424400000003ULL; // Reserved scope 1.
    EXPECT_FALSE(aw.execute(*this, ch, 0));
    ring[0][2] = 0x3310424400000005ULL; // Indirect defer, CSG scope.
    ASSERT_TRUE(aw.execute(*this, ch, 1));
    EXPECT_EQ(ch.irq, tmex::Channel::TRAP);
    EXPECT_EQ(ch.trap, ring[0][2]);
    EXPECT_EQ(ch.regs[66], 0x1020u);
}

TEST_F(TmexFirmwareStreams, RejectMalformedWait)
{
    auto& ch = start(1, 2);
    ring[1][0] = 0x0100000000004018ULL;
    ring[1][1] = 0x3500000210000001ULL;
    EXPECT_FALSE(aw.execute(*this, ch, 0, 1)); // Misaligned 64-bit sync object.
    ring[1][1] = 0x2700000230000000ULL;
    EXPECT_FALSE(aw.execute(*this, ch, 1, 1)); // Unknown condition.
    ring[1][1] = 0x2700000200000002ULL;
    EXPECT_FALSE(aw.execute(*this, ch, 2, 1)); // Non-system scope.
    EXPECT_EQ(ch.irq, 0u);
    EXPECT_EQ(ch.pointer(4), ch.pointer(0));
}

TEST_F(TmexFirmwareStreams, DispatchLimitFollowsKernelJobs)
{
    // Five root CALLs are five separate submissions. The same five CALLs
    // inside a user stream must share the four-dispatch limit across traps.
    constexpr uint64_t call = 0x20005c5e00000000ULL;
    ring[1][0] = 0x220000000000000fULL; // REQ_RESOURCE
    ring[1][1] = 0x0108000000000020ULL;
    ring[1][2] = 0x0209000001000000ULL;
    ring[1][3] = 0x0225000000000001ULL;
    ring[1][4] = 0x0226000000000001ULL;
    ring[1][5] = 0x0227000000000001ULL;
    ring[1][6] = 0x0400000000000001ULL;
    for (bool nested : { false, true }) {
        SCOPED_TRACE(nested);
        auto& ch = start(0, nested ? 3 : 7);
        ch.bindings[0] = 0x80000000;
        ring[0][0] = 0x015c000000001040ULL;
        ring[0][1] = 0x025e000000000038ULL;
        ring[0][2] = call;
        auto* jobs = ring[0] + (nested ? 8 : 0);
        jobs[0] = 0x015c000000001080ULL;
        jobs[1] = 0x025e000000000038ULL;
        std::fill_n(jobs + 2, 5, call);
        for (unsigned i = 0; i < 5; ++i) {
            ASSERT_TRUE(aw.execute(*this, ch, i));
            ASSERT_EQ(ch.irq, tmex::Channel::TRAP);
            ASSERT_EQ(ch.trap, ring[1][0]);
            EXPECT_EQ(ch.linear, (std::array<uint64_t, 3>{0x1080, 0x10b8, 0x1088}));
            EXPECT_EQ(writes, i ? 1u : 0u);
            writes = 0;
            uint32_t ack = tmex::Channel::EVENT | tmex::Channel::TRAP;
            ASSERT_TRUE(ch.access(0x3409c, true, ack));
        }
        EXPECT_EQ(aw.execute(*this, ch, 5), !nested);
        EXPECT_EQ(writes, nested ? 0u : 1u);
        EXPECT_EQ(ch.pointer(4), nested ? 0x1000u : 0x1038u);
        writes = 0;
        ch = {};
        page[13312] = 0;
    }
}

TEST_F(TmexFirmwareStreams, PreemptAndRebindDuringDispatch)
{
    auto& first = compute(4099);
    // Fragment and tiler grants alone do not authorize compute.
    first.bindings[1] = first.bindings[2] = 0x80000000;
    EXPECT_FALSE(aw.execute(*this, first, 9));
    EXPECT_EQ(writes, 0u);
    first.bindings = {0x80000000, 0, 0};
    ASSERT_TRUE(aw.execute(*this, first, 10));
    ASSERT_EQ(writes, 4096u);
    ASSERT_TRUE(first.ready);
    EXPECT_EQ(first.irq, 0u);
    EXPECT_EQ(first.pointer(4), first.pointer(0));
    EXPECT_EQ(first.regs[4], 0u);
    EXPECT_FALSE(bank.defer(2));
    uint32_t save = 6;
    ASSERT_TRUE(first.access(0x34020, true, save));
    ASSERT_FALSE(first.ready);
    ASSERT_TRUE(aw.execute(*this, start(1, 1), 11, 1));
    EXPECT_EQ(bank.streams[1].irq, tmex::Channel::EMPTY);
    auto& resumed = bank.streams[2];
    std::copy_n(first.ring, 8, resumed.ring);
    resumed.command = 2;
    resumed.config = 1;
    resumed.bindings[0] = 0x80000000;
    ASSERT_TRUE(aw.execute(*this, resumed, 12, 2));
    EXPECT_EQ(writes, 4099u);
    EXPECT_EQ(resumed.regs[4], 0x42u);
    EXPECT_EQ(resumed.irq, tmex::Channel::EMPTY);
    EXPECT_EQ(resumed.pointer(4), 0x1038u);
    EXPECT_FALSE(resumed.ready);
}

TEST_F(TmexFirmwareStreams, PeerRetiresDuringSingleInvocation)
{
    // Exercise the default functional scheduler without firmware channel grants.
    aw.reset();
    aw.set_window(true, 1);
    page.fill(0);
    tmex_m7_layout(page);
    ASSERT_TRUE(aw.service(*this, 0x3100, 2));
    page[1024 + 6] = page[1024 + 64] = page[1024 + 128] = page[1024 + 384] = 1;
    page[4096] = 1;
    page[4096 + 20] = 2u << 28;
    ASSERT_TRUE(aw.service(*this, 0x80000, 1));
    page[4096] = page[7168];
    compute(1);
    start(1, 1);
    program[11] = program[8];
    program[8] = 0x006d020000012cc0ULL; // 300 iterations
    program[9] = 0x006c02ffffffff02ULL; // --r2
    program[10] = 0x2ab80007fffffe02ULL; // while (r2)
    ASSERT_TRUE(aw.service(*this, 0x90000, 1));
    EXPECT_EQ(aw.runnable_doorbells(), 2u);
    EXPECT_EQ(page[7168 + 64 + 24], 0u); // Not blocked on a sync object.
    EXPECT_EQ(page[13312], 0u);
    EXPECT_EQ(page[13328], 8u);
    EXPECT_EQ(writes, 0u);
    ASSERT_TRUE(aw.service(*this, 0x90000, 1));
    EXPECT_EQ(aw.runnable_doorbells(), 0u);
    EXPECT_EQ(page[13312], 56u);
    EXPECT_EQ(writes, 1u);
}

TEST_F(TmexFirmwareStreams, SaveDuringStoreRetiresExactlyOnce)
{
    auto& first = compute(1);
    first.bindings[0] = 0x80000000;
    program[10] = program[8];
    program[8] = 0x0321009c00000000ULL; // STORE.i128 without END
    program[9] = 0x006c000000000100ULL; // ++r0, followed by the second store
    auto request_save = [&](unsigned as, uint64_t va, void* data, size_t len, bool store, bool exec) {
        if (as == 1 && store && va == 112) {
            uint32_t save = 6;
            if (!first.access(0x34020, true, save)) return false;
        }
        return (*this)(as, va, data, len, store, exec);
    };
    ASSERT_TRUE(aw.execute(request_save, first, 7));
    ASSERT_EQ(first.irq, tmex::Channel::SAVED);
    EXPECT_EQ(writes, 1u);
    EXPECT_EQ(first.pointer(4), first.pointer(0));
    auto& other = bank.streams[2];
    std::copy_n(first.ring, 8, other.ring);
    other.config = 1;
    other.bindings[0] = 0x80000000;
    other.command = 2;
    ASSERT_TRUE(aw.execute(*this, other, 9, 2));
    EXPECT_EQ(other.irq, tmex::Channel::EMPTY);
    EXPECT_EQ(writes, 2u);
    EXPECT_EQ(other.pointer(4), 0x1038u);
    EXPECT_EQ(other.regs[4], 0x42u);
}

TEST_F(TmexFirmwareStreams, ProducerAppendsDuringEmptyIrq)
{
    auto& ch = start(0, 1);
    ASSERT_TRUE(aw.execute(*this, ch, 1));
    ASSERT_EQ(ch.irq, tmex::Channel::EMPTY);
    page[13312] = 8; // M7 publishes EXTRACT.
    page[10240] = 16;
    ring[0][1] = 0x0204000000000042ULL;
    auto write = [&](unsigned addr, uint32_t value) { return ch.access(addr, true, value); };
    ASSERT_TRUE(write(0x34118, 0x1010)); // M7 leaves RUN asserted.
    EXPECT_FALSE(ch.ready);
    ASSERT_TRUE(write(0x3409c, tmex::Channel::EMPTY));
    EXPECT_FALSE(ch.ready);
    ASSERT_TRUE(write(0x3409c, tmex::Channel::EVENT));
    ASSERT_TRUE(ch.ready);
    ASSERT_TRUE(aw.execute(*this, ch, 2));
    EXPECT_EQ(ch.regs[4], 0x42u);
    EXPECT_EQ(ch.irq, tmex::Channel::EMPTY);
    ASSERT_TRUE(write(0x3409c, tmex::Channel::EVENT));
    EXPECT_FALSE(ch.ready); // No new producer position.
}

TEST(TmexAw, ChannelReuseBeforeSaveAck)
{
    tmex::Channel ch;
    auto write = [&](unsigned offset, uint32_t v) { return ch.access(offset, true, v); };
    ASSERT_TRUE(write(0x340a0, tmex::Channel::SAVED));
    ASSERT_TRUE(write(0x34020, 6));
    ASSERT_TRUE(ch.asserted());
    ASSERT_TRUE(write(0x34020, 0));
    ASSERT_TRUE(write(0x34000, 0x100));
    ASSERT_TRUE(write(0x34020, 2));
    EXPECT_FALSE(ch.ready);
    ASSERT_TRUE(write(0x3409c, tmex::Channel::EVENT));
    EXPECT_TRUE(ch.asserted());
    EXPECT_FALSE(ch.ready);
    ASSERT_TRUE(write(0x3409c, tmex::Channel::SAVED));
    EXPECT_FALSE(ch.asserted());
    EXPECT_TRUE(ch.ready);
    ch.ready = false;
    ASSERT_TRUE(write(0x3409c, tmex::Channel::SAVED));
    EXPECT_FALSE(ch.ready);
    ASSERT_TRUE(write(0x340a0, tmex::Channel::STOPPED));
    ASSERT_TRUE(write(0x34020, 0));
    EXPECT_TRUE(ch.asserted());
    ASSERT_TRUE(write(0x3409c, tmex::Channel::STOPPED));
    EXPECT_FALSE(ch.asserted());
    EXPECT_FALSE(ch.ready);
}

TEST(TmexAw, SiblingStreamsShareCompute)
{
    tmex::Channels bank;
    auto write = [&](unsigned addr, uint32_t value) { return bank.access(addr, true, value); };
    ASSERT_TRUE(write(0x31000, 2));
    ASSERT_TRUE(write(0x34034, 1));
    ASSERT_TRUE(write(0x34028, 0x80000000));
    ASSERT_TRUE(write(0x34234, 1));
    EXPECT_FALSE(write(0x34228, 0x80000000)); // Duplicate CS.
    ASSERT_TRUE(write(0x34200, 0x101));
    EXPECT_FALSE(write(0x34228, 0x80000000)); // Different CSG.
    ASSERT_TRUE(write(0x34200, 1));
    ASSERT_TRUE(write(0x34234, 2));
    EXPECT_FALSE(write(0x34228, 0x80000000)); // Different JASID.
    ASSERT_TRUE(write(0x34234, 1));
    ASSERT_TRUE(write(0x34228, 0x80000000));
    ASSERT_TRUE(write(0x32000, 2));
    ASSERT_TRUE(write(0x3402c, 0x80000000));
    EXPECT_FALSE(write(0x3422c, 0x80000000)); // Fragment remains exclusive.
    ASSERT_TRUE(write(0x34220, 6));
    EXPECT_EQ(bank.streams[1].bindings[0], 0u);
    EXPECT_EQ(bank.streams[0].bindings[0], 0x80000000u);
    ASSERT_TRUE(write(0x34228, 0x80000000));
    ASSERT_TRUE(write(0x31000, 6));
    EXPECT_EQ(bank.streams[0].bindings[0], 0u);
    EXPECT_EQ(bank.streams[1].bindings[0], 0u);
    EXPECT_EQ(bank.streams[0].bindings[1], 0x80000000u);
}

TEST(TmexAw, ChannelDumpRegisters)
{
    tmex::Channels bank;
    uint32_t data = 0;
    auto read = [&](unsigned addr) {
        EXPECT_TRUE(bank.access(addr, false, data));
        return data;
    };
    for (unsigned i = 0; i < bank.streams.size(); ++i) {
        const unsigned base = 0x34000 + i * 0x200, regs = 0x38000 + i * 0x400;
        auto& ch = bank.streams[i];
        ch.command = 2;
        ch.linear = {0x100000010ull + i, 0x100000050ull, 0x100000018ull};
        ch.regs[95] = 17 + i;
        EXPECT_EQ(read(base + 0x130), 16u + i);
        EXPECT_EQ(read(base + 0x134), 1u);
        EXPECT_EQ(read(base + 0x138), 80u);
        EXPECT_EQ(read(base + 0x140), 24u);
        EXPECT_EQ(read(regs + 0x17c), 17u + i);
        EXPECT_FALSE(bank.access(regs + 0x17c, true, data));
        EXPECT_FALSE(bank.access(base + 0x130, true, data));
        EXPECT_FALSE(bank.access(regs + 0x3bc, false, data));
        EXPECT_EQ(read(regs + 0x3c0), 0u);
        EXPECT_EQ(read(regs + 0x3fc), 0u);
        EXPECT_FALSE(bank.access(regs + 0x3fc, true, data));
        data = 7 + i;
        ASSERT_TRUE(bank.access(base + 0x5c, true, data));
        EXPECT_EQ(read(base + 0x5c), 7u + i);
        data = 6;
        ASSERT_TRUE(bank.access(base + 0x20, true, data));
        EXPECT_EQ(read(base + 0x130), 0u);
    }
}

TEST(TmexAw, IteratorIdleAfterLastBinding)
{
    tmex::Channels bank;
    auto write = [&](unsigned addr, uint32_t value) { return bank.access(addr, true, value); };
    const auto& it = bank.iterators[0];
    ASSERT_TRUE(write(0x31000, 2));
    ASSERT_TRUE(write(0x310d8, 1));
    ASSERT_TRUE(write(0x34034, 1));
    ASSERT_TRUE(write(0x34234, 1));
    ASSERT_TRUE(write(0x34200, 1));
    ASSERT_TRUE(write(0x34028, 0x80000000));
    ASSERT_TRUE(write(0x34228, 0x80000000));
    ASSERT_TRUE(write(0x310d4, 0x1c7));
    ASSERT_TRUE(write(0x34028, 0));
    EXPECT_EQ(it.cause(), 0u);
    ASSERT_TRUE(write(0x34228, 0));
    EXPECT_EQ(it.cause(), 2u);
    ASSERT_TRUE(write(0x310d8, 2));
    EXPECT_EQ(it.cause(), 0u);
    ASSERT_TRUE(write(0x310d4, 0x1c7));
    EXPECT_EQ(it.cause(), 0u);

    // SAVE and RESET can implicitly drop the final binding.
    for (uint32_t command : {6u, 0u}) {
        ASSERT_TRUE(write(0x34028, 0x80000000));
        ASSERT_TRUE(write(0x34020, command));
        EXPECT_EQ(it.cause(), 2u);
        ASSERT_TRUE(write(0x310d8, 2));
        ASSERT_TRUE(write(0x34020, command));
        EXPECT_EQ(it.cause(), 0u);
    }

    // Firmware can also arm the idle IRQ after unbinding and clearing it.
    ASSERT_TRUE(write(0x310d4, 0x1c5));
    ASSERT_TRUE(write(0x310d4, 0x1c7));
    EXPECT_EQ(it.cause(), 2u);
    ASSERT_TRUE(write(0x310d4, 0x1c5));
    ASSERT_TRUE(write(0x310d8, 2));
    ASSERT_TRUE(write(0x31000, 0));
    ASSERT_TRUE(write(0x310d4, 2));
    EXPECT_EQ(it.cause(), 0u);
    EXPECT_EQ(bank.iterators[1].cause(), 0u);
}

TEST(TmexAw, TimestampRollover)
{
    tmex::Aw aw;
    aw.set_window(true, 1);
    auto read = [&](uint64_t ns) {
        uint32_t lo = 0, hi = 0;
        EXPECT_TRUE(aw.access(0x3098, false, lo, ns));
        EXPECT_TRUE(aw.access(0x309c, false, hi, ns));
        return (uint64_t(hi) << 32) | lo;
    };
    constexpr uint64_t wrap = 8ull << 32;
    EXPECT_EQ(read(wrap - 1), 0xffffffffu);
    EXPECT_EQ(read(wrap), 1ull << 32);
    EXPECT_EQ(read(wrap + 7), read(wrap));
    EXPECT_EQ(read(wrap + 8), (1ull << 32) + 1);
}

TEST(TmexAw, SharedScoreboardSelection)
{
    tmex::Channels ch;
    auto write = [&](unsigned offset, uint32_t v) { return ch.access(offset, true, v); };
    ASSERT_TRUE(write(0x36080, 1));
    ASSERT_TRUE(write(0x36040, 7));
    ASSERT_TRUE(write(0x36080, 15));
    EXPECT_FALSE(write(0x36080, 16));
    ASSERT_TRUE(write(0x36080, 2));
    uint32_t v = 0;
    ASSERT_TRUE(ch.access(0x36040, false, v));
    EXPECT_EQ(v, 0u);
    ASSERT_TRUE(ch.access(0x3600c, false, v));
    EXPECT_EQ(v, 0xffu);
    ASSERT_TRUE(write(0x36080, 1));
    ASSERT_TRUE(ch.access(0x36040, false, v));
    EXPECT_EQ(v, 7u);
    ASSERT_TRUE(write(0x3605c, 1));
    ASSERT_TRUE(ch.access(0x3600c, false, v));
    EXPECT_EQ(v, 0x7eu);
    ASSERT_TRUE(write(0x36040, 0));
    ASSERT_TRUE(ch.access(0x3600c, false, v));
    EXPECT_EQ(v, 0x7fu);
    EXPECT_FALSE(write(0x3600c, 0));
}

TEST(TmexAw, ReserveScoreboardsWhileVictimRetires)
{
    tmex::Channels channels;
    auto write = [&](unsigned addr, uint32_t value) { return channels.access(addr, true, value); };
    // Each resident stream uses one group and one CS scoreboard. The M7
    // assigns a replacement pair before acknowledging the old group's IRQ.
    for (unsigned i = 0; i < 4; ++i) {
        ASSERT_TRUE(write(0x34078 + 0x200 * i, ((2 * i + 1) << 8) | (2 * i)));
        ASSERT_TRUE(write(0x34020 + 0x200 * i, 2));
    }
    EXPECT_EQ(channels.idle(), 0xff00u);
    ASSERT_TRUE(write(0x34020, 6));
    ASSERT_TRUE(write(0x360c0, 1));
    EXPECT_EQ(channels.retired(), 1u);
    ASSERT_TRUE(write(0x34078, 0x801));
    ASSERT_TRUE(write(0x34020, 2));
    EXPECT_EQ(channels.idle(), 0xfe01u);
    EXPECT_EQ(channels.retired(), 1u);
    ASSERT_TRUE(write(0x36080, 8));
    ASSERT_TRUE(write(0x36040, 3));
    uint32_t counter = 0;
    ASSERT_TRUE(write(0x36080, 0));
    ASSERT_TRUE(channels.access(0x36040, false, counter));
    EXPECT_EQ(counter, 0u);
    ASSERT_TRUE(write(0x36080, 8));
    ASSERT_TRUE(channels.access(0x36040, false, counter));
    EXPECT_EQ(counter, 3u);
}

TEST(TmexAw, ScoreboardsRetireOnDrain)
{
    tmex::Channels ch;
    uint32_t v = 0;
    auto write = [&](unsigned offset, uint32_t data) { return ch.access(offset, true, data); };
    ASSERT_TRUE(write(0x34078, 0x201));
    ASSERT_TRUE(write(0x34020, 2));
    ASSERT_TRUE(write(0x34278, 0x302));
    ASSERT_TRUE(write(0x34220, 2));
    ASSERT_TRUE(write(0x360c0, 0xe));
    ASSERT_TRUE(ch.access(0x360e0, false, v));
    EXPECT_EQ(v, 0u);
    ASSERT_TRUE(write(0x34020, 4));
    ASSERT_TRUE(ch.access(0x360e0, false, v));
    EXPECT_EQ(v, 2u); // Slot 2 is still owned by CSHWIF 1.
    ASSERT_TRUE(write(0x34220, 4));
    EXPECT_EQ(ch.retired(), 0xeu);
    ASSERT_TRUE(write(0x360c0, 0));
    EXPECT_EQ(ch.retired(), 0u);
    EXPECT_FALSE(ch.access(0x360e0, true, v));
    EXPECT_FALSE(ch.access(0x36041, false, v));
}

TEST(TmexAw, PerGroupDeferredDoorbells)
{
    tmex::Channels bank;
    bank.streams[0].draining[0] = 2;
    bank.streams[1].draining[0] = 4;
    EXPECT_TRUE(bank.defer(2));
    EXPECT_TRUE(bank.defer(4));
    EXPECT_FALSE(bank.defer(8));
    EXPECT_EQ(bank.extracted(1), 4u);
    EXPECT_EQ(bank.extracted(1), 0u);
    EXPECT_TRUE(bank.defer(2));
    EXPECT_EQ(bank.extracted(0), 2u);
    EXPECT_FALSE(bank.defer(2));
}
