// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include "tmex_csf.h"
#include "tmex_aw.h"
#include "tmex_as.h"
#include <cci_configuration>
#include <qemu-instance.h>
#include <tlm-extensions/qemu-instance-hint.h>
#include <tlm_utils/simple_initiator_socket.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <ports/initiator-signal-socket.h>
#include <ports/target-signal-socket.h>
#include <systemc>
#include <tlm_sockets_buswidth.h>
#include <tlm_utils/simple_target_socket.h>

namespace tmex {
// Catch up one Linux AP quantum only when that much time has already elapsed.
constexpr uint64_t slice_delay_ns(uint64_t ap, uint64_t sim)
{
    constexpr uint64_t quantum = 10000000;
    return ap > sim && ap - sim >= quantum ? quantum : 1000;
}
}

// Cfg4 TMEx MC4 resource management. Register layout follows Arm's Panthor
// include/am/panthor_am_discover.h, system/ and arbitration/ in Zena CSS v2.3.
// Only native queue submissions run outside the MMIO transaction.
class tmex_am : public sc_core::sc_module
{
    enum Port { SYSTEM, PC, RG, AW };
    tmex::Compute compute;
    tmex::Aw native;
    tmex::Channels channels;
    tmex::AddressSpaces spaces;
    cci::cci_param<bool> panthor {"panthor", false};
    static constexpr unsigned COUNT = 4;
    static constexpr uint32_t RESET_DONE = 1u << 1;
    static constexpr uint32_t INVALID_COMMAND = 1u << 2;
    static constexpr uint32_t PC_RESET_DONE = 1u << 3;
    static constexpr uint32_t PC_INVALID = 1u << 6;
    static constexpr uint32_t RG_INVALID_AW = 1u << 16;
    using Line = InitiatorSignalSocket<bool>;

    struct Interrupt {
        uint32_t raw = 0, mask = 0;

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

        void drive(Line& line) const
        {
            const bool level = (raw & mask) != 0;
            if (line.size() && line->read() != level) line->write(level);
        }
    };

    struct Partition {
        Interrupt irq;
        uint32_t slices = 0;
        int window = -1;

        uint32_t state() const
        {
            // INACTIVE=15, RESET=0, WINDOW_OPEN=7.
            if (!slices) return 15u << 8;
            return (slices << 16) | (window < 0 ? 0u : (7u << 8) | (unsigned(window) << 12));
        }
    };

    struct Group {
        Interrupt irq;
        uint32_t amba = 31; // Non-coherent mode at reset.
        uint32_t l2 = 0;
        std::array<uint32_t, 3> hash {};
        std::array<uint32_t, 20> config {};
        std::array<uint32_t, 32> outgoing {};
        uint32_t pending = 0;
    };

    struct Assignment {
        uint32_t bus = 0, partitions = 0, slices = 0;
        std::array<uint32_t, 4> windows {};
        std::array<uint32_t, COUNT * 2> disabled {};

        // Every assignment nibble names the owning RG. Zero assigns to RG0.
        static unsigned owner(uint32_t map, unsigned i) { return (map >> (4 * i)) & 15; }

        static unsigned mask(uint32_t map, unsigned count, unsigned rg)
        {
            unsigned bits = 0;
            for (unsigned i = 0; i < count; ++i)
                if (owner(map, i) == rg) bits |= 1u << i;
            return bits;
        }

        unsigned aw_mask(unsigned rg) const
        {
            return mask(windows[0], 8, rg) | (mask(windows[1], 8, rg) << 8);
        }
    };

    struct State {
        Interrupt irq;
        Assignment assign;
        std::array<uint32_t, 4> config {};
        std::array<Partition, COUNT> pc {};
        std::array<Group, COUNT> rg {};
    } s;

    void update_irqs()
    {
        s.irq.drive(system_irq);
        native.set_mmu_irq(spaces.irq());
        const bool level = panthor.get_value() ? native.irq() : (compute.mask & compute.status) != 0;
        if (aw_irq.size() && aw_irq->read() != level) aw_irq->write(level);
        for (unsigned i = 0; i < COUNT; ++i) {
            s.pc[i].irq.drive(pc_irq[i]);
            s.rg[i].irq.drive(rg_irq[i]);
        }
    }

    uint32_t discover(unsigned reg) const
    {
        // panthor_props.c identifies TMEx as product (15,5), arch 15.14.0.
        // Version fields and REVIDR are model defaults. One core per slice,
        // stride 8 reflects the Cfg4 shader_present mask 0x01010101.
        switch (reg) {
        case 0x04: return 0x0f0e0005;
        case 0x08: return 0x04041004; // 4 RG, 4 slices, 16 AW, 4 partitions
        case 0x0c: return 1; // multi-partition
        case 0x10: return 8;
        case 0x18: {
            uint32_t cores = 0;
            for (unsigned i = 0; i < COUNT; ++i)
                if (!(s.assign.disabled[2 * i] & 1)) cores |= 1u << (8 * i);
            return cores;
        }
        default: return 0;
        }
    }

    static bool rw(uint32_t& reg, bool write, uint32_t& value)
    {
        if (write) reg = value;
        else value = reg;
        return true;
    }

