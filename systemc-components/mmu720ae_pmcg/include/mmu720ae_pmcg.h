/* SPDX-License-Identifier: BSD-3-Clause */

#pragma once

#include <array>
#include <cstdint>
#include <cstring>

#include <ports/initiator-signal-socket.h>
#include <ports/target-signal-socket.h>
#include <tlm-extensions/request-context.h>
#include <tlm_sockets_buswidth.h>
#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/simple_target_socket.h>

class mmu720ae_pmcg : public sc_core::sc_module
{
    static constexpr unsigned TBUS = 5;
    static constexpr unsigned COUNTERS = 32;
    static constexpr uint32_t TRANSACTION = 1;
    static constexpr uint32_t SPAN = 1u << 29;
    static constexpr uint32_t RELOC = 0x10000;

    struct Bank {
        std::array<uint32_t, COUNTERS> count {}, type {};
        uint32_t enabled = 0, interrupts = 0, overflow = 0, smr = 0;
        bool running = false, irq_enabled = false;

        uint32_t pending() const { return irq_enabled ? interrupts & overflow : 0; }

        void transaction(uint32_t sid)
        {
            if (!running || !enabled) return;
            // SPAN ignores trailing ones in SMR and the first zero above them.
            const uint32_t ignored = type[0] & SPAN ? smr ^ (smr + 1) : 0;
            if ((sid ^ smr) & ~ignored) return;
            for (unsigned i = 0; i < COUNTERS; ++i) {
                if ((enabled & (1u << i)) && (type[i] & 0xffff) == TRANSACTION && ++count[i] == 0)
                    overflow |= 1u << i;
            }
        }

        uint32_t access(unsigned offset, bool write, uint32_t val)
        {
            if (offset >= RELOC && offset < RELOC + 4 * COUNTERS) {
                auto& ctr = count[(offset - RELOC) / 4];
                if (write) ctr = val;
                return ctr;
            }
            if (offset >= 0x400 && offset < 0x400 + 4 * COUNTERS) {
                auto& event = type[(offset - 0x400) / 4];
                if (write) event = val & (offset == 0x400 ? SPAN | 0xffff : 0xffff);
                return event;
            }
            switch (offset) {
            case 0xa00: if (write) smr = val; return smr;
            case 0xc00: if (write) enabled |= val; return enabled;
            case 0xc20: if (write) enabled &= ~val; return enabled;
            case 0xc40: if (write) interrupts |= val; return interrupts;
            case 0xc60: if (write) interrupts &= ~val; return interrupts;
            case RELOC + 0xc80: if (write) overflow &= ~val; return overflow;
            case RELOC + 0xcc0: if (write) overflow |= val; return overflow;
            case 0xe00: // Global StreamID filter, relocated 32-bit counters, wired IRQ.
                return (1u << 23) | (1u << 20) | (31u << 8) | (COUNTERS - 1);
            case 0xe04: if (write) running = val & 1; return running;
            case 0xe08: return 0x720ae000;
            case 0xe20: return 1u << TRANSACTION;
            case 0xe50: if (write) irq_enabled = val & 1; return irq_enabled;
            default: return 0;
            }
        }
    };

    std::array<Bank, TBUS + 1> banks {};

    void notify_irq(const Bank& bank, uint32_t old)
    {
        if ((bank.pending() & ~old) && irq.size()) {
            irq->write(true);
            irq->write(false);
        }
    }

