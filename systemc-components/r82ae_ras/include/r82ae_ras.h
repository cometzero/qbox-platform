// SPDX-License-Identifier: BSD-3-Clause
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <module_factory_registery.h>
#include <ports/target-signal-socket.h>
#include <systemc>
#include <tlm_sockets_buswidth.h>
#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/simple_target_socket.h>

// Cfg2 external RAS pages, indexed by CL0 core 0 then CL1 cores 0..3.
class r82ae_ras : public sc_core::sc_module
{
    static constexpr unsigned CORES = 5;
    static constexpr unsigned RECORDS = 10;
    static constexpr uint32_t FR[RECORDS] = {
        0x8209a2, 0x9229a2, 0, 0, 0x9229a2, 0, 0, 0x9209a2, 0x9209a2, 0
    };
    static constexpr uint32_t PFG[RECORDS] = {0, 0x62, 0, 0, 0x66, 0, 0, 0x0a, 0x02, 0};
    static constexpr uint32_t VALID = 1u << 30, UE = 1u << 29, OVERFLOW = 1u << 27;
    static constexpr uint32_t CE = 1u << 25, DE = 1u << 23, UET = 3u << 20;
    static constexpr uint32_t ENABLE = 1u << 31;
    struct Record {
        uint32_t ctl = 0, status = 0, pfg = 0, countdown = 0;
        uint8_t count = 0;
        sc_core::sc_time deadline = sc_core::SC_ZERO_TIME;
    };
    std::array<std::array<Record, RECORDS>, CORES> m_records {};
    std::array<bool, 174> m_levels {};
    sc_core::sc_event m_expire;

    static bool shared(unsigned n)
    {
        return n == 0 || (n >= 4 && n <= 6) || n >= 8;
    }

    static unsigned owner(unsigned core, unsigned n)
    {
        return core && shared(n) ? 1 : core;
    }

    void drive(unsigned node, bool level)
    {
        if (m_levels[node] == level) return;
        uint32_t signal = level;
        tlm::tlm_generic_payload tx;
        tx.set_command(tlm::TLM_WRITE_COMMAND);
        tx.set_address(0x30000 + 0x40 * node);
        tx.set_data_ptr(reinterpret_cast<unsigned char*>(&signal));
        tx.set_data_length(sizeof(signal));
        tx.set_streaming_width(sizeof(signal));
        sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
        fault_socket->b_transport(tx, delay);
        if (tx.is_response_error()) {
            SC_REPORT_ERROR(name(), "FMU3 rejected R82AE fault");
            return;
        }
        m_levels[node] = level;
    }

    void update(unsigned core, bool complex)
    {
        // Each complex and each private core has a separate FHI/ERI pair.
        const unsigned node = complex ? (core ? 128 : 0) : (core ? 154 + 6 * (core - 1) : 23);
        bool fhi = false, eri = false;
        for (unsigned n = 0; n < RECORDS; ++n) {
            const auto& r = m_records[core][n];
            if (shared(n) != complex || !(r.status & VALID) || !(r.ctl & 1)) continue;
            if (r.status & UE) eri |= (r.ctl & 4) != 0;
            else if (r.status & DE) fhi |= (r.ctl & 8) != 0;
            else fhi |= (r.ctl & 0x100) && (r.count & 0x80);
        }
        drive(node, fhi);
        drive(node + 1, eri);
    }

    static void generate(Record& r)
    {
        r.deadline = sc_core::SC_ZERO_TIME;
        r.countdown = 0;
        r.pfg &= ~ENABLE;
        if (!(r.ctl & 1) || !r.pfg) return;
        if (r.status & VALID) r.status |= OVERFLOW;
        r.status |= VALID | 0x12;
        if (r.pfg & 0x0e) {
            r.status = (r.status & ~UET) | UE;
            if (!(r.pfg & 2)) r.status |= (r.pfg & 4) ? (1u << 20) : UET;
        } else if (r.pfg & 0x20) {
            r.status |= DE;
        } else {
            r.count = (r.count & 0x80) | ((r.count & 0x7f) + 1);
            r.status |= CE | (1u << 26);
            if (r.count & 0x80) r.status |= OVERFLOW;
        }
    }

    void expire()
    {
        const auto now = sc_core::sc_time_stamp();
        for (unsigned core = 0; core < CORES; ++core) {
            for (unsigned n = 0; n < RECORDS; ++n) {
                auto& r = m_records[core][n];
                if (!(r.pfg & ENABLE)) continue;
                if (r.deadline > now) {
                    m_expire.notify(r.deadline - now);
                    continue;
                }
                generate(r);
                update(core, shared(n));
            }
        }
    }