    bool assignment(unsigned reg, bool write, uint32_t& value)
    {
        auto& a = s.assign;
        uint32_t* field;
        uint32_t valid;
        if (reg == 0x40) {
            field = &a.bus;
            valid = 0x1111;
        } else if (reg == 0x44 || reg == 0x48) {
            field = reg == 0x44 ? &a.partitions : &a.slices;
            valid = 0x3333;
        } else if (reg >= 0x80 && reg < 0x90) {
            field = &a.windows[(reg - 0x80) / 4];
            valid = reg < 0x88 ? 0x33333333 : 0;
        } else if (reg >= 0x100 && reg < 0x120) {
            field = &a.disabled[(reg - 0x100) / 4];
            valid = (reg & 4) ? 0 : 1;
        } else return false;

        if (write && value != *field) {
            // Never move a live partition's resources underneath the arbiter.
            bool busy = false;
            for (const auto& pc : s.pc) busy |= pc.slices != 0;
            if (busy || (value & ~valid)) {
                s.irq.raw |= INVALID_COMMAND;
                return true;
            }
        }
        return rw(*field, write, value);
    }

    bool system_reg(unsigned reg, bool write, uint32_t& value)
    {
        // System IRQ registers occupy 64 bits, implemented sources are low.
        if (reg == 0x40 || reg == 0x48 || reg == 0x58 || reg == 0x70) {
            const unsigned off = reg == 0x40 ? 0 : reg == 0x48 ? 4 : reg == 0x58 ? 8 : 12;
            return s.irq.access(off, write, value);
        }
        if (reg == 0x44 || reg == 0x4c || reg == 0x5c || reg == 0x74 || reg == 0xc0) {
            if (!write) value = 0;
            return !write || reg == 0x4c || reg == 0x5c;
        }
        if (reg == 0xc4 && write) {
            if (value == 0x10 || value == 0x11) {
                const auto mask = s.irq.mask;
                invalidate_dma(0, UINT64_MAX);
                s = State {};
                compute.reset();
                cancel_jobs();
                native.reset();
                spaces = {};
                s.irq.mask = mask;
                s.irq.raw = RESET_DONE;
            } else if (value) s.irq.raw |= INVALID_COMMAND;
            return true;
        }
        if (reg >= 0x400 && reg < 0x410)
            return rw(s.config[(reg - 0x400) / 4], write, value);
        if (reg < 0x1000 || reg >= 0x5000) return false;
        auto& g = s.rg[reg / 0x1000 - 1];
        reg %= 0x1000;
        if (reg == 0x200 && !write) {
            value = 1; // ACE-Lite selection supported in the AM configuration.
            return true;
        }
        if (reg == 0x300) return rw(g.amba, write, value);
        if (reg == 0x304) return rw(g.l2, write, value);
        if (reg >= 0x310 && reg < 0x31c) return rw(g.hash[(reg - 0x310) / 4], write, value);
        if (reg >= 0x410 && reg < 0x460) return rw(g.config[(reg - 0x410) / 4], write, value);
        return false;
    }

    bool command(unsigned i, uint32_t word)
    {
        auto& pc = s.pc[i];
        const unsigned rg = Assignment::owner(s.assign.partitions, i);
        switch (word & 0xff) {
        case 0: return !word;
        case 0x30: { // CREATE_PARTITION
            const unsigned slices = word >> 16;
            if ((word & 0xff00) || !slices || pc.slices ||
                (slices & ~Assignment::mask(s.assign.slices, COUNT, rg))) return false;
            for (const auto& other : s.pc)
                if (other.slices & slices) return false;
            pc.slices = slices;
            pc.irq.raw |= PC_RESET_DONE;
            return true;
        }
        case 0x31: // DEALLOCATE_PARTITION
            if (word != 0x31 || !pc.slices || pc.window >= 0) return false;
            if (i == 0) compute.reset();
            pc.slices = 0;
            return true;
        case 0x21: { // OPEN_WINDOW
            const unsigned aw = word >> 8;
            if (aw >= 16 || !pc.slices || pc.window >= 0 ||
                !(s.assign.aw_mask(rg) & (1u << aw))) return false;
            for (const auto& other : s.pc)
                if (other.window == int(aw)) return false;
            pc.window = int(aw);
            if (!i && !aw && panthor.get_value()) native.set_window(true, pc.slices);
            return true;
        }
        case 0x10: // YIELD_IDLE
        case 0x11: // YIELD_NOW
        case 0x20: // CLOSE_WINDOW
            if (word > 0xff || pc.window < 0) return false;
            if (!i && !pc.window && panthor.get_value()) {
                cancel_jobs();
                native.set_window(false, 0);
                spaces = {};
            }
            pc.window = -1;
            pc.irq.raw |= PC_RESET_DONE;
            return true;
        default: return false;
        }
    }

