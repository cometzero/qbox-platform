// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <module_factory_registery.h>
#include <ports/initiator-signal-socket.h>
#include <ports/target-signal-socket.h>
#include <systemc>
#include <tlm_sockets_buswidth.h>
#include <tlm_utils/simple_target_socket.h>
#include <tlm_utils/simple_initiator_socket.h>

// MCU-private aperture at 0x40000000. The offsets below are inferred from
// arch15.14 AM reset and IRQ handler transactions. Unknown addresses stay unmapped.
class tmex_csf_mcu : public sc_core::sc_module
{
    struct State {
        uint32_t local[4] {};
        struct Window { uint32_t attr, selector, lo, hi; } window[6] {};
        uint32_t pending = 0, enabled = 0;
        uint32_t gpu_raw = 0, gpu_mask = 0;
        uint32_t timer_ctrl[2] {}, compare[2] {};
        uint32_t channels[5] {};
        bool booted = false;
    } state;
    bool held = false;
    sc_core::sc_event expiry[2];
    sc_core::sc_time deadline[2];

    void program_timer(unsigned i)
    {
        auto& irq = i ? cycle_irq : system_irq;
        expiry[i].cancel();
        deadline[i] = sc_core::SC_ZERO_TIME;
        if (!irq.size()) return;
        if (irq->read()) irq->write(false);
        if (held || !state.timer_ctrl[i] || !state.compare[i]) return;
        // Relative compares count system ticks or groups of 64 GPU cycles.
        const sc_core::sc_time delay(double(state.compare[i]) * (i ? 32 : 8), sc_core::SC_NS);
        deadline[i] = sc_core::sc_time_stamp() + delay;
        expiry[i].notify(delay);
    }

    void timer_expired()
    {
        for (unsigned i = 0; i < 2; ++i) {
            if (!expiry[i].triggered() || held || !state.timer_ctrl[i] ||
                deadline[i] != sc_core::sc_time_stamp()) continue;
            std::fprintf(stderr, "TMEx CSF: timer IRQ%u compare=%#x\n", i + 6, state.compare[i]);
            (i ? cycle_irq : system_irq)->write(true);
        }
    }

    void update_irqs()
    {
        auto drive = [](auto& port, bool level) {
            if (port.size() && port->read() != level) port->write(level);
        };
        drive(doorbell_irq, state.pending & state.enabled);
        drive(gpu_irq, state.gpu_raw & state.gpu_mask);
    }

