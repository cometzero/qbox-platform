/*
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

#include <cci_configuration>
#include <module_factory_registery.h>
#include <ports/target-signal-socket.h>
#include <runonsysc.h>
#include <systemc>
#include <tlm>
#include <tlm_sockets_buswidth.h>
#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/simple_target_socket.h>

class apollo_sbist : public sc_core::sc_module
{
    static constexpr uint64_t CORE_STRIDE = 0x10000;
    static constexpr unsigned int CORES_PER_CLUSTER = 4;
    static constexpr uint64_t STATUS_MASK = 0xf;
    static constexpr uint64_t FAIL = 4;
    static constexpr uint64_t FREQ_MASK = 0xffffffff00000000ull;
    static constexpr unsigned int DEADLCK_RECORD0 = 190;
    static constexpr unsigned int EQ_FAIL_RECORD0 = 210;

    struct Core {
        uint64_t fctlr = 160ull << 32;
        uint64_t fpir = 0;
        uint64_t ffmir = 0;
        uint64_t sor = 0;
        sc_core::sc_time deadline = sc_core::sc_max_time();
    };
    std::array<Core, CORES_PER_CLUSTER> m_cores {};
    sc_core::sc_event m_timeout;
    gs::runonsysc m_run_on_sysc;

    void pulse(unsigned int first_record, unsigned int cpu)
    {
        // A regular bank 1 input. SCP controls upgrade and threshold in IMPDEF.
        const auto record = first_record + p_cpu_base.get_value() + cpu;
        for (uint32_t level : {1u, 0u}) {
            tlm::tlm_generic_payload trans;
            trans.set_address(0x10000 + record * 0x40);
            trans.set_command(tlm::TLM_WRITE_COMMAND);
            trans.set_data_length(sizeof(level));
            trans.set_streaming_width(sizeof(level));
            trans.set_data_ptr(reinterpret_cast<unsigned char*>(&level));
            sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
            fault_socket->b_transport(trans, delay);
            if (!trans.is_response_ok())
                SC_REPORT_ERROR(name(), "SBISTC FMU input rejected");
        }
    }

    void reschedule()
    {
        m_timeout.cancel();
        auto next = sc_core::sc_max_time();
        for (const auto& core : m_cores)
            next = std::min(next, core.deadline);
        if (next != sc_core::sc_max_time())
            m_timeout.notify(next - sc_core::sc_time_stamp());
    }

    void expire()
    {
        for (unsigned int cpu = 0; cpu < CORES_PER_CLUSTER; ++cpu) {
            auto& core = m_cores[cpu];
            if (core.deadline > sc_core::sc_time_stamp())
                continue;
            core.deadline = sc_core::sc_max_time();
            core.fctlr = (core.fctlr & FREQ_MASK) | FAIL;
            core.ffmir = 1;
            pulse(DEADLCK_RECORD0, cpu);
            pulse(EQ_FAIL_RECORD0, cpu);
        }
        reschedule();
    }

    void configure(unsigned int cpu, uint64_t value)
    {
        auto& core = m_cores[cpu];
        auto status = value & STATUS_MASK;
        if (status > 5) {
            core.sor |= 0x11;
            status = FAIL;
        }
        const auto freq = value >> 32;
        const bool reload = core.deadline == sc_core::sc_max_time() ||
                            freq != (core.fctlr >> 32);
        core.fctlr = (value & FREQ_MASK) | status;
        if (status == 1 || status == 2) {
            // Cfg2 counts 32 cycles per unit at 125 MHz, including across 1 <-> 2.
            if (!reload)
                return;
            core.deadline = sc_core::sc_time_stamp() + sc_core::sc_time(freq * 32 * 8, sc_core::SC_NS);
        } else {
            core.deadline = sc_core::sc_max_time();
        }
        reschedule();
        if (status == FAIL)
            pulse(EQ_FAIL_RECORD0, cpu);
    }

    void access(tlm::tlm_generic_payload& trans, bool debug)
    {
        trans.set_dmi_allowed(false);
        const auto offset = trans.get_address();
        const auto cpu = offset / CORE_STRIDE;
        const auto reg = offset % CORE_STRIDE;
        auto* data = trans.get_data_ptr();
        if (cpu >= CORES_PER_CLUSTER || offset % 8 || reg > 0x20) {
            trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            return;
        }
        if (!data || trans.get_data_length() != 8 || trans.get_streaming_width() < 8) {
            trans.set_response_status(tlm::TLM_BURST_ERROR_RESPONSE);
            return;
        }
        if (trans.get_byte_enable_ptr()) {
            trans.set_response_status(tlm::TLM_BYTE_ENABLE_ERROR_RESPONSE);
            return;
        }
        auto& core = m_cores[cpu];
        uint64_t value = 0;
        if (trans.is_read()) {
            switch (reg) {
            case 0x00: value = core.fctlr; break;
            case 0x08: value = core.fpir; break;
            case 0x10: value = core.ffmir; break;
            case 0x18: value = 0x41000000; break;
            case 0x20: value = core.sor; break;
            }
            std::memcpy(data, &value, sizeof(value));
        } else if (trans.is_write() && !debug) {
            std::memcpy(&value, data, sizeof(value));
            if (reset_in.read()) {
                trans.set_response_status(tlm::TLM_OK_RESPONSE);
                return;
            }
            switch (reg) {
            case 0x00: configure(cpu, value); break;
            case 0x08: core.fpir = value & 0x3f3fffff; break;
            case 0x10:
                value &= 0xf;
                if (value == 3 || value > 4) {
                    core.sor |= 0x2021;
                    configure(cpu, (core.fctlr & FREQ_MASK) | FAIL);
                    trans.set_response_status(tlm::TLM_GENERIC_ERROR_RESPONSE);
                    return;
                }
                core.ffmir = value;
                break;
            case 0x18:
                trans.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
                return;
            case 0x20: core.sor &= ~value; break;
            }
        } else {
            trans.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
            return;
        }
        trans.set_response_status(tlm::TLM_OK_RESPONSE);
    }

public:
    cci::cci_param<unsigned int> p_cpu_base{"cpu_base", 0};
    TargetSignalSocket<bool> reset_in{"reset_in"};
    tlm_utils::simple_target_socket_optional<apollo_sbist, DEFAULT_TLM_BUSWIDTH>
        target_socket{"target_socket"};
    tlm_utils::simple_initiator_socket<apollo_sbist, DEFAULT_TLM_BUSWIDTH>
        fault_socket{"fault_socket"};

    explicit apollo_sbist(sc_core::sc_module_name name)
        : sc_core::sc_module(name)
        , m_run_on_sysc("run_on_sysc")
    {
        SC_METHOD(expire);
        sensitive << m_timeout;
        dont_initialize();
        reset_in.register_value_changed_cb([this](bool asserted) {
            if (asserted) {
                m_timeout.cancel();
                m_cores = {};
            }
        });
        target_socket.register_b_transport(this, &apollo_sbist::b_transport);
        target_socket.register_transport_dbg(this, &apollo_sbist::transport_dbg);
    }

    void b_transport(tlm::tlm_generic_payload& trans, sc_core::sc_time& delay)
    {
        if (!m_run_on_sysc.run_on_sysc([&] {
                if (delay != sc_core::SC_ZERO_TIME) {
                    if (sc_core::sc_get_current_process_handle().proc_kind() != sc_core::SC_THREAD_PROC_) {
                        trans.set_response_status(tlm::TLM_GENERIC_ERROR_RESPONSE);
                        return;
                    }
                    sc_core::wait(delay);
                    delay = sc_core::SC_ZERO_TIME;
                }
                if (m_timeout.triggered())
                    expire();
                access(trans, false);
            }))
            trans.set_response_status(tlm::TLM_GENERIC_ERROR_RESPONSE);
    }

    unsigned int transport_dbg(tlm::tlm_generic_payload& trans)
    {
        access(trans, true);
        return trans.is_response_ok() ? trans.get_data_length() : 0;
    }
};

extern "C" void module_register();