    bool group_reg(unsigned i, unsigned reg, bool write, uint32_t& value)
    {
        auto& g = s.rg[i];
        if (panthor.get_value() && i == 0) {
            if (reg == 0x84 && write && (value & 1)) native.rg_ack();
            if (reg >= 0x100 && reg <= 0x110 && (s.assign.aw_mask(0) & 1))
                return native.rg(reg - 0x100, write, value);
        }
        if (!write && reg == 0x40) value = Assignment::mask(s.assign.slices, COUNT, i);
        else if (!write && reg == 0x44) value = Assignment::mask(s.assign.partitions, COUNT, i);
        else if (!write && reg == 0x48) value = s.assign.aw_mask(i);
        else if (reg >= 0x80 && reg < 0x90)
            return g.irq.access(reg - 0x80, write, value);
        else if (reg >= 0x100 && reg < 0x300) {
            const unsigned aw = (reg - 0x100) / 0x20;
            const unsigned off = reg % 0x20;
            if (!write && (off == 0 || off == 4)) value = 0;
            else if (!write && off == 8) value = (g.pending >> aw) & 1;
            else if (off == 0xc || off == 0x10) {
                if (write && !(s.assign.aw_mask(i) & (1u << aw))) {
                    g.irq.raw |= RG_INVALID_AW;
                    return true;
                }
                // Retain outgoing messages. There is no AW consumer or reply.
                if (write && off == 0x10) g.pending |= 1u << aw;
                return rw(g.outgoing[2 * aw + (off == 0x10)], write, value);
            } else return false;
        } else return false;
        return true;
    }

    // DRAM may grant DMI. MMU permissions and physical range checks still
    // precede every transfer, including hits on these host mappings.
    std::array<tlm::tlm_dmi, 8> windows;
    void invalidate_dma(sc_dt::uint64 first, sc_dt::uint64 last)
    {
        for (auto& w : windows)
            if (w.get_start_address() <= last && first <= w.get_end_address()) w.init();
    }

    // Panthor publishes ring insert pointers before ringing. Repeated
    // notifications on the same doorbell can share a pending bit.
    sc_core::sc_event submitted;
    uint64_t pending = 0, generation = 0;
    uint32_t sleeping_queues = 0, heap_wake = 0;
    struct Cancelled {};

    enum class Csf { Off, Boot, Ready, Running, Failed };
    Csf csf = Csf::Off;
    sc_core::sc_event csf_event;
    uint32_t published = 0;

    void cancel_jobs()
    {
        if (csf != Csf::Off) {
            csf = Csf::Off;
            csf_event.notify(sc_core::SC_ZERO_TIME);
        }
        channels = {};
        update_channel_irqs();
        ++generation;
        pending = 0;
        heap_wake = 0;
        sleeping_queues = 0;
    }

    // The AP can read the GPU clock several times within a SystemC quantum.
    // Keep MMIO and command timestamps on the same virtual time base.
    QemuInstance* ap_clock = nullptr;

    uint64_t gpu_time_ns() const
    {
        return ap_clock ? ap_clock->get().get_virtual_clock()
                        : uint64_t(sc_core::sc_time_stamp().to_seconds() * 1e9);
    }

    void process_jobs()
    {
        for (;;) {
            while (!pending && !heap_wake) sc_core::wait(submitted);
            const uint64_t epoch = generation;
            const uint64_t batch = pending;
            const uint32_t retry = heap_wake;
            pending = 0;
            heap_wake = 0;
            try {
                for (unsigned i = 0; i < 64; ++i) {
                    // Recheck the channel after a possible park or termination.
                    if (!(batch & (1ULL << i)) && !(retry & (1ULL << i) & channels.heap_waiters())) continue;
                    uint32_t value = 0;
                    sc_core::sc_time delay;
                    aw_reg(i + 8, 0, true, value, delay, gpu_time_ns(), true);
                    update_irqs();
                    if (epoch != generation) break;
                }
                // Give the AP and M7 an opportunity to submit or park another stream.
                if (pending && epoch == generation) {
                    const auto sim = uint64_t(sc_core::sc_time_stamp().to_seconds() * 1e9);
                    sc_core::wait(sc_core::sc_time(tmex::slice_delay_ns(gpu_time_ns(), sim), sc_core::SC_NS));
                }
            } catch (const Cancelled&) {
                // The reset already cleared the queue and its IRQ state.
            }
        }
    }

    auto dma_bus(sc_core::sc_time& delay)
    {
        return [this, &delay](uint64_t pa, uint8_t* data, size_t len, bool store) {
            auto within = [&](uint64_t base, uint64_t size) {
                return pa >= base && len <= size && pa - base <= size - len;
            };
            // Never recurse through MMIO. UIO can only reach its no-map reservation.
            if (panthor.get_value()) {
                if (!within(0x80000000, 0x7f000000) && !within(0x880000000ULL, 0x580000000ULL))
                    return false;
            } else if (!within(0x890000000ULL, 0x20000)) return false;
            if (!dma.size() || !len) return false;
            auto& w = windows[((pa >> 12) ^ (pa >> 18)) & 7];
            if (w.get_dmi_ptr() && pa >= w.get_start_address() && pa <= w.get_end_address() &&
                len - 1 <= w.get_end_address() - pa &&
                (store ? w.is_write_allowed() : w.is_read_allowed())) {
                auto* ptr = w.get_dmi_ptr() + (pa - w.get_start_address());
                if (store) std::memcpy(ptr, data, len);
                else std::memcpy(data, ptr, len);
                delay += store ? w.get_write_latency() : w.get_read_latency();
                return true;
            }
            tlm::tlm_generic_payload tx;
            tx.set_command(store ? tlm::TLM_WRITE_COMMAND : tlm::TLM_READ_COMMAND);
            tx.set_address(pa);
            tx.set_data_ptr(data);
            tx.set_data_length(len);
            tx.set_streaming_width(len);
            dma->b_transport(tx, delay);
            if (!tx.is_response_ok()) return false;
            if (tx.is_dmi_allowed()) {
                tlm::tlm_dmi grant;
                tx.set_address(pa);
                if (dma->get_direct_mem_ptr(tx, grant)) w = grant;
            }
            return true;
        };
    }