    bool access(unsigned addr, bool write, uint32_t& data)
    {
        auto rw = [&](uint32_t& v) {
            if (write) v = data;
            else data = v;
            return true;
        };
        if (addr >= 0x22000 && addr <= 0x2200c)
            return rw(state.local[(addr - 0x22000) / 4]);
        if (addr >= 0x22100 && addr < 0x22700) {
            auto& win = state.window[(addr - 0x22100) / 256];
            switch (addr & 255) {
            case 0: return rw(win.attr);
            case 4: return rw(win.selector);
            case 8: return rw(win.lo);
            case 12: return rw(win.hi);
            default: return false;
            }
        }
        switch (addr) {
        case 0x1000: // The group block and global interface have separate AP latches.
            if (write && data == 1 && state.booted && group_irq.size()) {
                group_irq->write(true);
                group_irq->write(false);
                return true;
            }
            if (!write || data != (1u << 31)) return false;
            if (!state.booted) {
                state.booted = true;
                std::fprintf(stderr, "TMEx CSF: MCU JOB_INT_GLOBAL_IF %#x local=%#x/%#x VA=%#x/%#x\n",
                             data, state.local[0], state.local[1],
                             state.window[1].lo, state.window[5].lo);
            }
            // Each write sets the AP latch, including after an AP W1C.
            if (job_irq.size()) {
                job_irq->write(true);
                job_irq->write(false);
            }
            return true;
        // IRQ 2 scans banks, intersects pending with enabled, then clears bits.
        // DB0 carries global and CSG requests. User doorbells start at DB1.
        case 0x20000: case 0x20080: case 0x20084: case 0x20200: case 0x20204:
            if (write) return false;
            if (addr == 0x20000) data = !!(state.pending & state.enabled);
            else if (addr == 0x20080) data = state.pending;
            else if (addr == 0x20200) data = state.enabled;
            else data = 0;
            return true;
        case 0x20180:
            if (!write) return false;
            state.pending &= ~data;
            update_irqs();
            return true;
        case 0x20300:
            if (!write) return false;
            state.enabled &= ~data;
            update_irqs();
            return true;
        case 0x20280:
            if (!write) return false;
            state.enabled |= data;
            update_irqs();
            return true;
        case 0x24000: case 0x24004:
        case 0x24018: case 0x24038: {
            const bool control = addr < 0x24018;
            const unsigned i = (addr >> (control ? 2 : 5)) & 1;
            if (control && write && data > 1) return false;
            rw(control ? state.timer_ctrl[i] : state.compare[i]);
            if (write) program_timer(i);
            return true;
        }
        case 0x24010: case 0x24014: case 0x24030: case 0x24034:
        // MCU-local GPU control follows panthor_regs.h, independent of AW0.
        case 0x25490: case 0x25494: case 0x25498: case 0x2549c: {
            if (write) return false;
            const uint64_t ns = uint64_t(sc_core::sc_time_stamp().to_seconds() * 1e9);
            // Apollo's architectural timer runs at 125 MHz. AW0 models 2 GPU cycles/ns.
            const uint64_t ticks = (addr < 0x24020 || (addr & 8)) ? ns / 8 : ns * 2;
            data = ticks >> ((addr & 4) * 8);
            return true;
        }
        case 0x25824:
            if (!write) data = 6;
            return !write;
        case 0x25420: case 0x2542c:
            if (write) return false;
            data = addr == 0x25420 ? state.gpu_raw : state.gpu_raw & state.gpu_mask;
            return true;
        case 0x25424:
            if (!write) return false;
            state.gpu_raw &= ~data;
            update_irqs();
            return true;
        case 0x25428:
            rw(state.gpu_mask);
            update_irqs();
            return true;
        case 0x25430:
            if (!write) return false;
            if ((data & 255) == 4) {
                // No dirty cache within this coherent model.
                state.gpu_raw |= 1u << 17;
                update_irqs();
            } else if (data != 0x103 && data != 3 && data != 6 && data != 0x10) {
                return false;
            }
            std::fprintf(stderr, "TMEx CSF: GPU_CMD=%#x raw=%#x\n", data, state.gpu_raw);
            return true;
        case 0x300c0: case 0x300c4: case 0x300c8:
            return rw(state.channels[(addr - 0x300c0) / 4]);
        case 0x300d0: return rw(state.channels[3]);
        case 0x300e8: return rw(state.channels[4]);
        // Cold reset, no pending events, optional engines absent.
        case 0x22010: case 0x300d4: // Unused local and channel control fields.
        case 0x2543c: case 0x25440: case 0x25444: // GPU fault latch.
        // Additional status and counter snapshots in the M7 exception record.
        case 0x25028: case 0x25034: case 0x2503c: case 0x25040: case 0x25044:
        case 0x25460: case 0x25464: case 0x25468: case 0x2546c:
        case 0x25470: case 0x25474: case 0x25478: case 0x2547c: case 0x25788:
        case 0x25434: case 0x254a0: case 0x254a4: case 0x25820:
        case 0x25024: case 0x2594c: case 0x25a04: case 0x25a0c:
        case 0x25a10: case 0x25a14: case 0x25a50: case 0x25a54:
        case 0x25a40: case 0x25a44: case 0x25a48: case 0x25a4c:
        case 0x300a0: case 0x300a4: case 0x300a8:
        case 0x300b0: case 0x300b4: case 0x300b8: case 0x300bc:
            if (!write) data = 0;
            return !write;
        // Presumed discovery and power-domain mirrors for the MC4 configuration.
        case 0x25020: case 0x25a00: case 0x25a08:
            if (!write) data = 0x01010101;
            return !write;
        case 0x25948:
            if (!write) data = 1;
            return !write;
        case 0x30004: // Neural iterator count, absent on MC4.
            if (!write) data = 0;
            return !write;
        case 0x30010: case 0x30014: case 0x30018: case 0x3001c:
            // CSHWIF register count must match the AM CS_FEATURES publication.
            if (!write) data = engine.size() ? 128 : 0;
            return !write;
        case 0x300ac:
            if (!write) data = engine.size() ? 8u << 16 : 0;
            return !write;
        case 0x30000:
            // Sixteen scoreboard slots, one iterator per type and four CSHWIFs.
            if (!write) data = engine.size() ? 0x10010844 : 0xf0000000;
            return !write;
        default: return false;
        }
    }

