// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <array>
#include "tmex_mmu.h"

namespace tmex {

// Architecture 15 AS registers (panthor_hw.c and panthor_regs.h).
class AddressSpaces {
    struct Bank {
        uint32_t config[14] {};
        Mmu mmu;
        uint32_t fault = 0;
        uint64_t fault_va = 0;
        bool enabled = false;
    };
    std::array<Bank, 16> banks {};
    std::array<uint32_t, 8> alloc {};
    uint32_t raw = 0, mask = 0;

public:
    bool irq() const { return (raw & mask) != 0; }

    bool access(unsigned reg, bool write, uint32_t& value)
    {
        auto rw = [&](uint32_t& word) {
            if (write) word = value;
            else value = word;
            return true;
        };
        if (reg & 3) return false;
        if (reg == 0x2000 && !write) value = raw;
        else if (reg == 0x2004 && write) raw &= ~value;
        else if (reg == 0x2008) return rw(mask);
        else if (reg == 0x200c && !write) value = raw & mask;
        else if (reg >= 0x2110 && reg < 0x2130) return rw(alloc[(reg - 0x2110) / 4]);
        else {
            if (reg < 0x2800 || reg >= 0x3000) return false;
            unsigned as = (reg - 0x2800) / 128;
            auto& bank = banks[as];
            auto& mmu = bank.mmu;
            const unsigned off = reg & 127;
            if (off < 0x18 || off == 0x30 || off == 0x34) return rw(bank.config[off / 4]);
            if (off == 0x18 && write) {
                if (value == 1) { // UPDATE latches the translation parameters
                    const uint32_t cfg = bank.config[12];
                    mmu.ttbr = bank.config[0] | (uint64_t(bank.config[1]) << 32);
                    mmu.va_bits = 55 - ((cfg >> 6) & 63);
                    mmu.privileged = as == 0;
                    bank.enabled = (cfg & 15) == 6 && mmu.va_bits >= 32 && mmu.va_bits <= 48;
                }
                // The worker discards translations across every yield.
                return value <= 5;
            }
            if (write) return false;
            switch (off) {
            case 0x1c: value = bank.fault; break;
            case 0x20: value = uint32_t(bank.fault_va); break;
            case 0x24: value = bank.fault_va >> 32; break;
            case 0x28: value = 0; break;
            default: return false;
            }
        }
        return true;
    }

    template <typename Bus>
    bool transfer(Bus& bus, unsigned as, uint64_t va, uint8_t* bytes, size_t len,
                  bool write, bool execute = false, Mmu::Translations* cache = nullptr)
    {
        if (as >= banks.size()) return false;
        auto& bank = banks[as];
        if (!bank.enabled) {
            bank.mmu.fault = (execute ? 0x100 : write ? 0x300 : 0x200) | 0xc0;
            bank.mmu.fault_va = va;
        } else if (bank.mmu.transfer(bus, va, bytes, len, write, execute, cache)) {
            return true;
        }
        if (!(raw & (1u << as))) {
            bank.fault = bank.mmu.fault;
            bank.fault_va = bank.mmu.fault_va;
            raw |= 1u << as;
        }
        return false;
    }
};
} // namespace tmex
