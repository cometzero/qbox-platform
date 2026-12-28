// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <array>
#include <cstdint>

namespace tmex {

// One command stream channel. Offsets and command encodings are inferred
// from the arch15.14 AM firmware's channel setup and IRQ 18..21 transactions.
struct Channel {
    static constexpr uint32_t EMPTY = 1, TRAP = 8;
    static constexpr uint32_t STOPPED = 1u << 28, EVENT = 1u << 30, SAVED = 1u << 31;
    uint32_t irq = 0, mask = 0, command = 0;
    uint32_t config = 0, slot = 0, stream = 0;
    std::array<uint32_t, 3> bindings {};
    uint32_t state[5] {};
    uint32_t ring[8] {};
    uint64_t trap = 0;
    std::array<uint64_t, 3> linear {}; // START, END and READ of the active CALL/JUMP.
    uint32_t trap_config[8] {}, fifo = 0;
    static constexpr unsigned reg_count = 128;
    std::array<uint32_t, reg_count> regs {};
    bool ready = false, trap_ack = false, waiting_heap = false;
    std::array<uint32_t, 8> draining {}, deferred {};
    uint32_t shared = 0;

    // The AP may observe a fence and ring again before the M7 publishes
    // EXTRACT. A CSG doorbell can also wake a sibling stream, so deliver
    // it immediately for multi-stream groups and replay on each old tail.
    bool defer(uint32_t bit)
    {
        bool pending = false;
        for (unsigned cs = 0; cs < draining.size(); ++cs) {
            if (!(draining[cs] & bit)) continue;
            deferred[cs] |= bit;
            pending = true;
        }
        return pending && !(shared & bit);
    }

    uint32_t extracted(unsigned group, unsigned cs = 0)
    {
        if (group >= 15 || cs >= draining.size()) return 0;
        const uint32_t bit = 2u << group;
        const uint32_t pending = deferred[cs] & bit;
        deferred[cs] &= ~bit;
        draining[cs] &= ~bit;
        return pending;
    }

    uint64_t pointer(unsigned n) const { return ring[n] | (uint64_t(ring[n + 1]) << 32); }
    uint32_t raw() const { return irq == TRAP || irq == EMPTY ? EVENT : irq; }
    uint32_t cause() const { return mask & raw(); }
    bool asserted() const { return cause() != 0; }

    bool access(unsigned addr, bool write, uint32_t& data)
    {
        if (addr & 3) return false;
        auto rw = [&](uint32_t& v) {
            if (write) v = data;
            else data = v;
            return true;
        };
        auto read = [&](uint32_t v) {
            if (write) return false;
            data = v;
            return true;
        };
        if (addr >= 0x34100 && addr < 0x34120)
            return rw(ring[(addr - 0x34100) / 4]);
        if (addr >= 0x38000 && addr < 0x38000 + sizeof(regs))
            return (!write || irq == TRAP || irq == SAVED || !command || command == 4) &&
                   rw(regs[(addr - 0x38000) / 4]);
        // M7 dumps four 16-byte return slots from the end of each GPR bank.
        // shortcut: the worker owns CALL frames until hardware stack restore is modeled.
        if (addr >= 0x383c0 && addr < 0x38400) return read(0);
        if (addr >= 0x34130 && addr < 0x34148)
            return read(linear[(addr - 0x34130) / 8] >> ((addr & 4) * 8));
        if (addr >= 0x34040 && addr < 0x34060)
            return rw(trap_config[(addr - 0x34040) / 4]);
        switch (addr) {
        case 0x34000:
            if (write && data != stream) waiting_heap = false;
            return rw(stream);
        case 0x34020: // Reset, run, park, save. Continuations belong to the logical CS.
            if (!write) return read(command);
            if (data != 0 && data != 2 && data != 4 && data != 6) return false;
            if (data == 6 || data == 0) {
                waiting_heap = false;
                trap_ack = false;
                bindings.fill(0);
                linear = {};
            }
            if (data == 6) irq = SAVED;
            if (data == 0 && irq != SAVED && (mask & STOPPED)) irq = STOPPED;
            command = data;
            ready = command == 2 && !irq;
            return true;
        case 0x34024: return read(command);
        case 0x34034: return rw(config);
        case 0x34060: return read(irq == TRAP ? trap : 0);
        case 0x34064: return read(irq == TRAP ? trap >> 32 : 0);
        case 0x34078: return rw(slot);
        case 0x34098: return read(irq);
        case 0x3409c:
            if (!write) return false;
            // M7 clears EVENT while acquiring iterators, before acknowledging TRAP.
            if (irq == TRAP && (data & TRAP)) trap_ack = true;
            if (irq == TRAP && !trap_ack) return true;
            if (data & raw()) {
                // A replacement stream can START before the previous save is acknowledged.
                // M7 can also extend the producer pointer during EMPTY handling
                // and leave RUN asserted without issuing another START.
                ready = command == 2 && (irq == TRAP || irq == SAVED ||
                                         (irq == EMPTY && pointer(4) != pointer(6)));
                trap_ack = false;
                irq = 0;
            }
            return true;
        case 0x340a0: return rw(mask);
        case 0x340a4: return read(cause());
        case 0x3414c: return write ? !data : read(0);
        case 0x3407c: return rw(state[0]);
        case 0x34080: return rw(state[1]);
        case 0x340c0: return rw(state[2]);
        case 0x340c4: return rw(state[3]);
        case 0x340cc: return rw(state[4]);
        case 0x34074: return read(0);
        // No instrumentation or asynchronous scoreboards in the compute worker.
        case 0x34038: // No neural iterator.
        case 0x340a8: case 0x340ac: // No halt events.
        case 0x340b0: case 0x340b8: case 0x340bc: // No channel fault latched.
            return read(0);
        case 0x34084: return rw(fifo);
        case 0x34004: case 0x34148:
            return write;
        default: return false;
        }
    }
};

// The M7 programs per-channel control and register banks but shares the
// context selector, AS0 window and scoreboard slots between channels.
struct Channels {
    struct Iterator {
        static constexpr uint32_t IDLE = 1u << 1;
        uint32_t command = 0, config[2] {}, cores[2] {}, context[2] {};
        uint32_t fragment[2] {}, mode = 0, raw = 0, mask = 0;