    void power_transport(tlm::tlm_generic_payload& tx, sc_core::sc_time&)
    {
        tx.set_dmi_allowed(false);
        if ((!tx.is_read() && !tx.is_write()) || !tx.get_data_ptr() || tx.get_byte_enable_ptr() ||
            tx.get_data_length() != 4 || (tx.get_streaming_width() && tx.get_streaming_width() < 4) ||
            tx.get_address() >= 0x25c00 || (tx.get_address() & 3))
            return tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
        uint32_t data = 0;
        if (tx.is_write()) std::memcpy(&data, tx.get_data_ptr(), 4);
        if (!native.mcu_power(tx.get_address(), tx.is_write(), data))
            return tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
        if (tx.is_read()) std::memcpy(tx.get_data_ptr(), &data, 4);
        tx.set_response_status(tlm::TLM_OK_RESPONSE);
    }

    void update_channel_irqs()
    {
        for (unsigned i = 0; i < channels.streams.size(); ++i)
            if (csf_stream_irq[i].size()) csf_stream_irq[i]->write(channels.streams[i].asserted());
        if (csf_retire_irq.size()) csf_retire_irq->write(channels.retired() != 0);
        for (unsigned i = 0; i < channels.iterators.size(); ++i)
            if (csf_iter_irq[i].size()) csf_iter_irq[i]->write(channels.iterators[i].cause() != 0);
    }

    void engine_transport(tlm::tlm_generic_payload& tx, sc_core::sc_time&)
    {
        tx.set_dmi_allowed(false);
        const auto addr = tx.get_address();
        if ((!tx.is_read() && !tx.is_write()) || !tx.get_data_ptr() || tx.get_byte_enable_ptr() ||
            tx.get_data_length() != 4 || (tx.get_streaming_width() && tx.get_streaming_width() < 4) ||
            addr >= 0x40000 || (addr & 3) || (csf != Csf::Boot && csf != Csf::Running))
            return tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
        uint32_t data = 0;
        if (tx.is_write()) std::memcpy(&data, tx.get_data_ptr(), 4);
        const bool ok = channels.access(addr, tx.is_write(), data);
        if (!ok) {
            std::fprintf(stderr, "TMEx CSF: unmodeled channel %s %#x=%#x\n",
                         tx.is_write() ? "write" : "read", unsigned(addr) + 0x40000000, data);
            return tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
        }
        if (tx.is_read()) std::memcpy(tx.get_data_ptr(), &data, 4);
        update_channel_irqs();
        if (csf == Csf::Running) {
            for (unsigned i = 0; i < channels.streams.size(); ++i) {
                auto& ch = channels.streams[i];
                if (!ch.ready) continue;
                ch.ready = false;
                pending |= 1ULL << i;
                submitted.notify(sc_core::SC_ZERO_TIME);
            }
        }
        tx.set_response_status(tlm::TLM_OK_RESPONSE);
    }

    void shared_transport(tlm::tlm_generic_payload& tx, sc_core::sc_time& delay)
    {
        csf_transport(0x04000000, tx, delay);
    }

