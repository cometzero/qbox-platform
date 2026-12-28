// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace tmex {

// Panthor ARM_64_LPAE_S1, 4 KiB granule.
// Bus must restrict physical accesses (including descriptor reads) to DMA RAM.
struct Mmu {
    // Scoped to a synchronous doorbell. Keep the bus live on every data beat.
    struct Translations {
        struct Entry {
            uint64_t tag = UINT64_MAX, root = 0, pa = 0;
        } entries[64];
    };

    uint64_t ttbr = 0, fault_va = 0;
    uint32_t fault = 0;
    unsigned va_bits = 48, pa_bits = 48;
    bool privileged = false;

    template <typename Bus>
    bool transfer(Bus& bus, uint64_t va, uint8_t* bytes, size_t len, bool write,
                  bool execute = false, Translations* cache = nullptr)
    {
        fault = 0;
        fault_va = 0;
        auto fail = [&](unsigned exception) {
            // AS_FAULTSTATUS access type and Panthor exception code.
            fault = (execute ? 0x100 : write ? 0x300 : 0x200) | exception;
            fault_va = va;
            return false;
        };
        if (!bytes || !len || (write && execute) || va_bits < 32 || va_bits > 48 ||
            pa_bits < 32 || pa_bits > 48 || va >= (1ULL << va_bits) ||
            len > (1ULL << va_bits) - va)
            return fail(0xe0);
        const unsigned start = 4 - (va_bits - 12 + 8) / 9;
        if ((ttbr & 0xfff) || (ttbr >> pa_bits)) return fail(0xe4 + start);

        while (len) {
            const size_t chunk = std::min<size_t>(len, 4096 - (va & 4095));
            const uint64_t tag = (va & ~4095ULL) | (unsigned(privileged) << 2) |
                                 (unsigned(write) << 1) | execute;
            const uint64_t root = ttbr | (va_bits << 6) | pa_bits;
            auto* entry = cache ? &cache->entries[((tag >> 12) ^ (tag >> 18) ^ tag) & 63] : nullptr;
            if (entry && entry->tag == tag && entry->root == root) {
                if (!bus(entry->pa | (va & 4095), bytes, chunk, write)) return fail(0x80);
                bytes += chunk;
                va += chunk;
                len -= chunk;
                continue;
            }
            uint64_t table = ttbr;
            bool deny = false;
            for (unsigned level = start; level <= 3; ++level) {
                const unsigned shift = 39 - 9 * level;
                const uint64_t slot = table + ((va >> shift) & 511) * 8;
                uint8_t le[8];
                if (!bus(slot, le, sizeof(le), false)) return fail(0x80);
                uint64_t pte = 0;
                for (unsigned i = 0; i < 8; ++i) pte |= uint64_t(le[i]) << (i * 8);
                const unsigned type = pte & 3;
                if (!(type & 1) || (type == 1 && (level == 0 || level == 3)))
                    return fail(0xc0 + level);
                const uint64_t base = pte & 0x0000fffffffff000ULL;
                if (base >> pa_bits) return fail(0xe4 + level);
                if (level < 3 && type == 3) {
                    table = base;
                    // APTable, UXNTable and PXNTable restrict the whole subtree.
                    deny |= (!privileged && (pte & (1ULL << 61))) ||
                            (write && (pte & (1ULL << 62))) ||
                            (execute && (pte & (1ULL << (privileged ? 59 : 60))));
                    continue;
                }
                const uint64_t mask = (1ULL << shift) - 1;
                if (base & mask) return fail(0xc0 + level);
                if (!(pte & (1ULL << 10))) return fail(0xd8 + level);
                if (deny || (!privileged && !(pte & (1ULL << 6))) ||
                    (write && (pte & (1ULL << 7))) ||
                    (execute && (pte & (1ULL << (privileged ? 53 : 54)))))
                    return fail(0xc8 + level);
                // A late page fault leaves earlier DMA beats completed.
                const uint64_t pa = base | (va & mask);
                if (!bus(pa, bytes, chunk, write)) return fail(0x80);
                if (entry) *entry = {tag, root, pa & ~4095ULL};
                bytes += chunk;
                va += chunk;
                len -= chunk;
                break;
            }
        }
        return true;
    }
};

} // namespace tmex