        uint32_t cause() const { return raw & mask; }

        bool access(unsigned offset, bool write, uint32_t& data)
        {
            auto rw = [&](uint32_t& reg) {
                if (write) reg = data;
                else data = reg;
                return true;
            };
            auto read = [&](uint32_t value) {
                if (write) return false;
                data = value;
                return true;
            };
            switch (offset) {
            case 0:
                if (!write) return read(command);
                if (data != 0 && data != 2 && data != 6) return false;
                command = data;
                raw |= 1; // Firmware polls START with IRQ masked, but waits for STOP IRQ.
                return true;
            case 4: return read(command);
            case 8: case 12: return rw(config[(offset - 8) / 4]);
            case 0x10: case 0x14: return rw(cores[(offset - 0x10) / 4]);
            case 0x28: case 0x2c: return rw(fragment[(offset - 0x28) / 4]);
            case 0x80: case 0x84: return rw(context[(offset - 0x80) / 4]);
            case 0x8c: return rw(mode);
            // No in-flight tiles or partial execution to save at a command boundary.
            case 0x18: case 0x1c: return read(cores[(offset - 0x18) / 4]);
            case 0x20: case 0xa0: case 0xa4: case 0xa8:
            case 0xe0: case 0xe4: case 0xe8: case 0xec:
            case 0xf0: case 0xf4: case 0xf8:
                return read(0); // Synchronous endpoints have no blocked or faulted jobs.
            case 0x90: case 0x98: return command == 6 && read(0);
            case 0x94: return command == 6 && write && !data;
            case 0xd0: return read(raw);
            case 0xd4: return rw(mask);
            case 0xd8:
                if (!write || (data & ~7u)) return false;
                raw &= ~data;
                return true;
            case 0xdc: return read(cause());
            default: return false;
            }
        }
    };
    std::array<Iterator, 3> iterators {};
    std::array<Channel, 4> streams {};
    uint64_t window = 0;
    uint32_t selector = 0, context_cmd = 0, context[4] {};
    uint32_t scoreboard_mask = 0, event_mask = 0, selected = 0;
    std::array<std::array<uint32_t, 9>, 16> scoreboards {};

    uint32_t idle() const
    {
        uint32_t bits = (1u << scoreboards.size()) - 1;
        for (const auto& ch : streams) {
            if (ch.command != 2) continue;
            const unsigned active = ch.slot >> 8 & 255;
            const unsigned group = ch.slot & 255;
            if (active < scoreboards.size()) bits &= ~(1u << active);
            if (group < scoreboards.size()) bits &= ~(1u << group);
        }
        return bits;
    }

    uint32_t retired() const { return scoreboard_mask & idle(); }

    uint32_t heap_waiters() const
    {
        uint32_t mask = 0;
        for (unsigned i = 0; i < streams.size(); ++i) {
            const auto& ch = streams[i];
            if (ch.waiting_heap && ch.command == 2 && !ch.irq) mask |= 1u << i;
        }
        return mask;
    }

    // The worker retires all endpoint work before firmware unbinds a stream.
    // Acknowledge the idle request only after the last shared binding is gone.
    void check_idle(unsigned bank)
    {
        auto& it = iterators[bank];
        if (it.command != 2 || !(it.mask & Iterator::IDLE)) return;
        for (const auto& ch : streams)
            if (ch.bindings[bank]) return;
        it.raw |= Iterator::IDLE;
    }

    bool defer(uint32_t bit)
    {
        bool pending = false;
        for (auto& ch : streams) pending |= ch.defer(bit);
        return pending;
    }