    void transport(tlm::tlm_generic_payload& tx, sc_core::sc_time& delay)
    {
        tx.set_dmi_allowed(false);
        const auto addr = tx.get_address();
        if (!tx.is_read() && !tx.is_write())
            tx.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
        else if (tx.get_byte_enable_ptr())
            tx.set_response_status(tlm::TLM_BYTE_ENABLE_ERROR_RESPONSE);
        else if (!tx.get_data_ptr() || tx.get_data_length() != 4 ||
                 (tx.get_streaming_width() && tx.get_streaming_width() < 4))
            tx.set_response_status(tlm::TLM_BURST_ERROR_RESPONSE);
        else if (held || addr >= 0x40000 || (addr & 3))
            tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
        else if (engine.size() && (addr >= 0x31000 || (addr >= 0x22104 && addr <= 0x2210c))) {
            engine->b_transport(tx, delay);
        } else if (power.size() && ((addr == 0x25100 && tx.is_read()) || (addr >= 0x25820 && addr < 0x25838) ||
                                  (addr >= 0x25940 && addr < 0x25960) ||
                                  (addr >= 0x25a00 && addr < 0x25a20) ||
                                  (addr >= 0x25a40 && addr < 0x25a60))) {
            // PWR control, tiler, shader and neural domains in the live AW.
            power->b_transport(tx, delay);
        } else {
            uint32_t data = 0;
            if (tx.is_write()) std::memcpy(&data, tx.get_data_ptr(), 4);
            if (!access(addr, tx.is_write(), data)) {
                std::fprintf(stderr, "TMEx CSF: unmodeled MCU %s %#x\n",
                             tx.is_write() ? "write" : "read", unsigned(addr) + 0x40000000);
                tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
                return;
            }
            if (power.size() && addr == 0x25430 && data == 0x10)
                return power->b_transport(tx, delay);
            if (tx.is_read()) std::memcpy(tx.get_data_ptr(), &data, 4);
            tx.set_response_status(tlm::TLM_OK_RESPONSE);
        }
    }

public:
    tlm_utils::simple_target_socket<tmex_csf_mcu, DEFAULT_TLM_BUSWIDTH> target_socket {"target_socket"};
    tlm_utils::simple_initiator_socket_optional<tmex_csf_mcu, DEFAULT_TLM_BUSWIDTH> power {"power"};
    tlm_utils::simple_initiator_socket_optional<tmex_csf_mcu, DEFAULT_TLM_BUSWIDTH> engine {"engine"};
    TargetSignalSocket<uint32_t> queue_doorbell {"queue_doorbell"};
    InitiatorSignalSocket<bool> group_irq {"group_irq"};
    InitiatorSignalSocket<bool> job_irq {"job_irq"}, doorbell_irq {"doorbell_irq"}, gpu_irq {"gpu_irq"};
    InitiatorSignalSocket<bool> system_irq {"system_irq"}, cycle_irq {"cycle_irq"};
    TargetSignalSocket<bool> doorbell {"doorbell"};
    TargetSignalSocket<bool> reset {"reset"};

    explicit tmex_csf_mcu(sc_core::sc_module_name name) : sc_core::sc_module(name)
    {
        SC_METHOD(timer_expired);
        sensitive << expiry[0] << expiry[1];
        dont_initialize();
        target_socket.register_b_transport(this, &tmex_csf_mcu::transport);
        doorbell.register_value_changed_cb([this](bool asserted) {
            if (!held && asserted) {
                state.pending |= 1;
                update_irqs();
            }
        });
        queue_doorbell.register_value_changed_cb([this](uint32_t bits) {
            if (!held && bits) {
                state.pending |= bits;
                update_irqs();
            }
        });
        reset.register_value_changed_cb([this](bool value) {
            held = value;
            if (held) {
                state = {};
                program_timer(0);
                program_timer(1);
                update_irqs();
            }
        });
    }
};