    void csf_transport(int base, tlm::tlm_generic_payload& tx, sc_core::sc_time& delay)
    {
        tx.set_dmi_allowed(false);
        const auto off = tx.get_address();
        const auto len = tx.get_data_length();
        if (!tx.is_read() && !tx.is_write())
            return tx.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
        if (tx.get_byte_enable_ptr())
            return tx.set_response_status(tlm::TLM_BYTE_ENABLE_ERROR_RESPONSE);
        if (!tx.get_data_ptr() || !len || (tx.get_streaming_width() && tx.get_streaming_width() < len))
            return tx.set_response_status(tlm::TLM_BURST_ERROR_RESPONSE);
        if (base != 0x04000000 && base != 0x00404000) {
            const bool window = base == 0x08000000;
            if (window && (channels.selector || channels.window < (1ULL << 32) ||
                           channels.window >= (48ULL << 40) || channels.window & 0x3ffffff))
                return tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            const uint64_t va = (window ? channels.window : uint64_t(base)) + off;
            const unsigned size = window ? 0x04000000 : base == 0x18000000 ? 0x14040000 :
                                  base == 0x50000000 ? 0x10000000 : 0x08000000;
            if (csf != Csf::Running || off >= size || len > size - off)
                return tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            auto bus = dma_bus(delay);
            const bool ok = spaces.transfer(bus, 0, va, tx.get_data_ptr(), len, tx.is_write());
            const bool extract = va >= 0x24000000 && va < 0x28000000 &&
                                 (va & 0x3fff) < 8 * 64 && !(va & 63);
            if (!ok) {
                std::fprintf(stderr, "TMEx CSF: AS0 DMA fault at %#llx\n", (unsigned long long)va);
                update_irqs();
            } else if (tx.is_write() && (window || extract ||
                       (va >= 0x1c000000 && va < 0x20000000 && ((va & 0x3fff) == 0 || (va & 0x3fff) == 36)))) {
                // CSG ACK, LOAD_AS_CONFIG, user EXTRACT and the mapped sync objects.
                uint32_t v = 0;
                std::memcpy(&v, tx.get_data_ptr(), std::min(4u, len));
                std::fprintf(stderr, "TMEx CSF: M7 AS0 write %#llx=%#x bytes=%u\n",
                             (unsigned long long)va, v, len);
                if (va >= 0x1c000000 && va < 0x20000000 && !(va & 0x3fff) && len >= 4 && !(v & 7)) {
                    // CSG_ACK.STATE == TERMINATE. Slots may now be reused.
                    const unsigned group = (va - 0x1c000000) >> 14;
                    native.terminate(group);
                    channels.terminate(group);
                }
                if (extract && len == 8) {
                    const uint32_t bits = channels.extracted((va - 0x24000000) >> 14, (va >> 6) & 7);
                    if (bits) {
                        std::fprintf(stderr, "TMEx CSF: release doorbell %#x after EXTRACT\n", bits);
                        ring_queue(bits);
                    }
                }
            }
            return tx.set_response_status(ok ? tlm::TLM_OK_RESPONSE : tlm::TLM_ADDRESS_ERROR_RESPONSE);
        }
        const bool config = base == 0x00404000;
        const unsigned size = config ? 0x4000 : csf_groups.size() ? 0x04000000 : 0x10000;
        if ((csf != Csf::Boot && csf != Csf::Ready && csf != Csf::Running) ||
            (config && tx.is_write()) || off >= size || len > size - off)
            return tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
        // Keep the CSG block doorbells private to the queue worker.
        bool group_bank = false;
        if (csf == Csf::Running && !csf_groups.size()) {
            for (unsigned bank : {0x4100u, 0x8100u}) {
                if (off >= bank + 8 || off + len <= bank) continue;
                if (tx.is_write() || off < bank || off + len > bank + 8)
                    return tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
                group_bank = true;
            }
        }
        auto bus = dma_bus(delay);
        if (!spaces.transfer(bus, 0, base + off, tx.get_data_ptr(), len, tx.is_write())) {
            update_irqs();
            return tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
        }
        if (group_bank) std::memset(tx.get_data_ptr(), 0, len);
        if (csf == Csf::Running && tx.is_write() && off == 0x8000 && len == 4) {
            uint32_t ack;
            std::memcpy(&ack, tx.get_data_ptr(), 4);
            std::fprintf(stderr, "TMEx CSF: M7 GLB_ACK=%#x\n", ack);
            native.mcu_ack(ack);
            update_irqs();
        }
        if (csf == Csf::Boot && tx.is_write()) {
            // Require fresh writes from this reset, even when the AP reuses pages.
            if (off == 0 && len >= 4) published |= 1;
            if (off <= 4 && off + len >= 8) published |= 2;
            if (off == 0xc000 && len >= 4) published |= 4;
        }
        tx.set_response_status(tlm::TLM_OK_RESPONSE);
    }

    void process_csf()
    {
        if (!csf_shared.size()) return;
        if (!panthor.get_value() || !csf_reset.size() || !csf_io_reset.size() || !csf_doorbell.size())
            SC_REPORT_FATAL("TMEx CSF", "missing Panthor, reset or doorbell connection");
        for (;;) {
            csf_reset->write(true);
            csf_io_reset->write(true);
            while (csf != Csf::Boot) sc_core::wait(csf_event);
            const auto epoch = generation;
            published = 0;
            csf_io_reset->write(false);
            csf_reset->write(false);
            while (epoch == generation && csf == Csf::Boot) sc_core::wait(csf_event);
            if (epoch != generation || csf != Csf::Ready) continue;
            sc_core::sc_time delay;
            auto bus = dma_bus(delay);
            auto mem = [&](unsigned as, uint64_t va, void* data, size_t len, bool store, bool exec) {
                return spaces.transfer(bus, as, va, static_cast<uint8_t*>(data), len, store, exec);
            };
            uint32_t version[2] {}, connected = 0;
            const bool ok = mem(0, 0x04000000, version, 8, false, false) &&
                            mem(0, 0x0400c000, &connected, 4, false, false) &&
                            published == 7 && version[1] == 2 && (version[0] >> 31) && connected == 1;
            std::fprintf(stderr, "TMEx CSF: AS0 AM %#x:%#x connected=%u writes=%#x %s\n",
                         version[1], version[0], connected, published, ok ? "handoff" : "rejected");
            // Keep the advertised AM limits identical across execution modes.
            csf = native.finish_boot(mem, ok, csf_groups.size() != 0) ? Csf::Running : Csf::Failed;
            update_irqs();
            while (epoch == generation) sc_core::wait(csf_event);
        }
    }

