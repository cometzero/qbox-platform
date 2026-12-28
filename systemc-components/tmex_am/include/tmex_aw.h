// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <array>
#include <cstdint>
#include "tmex_scheduler.h"

namespace tmex {

// Native v15 access window, offsets relative to AW0 (panthor_regs.h).
// The two drivers supply the messages. A high-word write publishes them.
class Aw {
    struct Interrupt {
        uint32_t raw = 0, mask = 0;

        bool active() const { return (raw & mask) != 0; }

        bool access(unsigned offset, bool write, uint32_t& value)
        {
            switch (offset) {
            case 0:
                if (write) return false;
                value = raw;
                break;
            case 4:
                if (!write) return false;
                raw &= ~value;
                break;
            case 8:
                if (write) mask = value;
                else value = mask;
                break;
            case 12:
                if (write) return false;
                value = raw & mask;
                break;
            default: return false;
            }
            return true;
        }
    } window, gpu, power, job;

    struct Message {
        uint32_t low = 0, high = 0;
        bool pending = false;
    } to_rg, to_aw;

    static bool mailbox(Message& incoming, Message& outgoing, unsigned off, bool write,
                        uint32_t& value)
    {
        if (write) {
            if (outgoing.pending) return false;
            if (off == 12) outgoing.low = value;
            else if (off == 16) {
                outgoing.high = value;
                outgoing.pending = true;
            } else return false;
        } else {
            switch (off) {
            case 0: value = incoming.low; break;
            case 4: value = incoming.high; break;
            case 8: value = outgoing.pending; break;
            case 12: value = outgoing.low; break;
            case 16: value = outgoing.high; break;
            default: return false;
            }
        }
        return true;
    }

    static constexpr uint32_t DOMAINS = 0xc103; // L2, tiler, shader, base and stack.
    uint32_t cores = 0, delegated = 0, mcu_control = 0;
    std::array<uint32_t, 16> ready {};
    uint64_t argument = 0, mcu_argument = 0, timestamp_offset = 0;
    bool mmu_irq = false;
    Scheduler scheduler;

    // Panthor advertises the AP system counter (125 MHz) and a 2 GHz GPU clock.
    ClockSample sample(uint64_t ns) const { return {ns * 2, ns / 8 + timestamp_offset}; }

    uint32_t pending() const
    {
        return window.active() | (gpu.active() << 1) | (power.active() << 2) |
               (job.active() << 3) | (mmu_irq << 4);
    }

    uint32_t present(unsigned domain) const
    {
        if (domain == 1) return is_open();
        return (DOMAINS & (1u << domain)) ? cores : 0;
    }

    void set_power(unsigned domain, unsigned cmd, uint32_t mask)
    {
        if (cmd == 0x10) ready[domain] |= mask & present(domain);
        else ready[domain] &= ~mask;
    }

    void power_command(uint32_t value)
    {
        const unsigned cmd = value & 255, domain = (value >> 8) & 255;
        if (value == 0x31 || value == 0x32) {
            ready.fill(0);
            delegated = mcu_control = 0;
            mcu_argument = 0;
            scheduler = {};
            job = gpu = {};
            power.raw = 1u << 3;
            return;
        }
        if (domain >= ready.size() || !present(domain) || value >> 16) {
            power.raw |= 1u << 31;
            return;
        }
        const uint32_t bit = 1u << domain;
        switch (cmd) {
        case 0x10: // POWER_UP
        case 0x11: // POWER_DOWN
            if (delegated & bit) power.raw |= 1u << 30;
            else {
                set_power(domain, cmd, argument);
                power.raw |= 3;
            }
            break;
        case 0x20: // DELEGATE
        case 0x21: // RETRACT
            if (!domain) power.raw |= 1u << 30;
            else {
                if (cmd == 0x20) delegated |= bit;
                else delegated &= ~bit;
                power.raw |= 1u << 2;
            }
            break;
        default: power.raw |= 1u << 31;
        }
    }

    static bool word64(uint64_t& reg, unsigned offset, bool write, uint32_t& value)
    {
        const unsigned shift = (offset & 4) * 8;
        if (write) reg = (reg & ~(0xffffffffULL << shift)) | (uint64_t(value) << shift);
        else value = uint32_t(reg >> shift);
        return true;
    }

public:
    template <typename Memory>
    void ping(Memory& mem) { scheduler.ping(mem, job.raw); }

