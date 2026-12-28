// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "tmex_v15.h"
#include <cstddef>
#include <cstdint>

namespace tmex {

// A work-item yields only between instructions. Keep both DMA beats in this
// step so another emulated work-item cannot observe an intermediate value.
template <typename Source, typename Pair, typename Memory>
inline bool execute_atomic(v15::Op op, uint64_t word, uint32_t* r, unsigned dst,
                           unsigned registers, Source&, Pair& pair, Memory& transfer, size_t size)
{
    using v15::Op;
    bool one, returns;
    switch (op) {
    case Op::ATOM1_RETURN_i32: case Op::ATOM1_RETURN_i64: one = true; returns = false; break;
    case Op::ATOM_i32: case Op::ATOM_i64: one = false; returns = false; break;
    case Op::ATOM_RETURN_i32: case Op::ATOM_RETURN_i64: one = false; returns = true; break;
    default: return false;
    }

    const unsigned lanes = 1 + ((word >> 29) & 1);
    const unsigned bytes = lanes * 4;
    const unsigned fn = (word >> 24) & 31;
    const unsigned staging = (word >> 32) & 255;
    const unsigned out = (word >> 16) & 255;
    // Mesa va_pack.c flips selector bits 51:50 from 01 to 10 for CAS,
    // while Valhall asm.py uses 11. Both encode a read/write staging pair.
    const bool compare = !returns && fn == 15 && (staging >> 6) == 3;
    if (compare) {
        one = false;
        returns = true;
    }
    const unsigned inputs = compare ? 2 * lanes : lanes;
    if (!registers || registers > 128 || dst >= registers) return false;
    if (one) {
        if (fn > 4 || out || (staging && staging != lanes)) return false;
        if (staging && (dst + lanes > registers || (lanes == 2 && (dst & 1)))) return false;
    } else {
        const unsigned expected = returns ? 0xc0u | ((lanes - 1) << 3) | inputs : 0x80u | inputs;
        if (staging != expected || (fn != 2 && (fn < 8 || fn > (returns ? 15u : 14u))) ||
            dst + inputs > registers || (inputs > 1 && (dst & 1)) ||
            (!returns && out) || out + lanes > registers || (lanes == 2 && (out & 1)))
            return false;
    }

    uint64_t base;
    const unsigned offset = (word >> 8) & 255;
    if (!pair(0, base) || base > size || offset > size - base) return false;
    const uint64_t addr = base + offset;
    if ((addr & (bytes - 1)) || bytes > size - addr) return false;

    auto operand = [&](unsigned index) {
        return r[index] | (lanes == 2 ? uint64_t(r[index + 1]) << 32 : 0);
    };
    const uint64_t sign = 1ULL << (bytes * 8 - 1);
    const uint64_t arg = one ? 1 : operand(dst);
    uint64_t old = 0, result;
    if (!transfer(addr, &old, bytes, false, false)) return false;
    // Implicit-one variants are inc, dec, unsigned/signed max and bitwise or.
    constexpr unsigned implicit[] = { 2, 1, 11, 9, 13 };
    switch (one ? implicit[fn] : fn) {
    case 1: result = old - 1; break;
    case 2: result = old + arg; break;
    case 8: result = (old ^ sign) < (arg ^ sign) ? old : arg; break;
    case 9: result = (old ^ sign) > (arg ^ sign) ? old : arg; break;
    case 10: result = old < arg ? old : arg; break;
    case 11: result = old > arg ? old : arg; break;
    case 12: result = old & arg; break;
    case 13: result = old | arg; break;
    case 14: result = old ^ arg; break;
    case 15: result = arg; break;
    default: return false;
    }

    // bi_emit_acmpxchg_to() packs the replacement before the expected value.
    if ((!compare || old == operand(dst + lanes)) &&
        !transfer(addr, &result, bytes, true, false)) return false;
    if (returns || (one && staging)) {
        const unsigned target = one ? dst : out;
        r[target] = uint32_t(old);
        if (lanes == 2) r[target + 1] = old >> 32;
    }
    return true;
}

} // namespace tmex