    void ring_mcu()
    {
        // panthor_am_fw_ring_csg_doorbells() acknowledges CS_TILER_OOM
        // through DB0. A mirrored doorbell is replayed here on MCU wake.
        // Latch DB0 even when the worker is still publishing the event.
        if (csf_groups.size()) {
            heap_wake |= channels.heap_waiters();
            if (heap_wake) submitted.notify(sc_core::SC_ZERO_TIME);
        }
        csf_doorbell->write(true);
        csf_doorbell->write(false);
    }

    void ring_queue(uint32_t bits)
    {
        csf_queue_db->write(bits);
        csf_queue_db->write(0);
    }

    bool aw_reg(unsigned bank, unsigned reg, bool write, uint32_t& value, sc_core::sc_time& delay,
                uint64_t ns, bool worker = false)
    {
        auto bus = dma_bus(delay);
        if (panthor.get_value()) {
            const unsigned offset = (bank << 16) | reg;
            if (native.is_open()) {
                if (offset >= 0x2000 && offset < 0x3000) {
                    const bool ok = spaces.access(offset, write, value);
                    if (ok && csf_groups.size() && write && offset >= 0x2898 &&
                        (offset & 127) == 24 && value == 1)
                        std::fprintf(stderr, "TMEx CSF: AP UPDATE AS%u\n", (offset - 0x2800) / 128);
                    return ok;
                }
                if (offset == 0x3828 && write && (value == 0x31 || value == 0x32)) {
                    cancel_jobs();
                    spaces = {};
                }
                if (write && offset == 0x3100 && !(value & ~0x80000000u)) cancel_jobs();
                if (write && offset == 0x3100 && csf_shared.size() && (value & 3)) {
                    const bool wake = native.doorbells_disabled() && !(value >> 31);
                    if (!native.access(offset, true, value)) return false;
                    if (wake && csf == Csf::Running) {
                        std::fprintf(stderr, "TMEx CSF: AP enabled doorbells queues=%#x\n", sleeping_queues);
                        ring_mcu();
                        if (sleeping_queues) ring_queue(sleeping_queues);
                        sleeping_queues = 0;
                    }
                    if (csf == Csf::Off) {
                        std::fprintf(stderr, "TMEx CSF: MCU_CONTROL=%#x releasing Cortex-M7\n", value);
                        csf = Csf::Boot;
                        csf_event.notify(sc_core::SC_ZERO_TIME);
                    }
                    return true;
                }
                if (write && offset >= 0x80000 && !worker) {
                    if (!native.can_ring(offset)) return false;
                    if (csf_shared.size() && csf != Csf::Running) return true;
                    if (native.mirror_doorbell()) {
                        if (csf_groups.size() && bank > 8 && bank <= 23)
                            sleeping_queues |= 1u << (bank - 8);
                        std::fprintf(stderr, "TMEx CSF: DB%u mirrored to AP\n", bank - 8);
                        return true;
                    }
                    if (csf == Csf::Running && bank == 8) ring_mcu();
                    if (csf_groups.size()) {
                        if (bank > 8 && bank <= 23) {
                            const uint32_t bit = 1u << (bank - 8);
                            if (!channels.defer(bit)) ring_queue(bit);
                        }
                        return true;
                    }
                    pending |= 1ULL << (bank - 8);
                    submitted.notify(sc_core::SC_ZERO_TIME);
                    return true;
                }
                if (write && (offset == 0x3100 || offset >= 0x80000)) {
                    const uint64_t epoch = generation;
                    unsigned beats = 0;
                    unsigned group = 0;
                    uint64_t group_epoch = 0;
                    tmex::Mmu::Translations translations;
                    auto transfer = [&](unsigned as, uint64_t va, void* data, size_t len, bool store, bool exec) {
                        return spaces.transfer(bus, as, va, static_cast<uint8_t*>(data), len,
                                               store, exec, &translations);
                    };
                    auto mem = [&](unsigned as, uint64_t va, void* data, size_t len, bool store, bool exec) {
                        // Give other masters a QVP quantum to handle timers,
                        // change page tables or reset the GPU.
                        if (worker && ++beats == 16384) {
                            sc_core::wait(sc_core::sc_time(10, sc_core::SC_MS));
                            if (epoch != generation) throw Cancelled {};
                            // A CSG may have terminated and released its JASID
                            // during this very DMA. Check before the page walk.
                            if (csf_groups.size() && group_epoch != native.group_epoch(group)) return false;
                            beats = 0;
                            translations = {};
                            if (!csf_groups.size() && (pending & 1)) {
                                native.ping(transfer);
                                update_irqs();
                            }
                        }
                        return transfer(as, va, data, len, store, exec);
                    };
                    if (worker && csf_groups.size()) {
                        // M7 mode queues CSHWIFs instead of AP doorbell numbers.
                        const unsigned index = bank - 8;
                        if (index >= channels.streams.size()) return false;
                        auto& ch = channels.streams[index];
                        if (ch.command != 2 || ch.irq) return true;
                        group = ch.stream >> 8;
                        group_epoch = native.group_epoch(group);
                        if (!native.execute(mem, ch, ns, index)) {
                            if (group_epoch != native.group_epoch(group)) return true;
                            std::fputs("TMEx CSF: channel execution failed\n", stderr);
                            return false;
                        }
                        if (ch.ready) {
                            // Revisit this slice after every other channel in the batch.
                            ch.ready = false;
                            pending |= 1ULL << index;
                        }
                        update_channel_irqs();
                        return true;
                    }
                    const bool ok = native.service(mem, offset, value, ns);
                    if (worker && ok) pending |= native.runnable_doorbells();
                    return ok;
                }
            }
            bool ok = native.access(offset, write, value, ns);
            if (!ok) std::fprintf(stderr, "TMEx: unsupported AW %s %#x value=%#x\n",
                                  write ? "write" : "read", offset, value);
            if (native.rg_pending()) s.rg[0].irq.raw |= 1;
            return ok;
        }
        if (bank) {
            auto* ptr = compute.memory.data() + reg;
            if (write) std::memcpy(ptr, &value, 4);
            else std::memcpy(&value, ptr, 4);
            return true;
        }
        switch (reg) {
        case 0:
            if (write) return false;
            value = 0x31534351; // QCS1
            break;
        case 4: return rw(compute.base, write, value);
        case 8: return rw(compute.count, write, value);
        case 12:
            if (!write || value != 1 || compute.status) return false;
            // Acquire AW0 for this synchronous dispatch on partition zero.
            if (!command(0, 0x21)) compute.status = tmex::Compute::NO_WINDOW;
            else {
                compute.status = compute.execute(bus);
                command(0, 0x20);
            }
            break;
        case 16:
            if (write) compute.status &= ~value;
            else value = compute.status;
            break;
        case 20: return rw(compute.mask, write, value);
        case 24: case 28: {
            const unsigned shift = (reg - 24) * 8;
            auto& ttbr = compute.mmu.ttbr;
            if (write) ttbr = (ttbr & ~(0xffffffffULL << shift)) | (uint64_t(value) << shift);
            else value = uint32_t(ttbr >> shift);
            break;
        }
        case 32: case 36: case 40:
            if (write) return false;
            value = reg == 32 ? compute.mmu.fault : uint32_t(compute.mmu.fault_va >> ((reg - 36) * 8));
            break;
        default: return false;
        }
        return true;
    }