    // PWR_STATUS.ALLOW is relative to the requester. Only delegated domains
    // accept MCU power changes. AP and MCU command arguments are independent.
    bool mcu_power(unsigned addr, bool write, uint32_t& value)
    {
        if (!is_open()) return false;
        // Inferred from arch15.14: disable DB before GLB_IDLE, ahead of the SLEEP ACK.
        if (addr == 0x25430 && write && value == 0x10) {
            mcu_control |= 1u << 31;
            return true;
        }
        if (addr == 0x25100 && !write) {
            value = mcu_control;
            return true;
        }
        if (addr < 0x25800) return false;
        const unsigned off = addr - 0x25800;
        if (off == 0x20 && !write) {
            value = delegated;
            return true;
        }
        if (off == 0x30 || off == 0x34)
            return word64(mcu_argument, off, write, value);
        if (off == 0x28 && write) {
            const unsigned cmd = value & 255, domain = value >> 8;
            if ((cmd != 0x10 && cmd != 0x11) || domain >= ready.size() ||
                !(delegated & (1u << domain))) return false;
            set_power(domain, cmd, mcu_argument);
            return true;
        }
        return !write && (off == 0x24 || (off >= 0x100 && off < 0x400)) &&
               access(0x3800 + off, false, value);
    }

    template <typename Memory>
    bool execute(Memory& mem, Channel& channel, uint64_t ns, unsigned index = 0)
    {
        return scheduler.execute(mem, channel, sample(ns), index, job.raw);
    }

    uint64_t group_epoch(unsigned group) const { return scheduler.group_epoch(group); }
    void terminate(unsigned group) { scheduler.terminate(group); }

    uint64_t runnable_doorbells() const
    {
        return scheduler.status == 1 && !doorbells_disabled() ? scheduler.runnable << 1 : 0;
    }

    void mcu_group_irq() { job.raw |= 1u; }
    void mcu_job_irq() { job.raw |= 1u << 31; }

    void mcu_ack(uint32_t ack)
    {
        if (!scheduler.mcu_controls_global || scheduler.status == 3) return;
        const unsigned state = (ack >> 12) & 7;
        const unsigned next = state ? 2 : 1;
        if (next != scheduler.status) gpu.raw |= 1u << 19;
        scheduler.status = next;
    }

    bool doorbells_disabled() const { return mcu_control >> 31; }

    bool mirror_doorbell()
    {
        if (!doorbells_disabled()) return false;
        gpu.raw |= 1u << 18; // GPU_IRQ_DOORBELL_MIRROR wakes Panthor.
        return true;
    }

    bool can_ring(unsigned offset) const
    {
        return is_open() && offset >= 0x80000 && offset < 0x480000 &&
               !(offset & 0xffff);
    }

    template <typename Memory>
    bool finish_boot(Memory& mem, bool published, bool firmware_groups = false)
    {
        if (published) {
            job.raw |= scheduler.start(mem, firmware_groups);
            scheduler.mcu_controls_global = true;
        } else scheduler.status = 3;
        gpu.raw |= 1u << 19; // MCU_STATUS_CHANGED
        return scheduler.status == 1;
    }

    template <typename Memory>
    bool service(Memory& mem, unsigned offset, unsigned command, uint64_t now_ns = 0)
    {
        if (!is_open()) return false;
        const auto prior = scheduler.status;
        if (offset == 0x3100) {
            if (!access(offset, true, command)) return false;
            if (!(command & 3)) scheduler = {};
            else if (!prior || prior == 3) job.raw |= scheduler.start(mem);
        } else {
            if (!can_ring(offset)) return false;
            if (mirror_doorbell()) return true;
            if (!scheduler.kick(mem, (offset >> 16) - 8, job.raw, sample(now_ns)))
                scheduler.status = 3;
        }
        if (scheduler.status != prior) gpu.raw |= 1u << 19;
        return true;
    }

    void reset() { *this = {}; }
    bool is_open() const { return cores != 0; }
    bool irq() const { return pending() != 0; }
    void set_mmu_irq(bool asserted) { mmu_irq = asserted; }

    void set_window(bool open, unsigned slices)
    {
        if (open == is_open()) return;
        cores = 0;
        if (open) {
            for (unsigned i = 0; i < 4; ++i)
                if (slices & (1u << i)) cores |= 1u << (8 * i);
            if (cores) window.raw |= (1u << 2) | (1u << 3);
        } else {
            window.raw |= 1u << 4;
            ready.fill(0);
            delegated = mcu_control = 0;
            scheduler = {};
            power = job = gpu = {};
            mmu_irq = false;
            argument = mcu_argument = timestamp_offset = 0;
        }
    }

    bool rg(unsigned off, bool write, uint32_t& value)
    {
        if (!mailbox(to_rg, to_aw, off, write, value)) return false;
        if (to_aw.pending) window.raw |= 1;
        return true;
    }
    bool rg_pending() const { return to_rg.pending; }
    void rg_ack() { to_rg.pending = false; }