    unsigned access(int id, tlm::tlm_generic_payload& tx)
    {
        const auto offset = tx.get_address();
        const unsigned len = tx.get_data_length();
        tx.set_dmi_allowed(false);
        if (!tx.get_data_ptr() || (len != 4 && len != 8) || offset % len || offset >= 2 * RELOC) {
            tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            return 0;
        }
        if (tx.get_byte_enable_ptr() || tx.get_streaming_width() < len) {
            tx.set_response_status(tx.get_byte_enable_ptr() ? tlm::TLM_BYTE_ENABLE_ERROR_RESPONSE :
                                                            tlm::TLM_BURST_ERROR_RESPONSE);
            return 0;
        }
        if (!tx.is_read() && !tx.is_write()) {
            tx.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
            return 0;
        }

        auto& bank = banks[id];
        const uint32_t old = bank.pending();
        const bool running = bank.running;
        for (unsigned i = 0; i < len; i += 4) {
            uint32_t value = 0;
            if (tx.is_write()) std::memcpy(&value, tx.get_data_ptr() + i, 4);
            value = bank.access(offset + i, tx.is_write(), value);
            if (tx.is_read()) std::memcpy(tx.get_data_ptr() + i, &value, 4);
        }
        if (!running && bank.running) {
            // Revoke existing direct mappings before the first counted transfer.
            for (unsigned i = 0; i < TBUS; ++i)
                if (!id || id == i + 1) invalidate(i, 0, UINT64_MAX);
        }
        notify_irq(bank, old);
        tx.set_response_status(tlm::TLM_OK_RESPONSE);
        return len;
    }

    void mmio(int id, tlm::tlm_generic_payload& tx, sc_core::sc_time&) { access(id, tx); }

    void dma(int port, tlm::tlm_generic_payload& tx, sc_core::sc_time& delay)
    {
        const auto* context = tx.get_extension<RequestContextTlmExtension>();
        const uint32_t sid = context && context->get_context().requester_valid ?
            context->get_context().requester_id : uint32_t(port) << 5;
        // The shared TCU sees one request per TBU transfer in this functional model.
        if (tx.is_read() || tx.is_write()) {
            for (auto id : {0, port + 1}) {
                auto& bank = banks[id];
                const uint32_t old = bank.pending();
                bank.transaction(sid);
                notify_irq(bank, old);
            }
        }
        downstream[port]->b_transport(tx, delay);
        if (banks[0].running || banks[port + 1].running) tx.set_dmi_allowed(false);
    }

    unsigned debug(int port, tlm::tlm_generic_payload& tx)
    {
        return downstream[port]->transport_dbg(tx);
    }

    bool dmi(int port, tlm::tlm_generic_payload& tx, tlm::tlm_dmi& region)
    {
        if (banks[0].running || banks[port + 1].running) {
            region.allow_none();
            return false;
        }
        return downstream[port]->get_direct_mem_ptr(tx, region);
    }

    void invalidate(int port, sc_dt::uint64 start, sc_dt::uint64 end)
    {
        if (upstream[port].size()) upstream[port]->invalidate_direct_mem_ptr(start, end);
    }

public:
    using Target = tlm_utils::simple_target_socket_tagged_b<
        mmu720ae_pmcg, DEFAULT_TLM_BUSWIDTH, tlm::tlm_base_protocol_types, sc_core::SC_ZERO_OR_MORE_BOUND>;
    using Initiator = tlm_utils::simple_initiator_socket_tagged_b<
        mmu720ae_pmcg, DEFAULT_TLM_BUSWIDTH, tlm::tlm_base_protocol_types, sc_core::SC_ZERO_OR_MORE_BOUND>;

    sc_core::sc_vector<Target> regs {"regs", TBUS + 1}, upstream {"upstream", TBUS};
    sc_core::sc_vector<Initiator> downstream {"downstream", TBUS};
    InitiatorSignalSocket<bool> irq {"irq"};
    TargetSignalSocket<bool> reset {"reset"};

    explicit mmu720ae_pmcg(sc_core::sc_module_name name) : sc_core::sc_module(name)
    {
        for (unsigned i = 0; i < regs.size(); ++i) {
            regs[i].register_b_transport(this, &mmu720ae_pmcg::mmio, i);
            regs[i].register_transport_dbg(this, &mmu720ae_pmcg::access, i);
        }
        for (unsigned i = 0; i < TBUS; ++i) {
            upstream[i].register_b_transport(this, &mmu720ae_pmcg::dma, i);
            upstream[i].register_transport_dbg(this, &mmu720ae_pmcg::debug, i);
            upstream[i].register_get_direct_mem_ptr(this, &mmu720ae_pmcg::dmi, i);
            downstream[i].register_invalidate_direct_mem_ptr(this, &mmu720ae_pmcg::invalidate, i);
        }
        reset.register_value_changed_cb([this](bool level) {
            if (level) banks = {};
        });
    }
};