    bool decode(int port, unsigned bank, unsigned reg, bool write, uint32_t& value)
    {
        if (reg < 0x28) {
            if (write) return false;
            value = discover(reg);
            return true;
        }
        if (port == SYSTEM) return bank ? assignment(reg, write, value)
                                        : system_reg(reg, write, value);
        if (port == RG) return group_reg(bank, reg, write, value);

        auto& pc = s.pc[bank];
        if (reg >= 0x40 && reg < 0x50) return pc.irq.access(reg - 0x40, write, value);
        if (!write && reg == 0x60) value = pc.state();
        else if (write && reg == 0x100) {
            if (!command(bank, value)) pc.irq.raw |= PC_INVALID;
        } else return false;
        return true;
    }

    unsigned access(int port, tlm::tlm_generic_payload& tx, bool debug, sc_core::sc_time& delay)
    {
        tx.set_dmi_allowed(false);
        const auto addr = tx.get_address();
        const bool full_aw = port == AW && panthor.get_value();
        const unsigned width = tx.get_data_length();
        const unsigned limit = full_aw ? 0x480000 : (port == SYSTEM || port == AW) ? 0x20000 : 0x40000;
        if ((!tx.is_read() && !tx.is_write()) || (debug && tx.is_write()))
            tx.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
        else if (tx.get_byte_enable_ptr())
            tx.set_response_status(tlm::TLM_BYTE_ENABLE_ERROR_RESPONSE);
        else if (!tx.get_data_ptr() || (width != 4 && !(full_aw && width == 8)) ||
                 (tx.get_streaming_width() && tx.get_streaming_width() < width))
            tx.set_response_status(tlm::TLM_BURST_ERROR_RESPONSE);
        else if ((addr & (width - 1)) || addr > limit - width)
            tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
        else {
            if (full_aw && !debug && !ap_clock) {
                const auto* origin = tx.get_extension<QemuInstanceHintTlmExtension>();
                if (origin && origin->instance && !origin->instance->is_icount_enabled())
                    ap_clock = origin->instance;
            }
            // A 64-bit register read must sample both halves at the same instant.
            const uint64_t ns = full_aw && addr >= 0x3090 && addr < 0x30a0 ? gpu_time_ns() : 0;
            for (unsigned i = 0; i < width; i += 4) {
                uint32_t value = 0;
                if (tx.is_write()) std::memcpy(&value, tx.get_data_ptr() + i, 4);
                const unsigned reg = (addr + i) & 0xffff;
                bool ok = port == AW ? aw_reg(addr >> 16, reg, tx.is_write(), value, delay, ns)
                                     : decode(port, addr >> 16, reg, tx.is_write(), value);
                if (!ok) {
                    tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
                    return 0;
                }
                if (tx.is_read()) std::memcpy(tx.get_data_ptr() + i, &value, 4);
            }
            if (!debug && (tx.is_write() || full_aw)) update_irqs();
            tx.set_response_status(tlm::TLM_OK_RESPONSE);
            return width;
        }
        return 0;
    }