    bool access(unsigned offset, bool write, uint32_t& value, uint64_t now_ns = 0)
    {
        if (offset & 3) return false;
        if (offset >= 0x440 && offset < 0x450) {
            if (write && offset == 0x444 && (value & 1)) to_aw.pending = false;
            return window.access(offset - 0x440, write, value);
        }
        if (offset >= 0x460 && offset <= 0x470)
            return mailbox(to_aw, to_rg, offset - 0x460, write, value);
        if (offset == 0x43c && !write) {
            value = pending() | (is_open() ? 0x80000000u : 0u);
            return true;
        }
        if (offset < 0x400 && !write) {
            // Arch 15.14.12 MC4. Unimplemented discovery features read as absent.
            switch (offset) {
            case 0x000: value = 0xf0000000; break;
            case 0x004: value = 0x0f0e0c05; break;
            case 0x050: value = 1; break; // 64 u32 counters per block for Panthor ring allocation.
            case 0x108: value = 0x103030; break; // 16 AS, PA/VA 48 bits
            case 0x120: value = 1; break; // ACE-Lite
            case 0x128: value = 6; break; // 64-byte L2 lines
            case 0x12c: value = 3; break; // 4 L2 slices minus one
            // Cfg4 GPU_INFO. These per-core limits inform Mesa's workgroup sizing.
            case 0x320: value = 0x10c14000; break; // THREAD_FEATURES
            case 0x330: value = Compute::MAX_THREADS; break; // THREAD_MAX_THREADS
            case 0x334: value = 256; break; // THREAD_NUM_ACTIVE_GRANULARITY
            default: value = 0;
            }
            return true;
        }
        if (!is_open()) {
            window.raw |= 2;
            if (!write) value = 0;
            return true;
        }
        if (offset >= 0x1000 && offset < 0x1010)
            return job.access(offset - 0x1000, write, value);
        if (offset >= 0x3020 && offset < 0x3030)
            return gpu.access(offset - 0x3020, write, value);
        if (offset >= 0x3800 && offset < 0x3810)
            return power.access(offset - 0x3800, write, value);
        if (offset >= 0x3900 && offset < 0x3c00 && !write) {
            const unsigned domain = (offset - 0x3900) / 0x40;
            // L2, tiler, shader, neural, base and stack are sparse.
            unsigned id;
            switch (domain) {
            case 0: case 1: id = domain; break;
            case 4: case 5: case 10: case 11: id = domain + 4; break;
            default: return false;
            }
            value = (offset & 63) == 0 ? present(id) : (offset & 63) == 8 ? ready[id] : 0;
            return true;
        }
        switch (offset) {
        case 0x3030: // No caches: flush completes synchronously.
            if (!write) return false;
            if ((value & 255) == 4) gpu.raw |= 1u << 17;
            else if ((value & 255) == 8) gpu.raw |= 1u << 20;
            else if (value != 7) return false;
            return true;
        case 0x3034: case 0x303c: case 0x3040: case 0x3044: case 0x10000:
            if (write) return false;
            value = 0;
            return true;
        case 0x3088: case 0x308c:
            return word64(timestamp_offset, offset, write, value);
        case 0x3090: case 0x3094: case 0x3098: case 0x309c: {
            if (write) return false;
            const auto clock = sample(now_ns);
            uint64_t time = (offset & 8) ? clock.timestamp : clock.cycles;
            return word64(time, offset, false, value);
        }
        case 0x30d0: case 0x30d4: case 0x30d8: case 0x30dc:
            return write; // Cache flush range.
        case 0x3100:
            if (!write) value = mcu_control;
            else {
                if ((value & ~0x80000003u) || (value & 3) == 3) return false;
                mcu_control = value;
                if (!(value & 3)) mcu_argument = 0;
            }
            return true;
        case 0x3104:
            if (write) return false;
            value = scheduler.status;
            return true;
        case 0x3200: case 0x3204: // NEURAL_CONTROL, NX absent
            if (write) return value == 0;
            value = 0;
            return true;
        case 0x3820:
            if (write) return false;
            value = (DOMAINS & ~delegated) | (delegated << 16);
            return true;
        case 0x3824:
            if (write) return false;
            value = 6; // Soft and fast reset allowed.
            return true;
        case 0x3828:
            if (!write) return false;
            power_command(value);
            return true;
        case 0x3830: case 0x3834:
            return word64(argument, offset, write, value);
        default: return false;
        }
    }
};

} // namespace tmex