    uint32_t extracted(unsigned group, unsigned cs = 0)
    {
        uint32_t bits = 0;
        for (auto& ch : streams) bits |= ch.extracted(group, cs);
        return bits;
    }

    void terminate(unsigned group)
    {
        if (group >= 15) return;
        for (auto& ch : streams) {
            if ((ch.stream >> 8) == group) ch.ready = ch.waiting_heap = false;
            ch.shared &= ~(2u << group);
            for (unsigned cs = 0; cs < ch.draining.size(); ++cs)
                ch.extracted(group, cs);
        }
    }

    bool access(unsigned addr, bool write, uint32_t& data)
    {
        if (addr & 3) return false;
        if (addr >= 0x31000 && addr < 0x34000) {
            const unsigned bank = (addr - 0x31000) / 0x1000;
            auto& it = iterators[bank];
            const uint32_t old_mask = it.mask;
            if (!it.access(addr & 0xfff, write, data)) return false;
            if ((it.mask & ~old_mask) & Iterator::IDLE) check_idle(bank);
            if (write && !(addr & 0xfff) && data != 2)
                for (auto& ch : streams) ch.bindings[bank] = 0;
            return true;
        }
        // IRQ 19 reads trap arguments at 0x38570 for SR92 of CSHWIF 1.
        if (addr >= 0x38000 && addr < 0x38000 + 0x400 * streams.size())
            return streams[(addr - 0x38000) / 0x400].access(0x38000 + (addr & 0x3ff), write, data);
        auto rw = [&](uint32_t& v) {
            if (write) v = data;
            else data = v;
            return true;
        };
        auto read = [&](uint32_t v) {
            if (write) return false;
            data = v;
            return true;
        };
        if (addr >= 0x34000 && addr < 0x34000 + 0x200 * streams.size()) {
            auto& ch = streams[(addr - 0x34000) / 0x200];
            const unsigned off = addr & 0x1ff;
            if (off >= 0x28 && off <= 0x30) {
                const unsigned bank = (off - 0x28) / 4;
                if (write && data) {
                    if (data != 0x80000000 || iterators[bank].command != 2) return false;
                    // REQ_RESOURCE.Compute can grant sibling CSs in the same
                    // CSG a shared iterator. The worker runs one slice at a time.
                    for (const auto& other : streams) {
                        if (&other == &ch || !other.bindings[bank]) continue;
                        if (bank != 0 || (ch.stream >> 8) != (other.stream >> 8) ||
                            ch.stream == other.stream || !(ch.config & 15) ||
                            ((ch.config ^ other.config) & 15)) return false;
                    }
                }
                const bool released = write && !data && ch.bindings[bank];
                rw(ch.bindings[bank]);
                if (released) check_idle(bank);
                return true;
            }
            if (off == 0x20 && write && (data == 0 || data == 6)) {
                const auto released = ch.bindings;
                if (!ch.access(0x34020, true, data)) return false;
                for (unsigned bank = 0; bank < released.size(); ++bank)
                    if (released[bank]) check_idle(bank);
                return true;
            }
            return ch.access(0x34000 + off, write, data);
        }
        if (addr >= 0x36040 && addr < 0x36060)
            return rw(scoreboards[selected][(addr - 0x36040) / 4]);
        switch (addr) {
        case 0x22104: return rw(selector);
        case 0x22108: case 0x2210c: {
            const unsigned shift = (addr & 4) * 8;
            if (!write) return read(window >> shift);
            window = (window & ~(0xffffffffULL << shift)) | (uint64_t(data) << shift);
            return true;
        }
        case 0x35f00: return read(0); // No hardware FIFOs.
        case 0x35f50:
            if (!write || (data != 0 && data != 2 && data != 6)) return false;
            context_cmd = data;
            return true;
        case 0x35f54: return read(context_cmd);
        case 0x36008: return rw(scoreboards[selected][8]);
        case 0x3600c: {
            // The M7 inverts this mask to find counters to save on eviction.
            uint32_t empty = 0;
            for (unsigned i = 0; i < 8; ++i)
                if (!scoreboards[selected][i]) empty |= 1u << i;
            return read(empty);
        }
        case 0x36080:
            if (!write || data >= scoreboards.size()) return false;
            selected = data;
            return true;
        case 0x360c0: return rw(scoreboard_mask);
        case 0x36120: return rw(event_mask);
        case 0x35f5c: return read(0);
        // Firmware snapshots two words per IRQ bank. Only 16 slots are present.
        case 0x360a4: case 0x360c4: case 0x36100: case 0x36104: case 0x36124:
        case 0x36160: case 0x36164: case 0x36180: case 0x36184:
            return read(0);
        case 0x360a0: return read(idle());
        case 0x360e0: return read(retired());
        case 0x35f40: return rw(context[0]);
        case 0x35f58: return rw(context[1]);
        case 0x35f74: return rw(context[2]);
        case 0x35f78: return rw(context[3]);
        default: return false;
        }
    }
};

} // namespace tmex