    uint64_t read(unsigned core, unsigned offset) const
    {
        if (offset == 0xe00) {
            uint32_t group = 0;
            for (unsigned i = 0; i < RECORDS; ++i)
                if (m_records[owner(core, i)][i].status & VALID) group |= 1u << i;
            return group;
        }
        const unsigned n = (offset & 0x7ff) / 0x40;
        if (n >= RECORDS || !FR[n]) return 0;
        const auto& r = m_records[owner(core, n)][n];
        switch (offset & 0x83f) {
        case 0: return FR[n];
        case 8: return r.ctl;
        case 0x10: return r.status;
        case 0x20: return uint64_t(r.count) << 32;
        case 0x800: return PFG[n] ? (1u << 30) | PFG[n] : 0;
        case 0x808: return PFG[n] ? (1u << 12) | r.pfg : 0;
        case 0x810: return r.countdown;
        default: return 0;
        }
    }

    void write(unsigned core, unsigned offset, uint64_t value, uint64_t mask)
    {
        const unsigned n = (offset & 0x7ff) / 0x40;
        if (n >= RECORDS || !FR[n]) return;
        core = owner(core, n);
        auto& r = m_records[core][n];
        if ((offset & 0x83f) == 0x20) {
            if ((FR[n] & 0x2000) && (mask >> 32)) r.count = value >> 32;
            return;
        }
        if (!(mask & 0xffffffff)) return;
        switch (offset & 0x83f) {
        case 8: r.ctl = value & 0x250d; break;
        case 0x10: {
            const auto pending = r.status & 0x6b800000;
            if ((value & pending) == pending) r.status &= ~(value & 0xfff80000);
            break;
        }
        case 0x808:
            if (!PFG[n]) return;
            r.pfg = value & (ENABLE | PFG[n]);
            if (r.pfg & ENABLE) {
                // Use the QVP SI counter period (125 MHz).
                const sc_core::sc_time delta(8.0 * std::max(1u, r.countdown), sc_core::SC_NS);
                r.deadline = sc_core::sc_time_stamp() + delta;
                m_expire.notify(delta);
            }
            return;
        case 0x810:
            if (PFG[n]) r.countdown = value;
            return;
        default: return;
        }
        update(core, shared(n));
    }

    unsigned access(int core, tlm::tlm_generic_payload& tx)
    {
        const auto addr = tx.get_address();
        const unsigned len = tx.get_data_length();
        tx.set_dmi_allowed(false);
        if (addr >= 0x1000 || !tx.get_data_ptr() || (len != 4 && len != 8) || addr % len) {
            tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            return 0;
        }
        if (tx.get_byte_enable_ptr() || tx.get_streaming_width() < len) {
            tx.set_response_status(tx.get_byte_enable_ptr() ? tlm::TLM_BYTE_ENABLE_ERROR_RESPONSE :
                                                            tlm::TLM_BURST_ERROR_RESPONSE);
            return 0;
        }
        const unsigned offset = addr & ~7u, shift = (addr & 4) * 8;
        if (tx.is_read()) {
            const uint64_t value = read(core, offset) >> shift;
            std::memcpy(tx.get_data_ptr(), &value, len);
        } else if (tx.is_write()) {
            uint64_t value = 0;
            std::memcpy(&value, tx.get_data_ptr(), len);
            write(core, offset, value << shift, len == 8 ? UINT64_MAX : uint64_t(UINT32_MAX) << shift);
        } else {
            tx.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
            return 0;
        }
        tx.set_response_status(tlm::TLM_OK_RESPONSE);
        return len;
    }

    void transport(int core, tlm::tlm_generic_payload& tx, sc_core::sc_time&) { access(core, tx); }

public:
    SC_HAS_PROCESS(r82ae_ras);
    using Socket = tlm_utils::simple_target_socket_tagged_b<
        r82ae_ras, DEFAULT_TLM_BUSWIDTH, tlm::tlm_base_protocol_types, sc_core::SC_ZERO_OR_MORE_BOUND>;
    sc_core::sc_vector<Socket> core {"core", CORES};
    tlm_utils::simple_initiator_socket<r82ae_ras, DEFAULT_TLM_BUSWIDTH> fault_socket {"fault_socket"};
    TargetSignalSocket<bool> reset_in {"reset_in"};

    explicit r82ae_ras(sc_core::sc_module_name name) : sc_core::sc_module(name)
    {
        for (unsigned i = 0; i < CORES; ++i) {
            core[i].register_b_transport(this, &r82ae_ras::transport, i);
            core[i].register_transport_dbg(this, &r82ae_ras::access, i);
        }
        reset_in.register_value_changed_cb([this](bool value) {
            if (!value) return;
            m_expire.cancel();
            m_records = {};
            for (unsigned i = 0; i < m_levels.size(); ++i) drive(i, false);
        });
        SC_METHOD(expire);
        sensitive << m_expire;
        dont_initialize();
    }
};