    void transport(int port, tlm::tlm_generic_payload& tx, sc_core::sc_time& delay)
    {
        access(port, tx, false, delay);
    }

    unsigned debug_transport(int port, tlm::tlm_generic_payload& tx)
    {
        sc_core::sc_time delay;
        return access(port, tx, true, delay);
    }

public:
    using Socket = tlm_utils::simple_target_socket_tagged<tmex_am, DEFAULT_TLM_BUSWIDTH>;
    Socket system_socket {"system_socket"}, pc_socket {"pc_socket"}, rg_socket {"rg_socket"};
    TargetSignalSocket<bool> reset {"reset"};
    tlm_utils::simple_initiator_socket_b<tmex_am, DEFAULT_TLM_BUSWIDTH,
                                         tlm::tlm_base_protocol_types, sc_core::SC_ZERO_OR_MORE_BOUND> dma {"dma"};
    Socket aw_socket {"aw_socket"};
    tlm_utils::simple_target_socket_optional<tmex_am, DEFAULT_TLM_BUSWIDTH> csf_shared {"csf_shared"};
    tlm_utils::simple_target_socket_optional<tmex_am, DEFAULT_TLM_BUSWIDTH> csf_power {"csf_power"};
    using Region = tlm_utils::simple_target_socket_tagged_optional<tmex_am, DEFAULT_TLM_BUSWIDTH>;
    tlm_utils::simple_target_socket_optional<tmex_am, DEFAULT_TLM_BUSWIDTH> csf_engine {"csf_engine"};
    Region csf_window {"csf_window"};
    sc_core::sc_vector<Line> csf_stream_irq {"csf_stream_irq", channels.streams.size()};
    Line csf_retire_irq {"csf_retire_irq"};
    sc_core::sc_vector<Line> csf_iter_irq {"csf_iter_irq", channels.iterators.size()};
    InitiatorSignalSocket<uint32_t> csf_queue_db {"csf_queue_db"};
    Region csf_config {"csf_config"};
    Region csf_private {"csf_private"}, csf_groups {"csf_groups"};
    Region csf_context {"csf_context"}, csf_hw {"csf_hw"};
    TargetSignalSocket<bool> csf_group_irq {"csf_group_irq"};
    Line csf_doorbell {"csf_doorbell"};
    Line csf_reset {"csf_reset"}, csf_io_reset {"csf_io_reset"};
    TargetSignalSocket<bool> csf_job_irq {"csf_job_irq"};
    Line aw_irq {"aw_irq"};
    Line system_irq {"system_irq"};
    sc_core::sc_vector<Line> pc_irq {"pc_irq", COUNT}, rg_irq {"rg_irq", COUNT};

    explicit tmex_am(sc_core::sc_module_name name) : sc_core::sc_module(name)
    {
        auto bind_port = [this](Socket& socket, Port port) {
            socket.register_b_transport(this, &tmex_am::transport, port);
            socket.register_transport_dbg(this, &tmex_am::debug_transport, port);
        };
        SC_THREAD(process_jobs);
        SC_THREAD(process_csf);
        csf_power.register_b_transport(this, &tmex_am::power_transport);
        csf_shared.register_b_transport(this, &tmex_am::shared_transport);
        csf_engine.register_b_transport(this, &tmex_am::engine_transport);
        csf_config.register_b_transport(this, &tmex_am::csf_transport, 0x00404000);
        csf_window.register_b_transport(this, &tmex_am::csf_transport, 0x08000000);
        csf_private.register_b_transport(this, &tmex_am::csf_transport, 0x10000000);
        csf_groups.register_b_transport(this, &tmex_am::csf_transport, 0x18000000);
        csf_context.register_b_transport(this, &tmex_am::csf_transport, 0x30000000);
        csf_hw.register_b_transport(this, &tmex_am::csf_transport, 0x50000000);
        csf_group_irq.register_value_changed_cb([this](bool asserted) {
            if (asserted && csf == Csf::Running && csf_groups.size()) {
                native.mcu_group_irq();
                update_irqs();
                std::fputs("TMEx CSF: M7 JOB_INT_CSG_IF\n", stderr);
            }
        });
        csf_job_irq.register_value_changed_cb([this](bool asserted) {
            if (asserted && csf == Csf::Boot) {
                csf = Csf::Ready;
                csf_event.notify(sc_core::SC_ZERO_TIME);
            } else if (asserted && csf == Csf::Running) {
                native.mcu_job_irq();
                update_irqs();
                std::fputs("TMEx CSF: M7 JOB_INT_GLOBAL_IF\n", stderr);
            }
        });
        dma.register_invalidate_direct_mem_ptr(this, &tmex_am::invalidate_dma);
        bind_port(system_socket, SYSTEM);
        bind_port(pc_socket, PC);
        bind_port(rg_socket, RG);
        bind_port(aw_socket, AW);
        reset.register_value_changed_cb([this](bool asserted) {
            if (asserted) {
                invalidate_dma(0, UINT64_MAX);
                s = State {};
                compute.reset();
                cancel_jobs();
                native.reset();
                spaces = {};
                update_irqs();
            }
        });
    }
};
