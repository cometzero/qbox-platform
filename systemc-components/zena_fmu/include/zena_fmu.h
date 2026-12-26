/*
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <cci_configuration>
#include <module_factory_registery.h>
#include <ports/initiator-signal-socket.h>
#include <ports/target-signal-socket.h>
#include <systemc>
#include <tlm>
#include <tlm-extensions/request-context.h>
#include <tlm_sockets_buswidth.h>
#include <tlm_utils/simple_target_socket.h>
#include <tlm_utils/multi_passthrough_target_socket.h>

class zena_fmu : public sc_core::sc_module
{
    static constexpr unsigned int MAX_BANKS = 8;
    static constexpr unsigned int MAX_RECORDS = 384;
    static constexpr uint32_t BANK_BYTES = 0x10000;
    static constexpr uint32_t RECORD_STRIDE = 0x40;
    static constexpr uint32_t RECORD_SPACE_BYTES = 0x6000;
    static constexpr uint32_t ERR_FR_OFFSET = 0x0000;
    static constexpr uint32_t ERR_CTLR_OFFSET = 0x0008;
    static constexpr uint32_t ERR_STATUS_OFFSET = 0x0010;
    static constexpr uint32_t ERR_IMPDEF_BASE = 0x8000;
    static constexpr uint32_t ERR_IMPDEF_STRIDE = 0x8;
    static constexpr uint32_t SYS_KEY = 0x8bfc;
    static constexpr uint32_t ERRGSR_LOW_BASE = 0xe000;
    static constexpr uint32_t ERRGSR_HIGH_BASE = 0xe004;
    static constexpr uint32_t ERRGSR_STRIDE = 0x8;
    static constexpr uint32_t PIDR4 = 0xffd0;
    static constexpr uint32_t PIDR0 = 0xffe0;
    static constexpr uint32_t PIDR1 = 0xffe4;
    static constexpr uint32_t PIDR2 = 0xffe8;
    static constexpr uint32_t PIDR3 = 0xffec;
    static constexpr uint32_t CIDR0 = 0xfff0;
    static constexpr uint32_t CIDR1 = 0xfff4;
    static constexpr uint32_t CIDR2 = 0xfff8;
    static constexpr uint32_t CIDR3 = 0xfffc;

    static constexpr uint32_t SYS_KEY_VALUE = 0xbe;
    static constexpr uint32_t CTLR_ED = 1u << 0;
    static constexpr uint32_t CTLR_FI = 1u << 3;
    static constexpr uint32_t CTLR_UE = 1u << 4;
    static constexpr uint32_t CTLR_CFI = 1u << 8;
    static constexpr uint32_t CTLR_CI = 1u << 13;
    static constexpr uint32_t CTLR_RW_MASK = CTLR_ED | CTLR_FI | CTLR_UE | CTLR_CFI | CTLR_CI;

    static constexpr uint32_t STATUS_SERR_MASK = 0x000000ff;
    static constexpr uint32_t STATUS_IERR_MASK = 0x00001f00;
    static constexpr uint32_t STATUS_CI = 1u << 19;
    static constexpr uint32_t STATUS_CE_MASK = 0x03000000;
    static constexpr uint32_t STATUS_OF = 1u << 27;
    static constexpr uint32_t STATUS_UE = 1u << 29;
    static constexpr uint32_t STATUS_V = 1u << 30;
    static constexpr uint32_t STATUS_RW_WHEN_VALID_MASK = STATUS_SERR_MASK | STATUS_IERR_MASK;
    static constexpr uint32_t STATUS_W1C_MASK = STATUS_V | STATUS_UE | STATUS_OF | STATUS_CE_MASK | STATUS_CI;
    static constexpr uint32_t STATUS_IERR_APB_SW = 1u << 8;
    static constexpr uint32_t STATUS_IERR_INC_SEQ = 1u << 9;
    static constexpr uint32_t STATUS_IERR_ERR_IN = 1u << 12;
    static constexpr uint32_t STATUS_SERR_SW = 1u << 0;

    static constexpr uint32_t IMPDEF_UE = 1u << 0;
    static constexpr uint32_t IMPDEF_DE_MASK = 0x000001f0;
    static constexpr uint32_t IMPDEF_IE_MASK = 0x00003e00;
    static constexpr uint32_t IMPDEF_IC_MASK = 0x0000000c;
    static constexpr uint32_t IMPDEF_COUNT_MASK = 0x00ff0000;
    static constexpr unsigned int IMPDEF_COUNT_SHIFT = 16;
    static constexpr uint32_t IMPDEF_THRESHOLD_MASK = 0xff000000;
    static constexpr unsigned int IMPDEF_THRESHOLD_SHIFT = 24;

    struct Bank {
        std::array<uint32_t, MAX_RECORDS> ctlr {};
        std::array<uint32_t, MAX_RECORDS> status {};
        std::array<uint32_t, MAX_RECORDS> impdef {};
        std::array<bool, MAX_RECORDS> critical {};
        std::array<bool, MAX_RECORDS> corrected {};
        std::array<uint32_t, MAX_RECORDS> level_flags {};
        std::array<bool, MAX_RECORDS> detected_level {};
        std::array<bool, MAX_RECORDS> summary_level {};
        bool unlocked = false;
    };

    struct ObservedEvent {
        unsigned int sequence;
        std::string phase;
        bool asserted;
    };

    std::array<Bank, MAX_BANKS> m_banks {};
    // A pin can have several functional producers. One producer's deassertion
    // must not remove another producer's asserted level.
    std::map<std::pair<int, uint64_t>, bool> m_device_levels;
    std::vector<ObservedEvent> m_observed_events;
    unsigned int m_trace_count = 0;
    unsigned int m_event_sequence = 0;
    bool m_critical_irq = false;
    bool m_non_critical_irq = false;
    bool m_critical_ssu = false;
    bool m_fault_input_level = false;
    bool m_external_fault_pending = false;

    static std::string json_escape(const std::string& value)
    {
        std::string escaped;
        escaped.reserve(value.size());
        for (char character : value) {
            if (character == '\\' || character == '"') {
                escaped.push_back('\\');
            }
            escaped.push_back(character);
        }
        return escaped;
    }

    void write_event_log()
    {
        const std::string path = p_event_log.get_value();
        if (path.empty()) {
            return;
        }

        std::ofstream output(path, std::ios::out | std::ios::trunc);
        if (!output.is_open()) {
            return;
        }

        output << "{\n  \"schema_version\": 1,\n  \"events\": [\n";
        for (std::size_t index = 0; index < m_observed_events.size(); ++index) {
            const ObservedEvent& event = m_observed_events[index];
            output << "    {\"sequence\": " << event.sequence
                   << ", \"phase\": \"" << json_escape(event.phase)
                   << "\", \"source\": \""
                   << json_escape(p_fault_source.get_value())
                   << "\", \"fault_id\": \""
                   << json_escape(p_fault_id.get_value())
                   << "\", \"record\": " << p_fault_input_record.get_value()
                   << ", \"sink\": \""
                   << json_escape(p_fault_sink.get_value())
                   << "\", \"asserted\": "
                   << (event.asserted ? "true" : "false") << "}";
            if (index + 1 != m_observed_events.size()) {
                output << ',';
            }
            output << '\n';
        }
        output << "  ]\n}\n";
    }

    void append_event(const std::string& phase, bool asserted)
    {
        if (p_event_log.get_value().empty()) {
            return;
        }
        m_observed_events.push_back(
            {++m_event_sequence, phase, asserted});
        write_event_log();
    }

    unsigned int bank_count() const
    {
        return std::min<unsigned int>(p_bank_count.get_value(), MAX_BANKS);
    }

    unsigned int record_count() const
    {
        return std::min<unsigned int>(p_record_count.get_value(), MAX_RECORDS);
    }

    static bool is_aligned32(uint64_t offset)
    {
        return (offset & 0x3u) == 0;
    }

    bool decode(uint64_t offset, unsigned int& bank, uint32_t& reg) const
    {
        bank = static_cast<unsigned int>(offset / BANK_BYTES);
        reg = static_cast<uint32_t>(offset % BANK_BYTES);
        return bank < bank_count();
    }

    bool decode_record(uint32_t reg, unsigned int& index, uint32_t& field) const
    {
        if (reg >= RECORD_SPACE_BYTES) {
            return false;
        }

        index = reg / RECORD_STRIDE;
        field = reg % RECORD_STRIDE;
        return index < record_count();
    }

    bool decode_impdef(uint32_t reg, unsigned int& index) const
    {
        if (reg < ERR_IMPDEF_BASE) {
            return false;
        }

        const uint32_t rel = reg - ERR_IMPDEF_BASE;
        if ((rel % ERR_IMPDEF_STRIDE) != 0) {
            return false;
        }

        index = rel / ERR_IMPDEF_STRIDE;
        return index < record_count();
    }

    uint32_t default_impdef(unsigned int index) const
    {
        return index == (MAX_RECORDS - 1) ? 0x00000070u : 0x00000180u;
    }

    uint32_t ctlr_mask(const Bank& bank, unsigned int index) const
    {
        return CTLR_ED | CTLR_CI | (bank.critical[index] ? 0 :
            CTLR_FI | (bank.corrected[index] ? CTLR_CFI : CTLR_UE));
    }

    uint32_t cause_mask(unsigned int index) const
    {
        return index == MAX_RECORDS - 1 ? 0x700u : 0x1800u;
    }

    uint32_t stored_mask(const Bank& bank, unsigned int index) const
    {
        return default_impdef(index) |
            (bank.critical[index] ? 0 : 0xffff0001u);
    }

    uint32_t features(const Bank& bank, unsigned int index) const
    {
        return 0x00800002u | (bank.critical[index] ? 0 :
            0x80u | (bank.corrected[index] ? 0x800u : 0x200u));
    }

    void parse_profile(const std::string& text, bool corrected)
    {
        std::istringstream input(text);
        std::string entry;
        std::array<std::array<bool, MAX_RECORDS>, MAX_BANKS> seen {};
        while (std::getline(input, entry, ',')) {
            unsigned int bank = 0, record = 0;
            char colon = 0, extra = 0;
            std::istringstream item(entry);
            if (!(item >> bank >> colon >> record) || colon != ':' ||
                (item >> extra) || bank >= bank_count() ||
                record >= record_count() || record == MAX_RECORDS - 1 ||
                seen[bank][record] || (corrected && m_banks[bank].critical[record])) {
                SC_REPORT_FATAL(name(), "Invalid or conflicting FMU input profile (bank:record)");
                return;
            }
            seen[bank][record] = true;
            if (corrected) m_banks[bank].corrected[record] = true;
            else m_banks[bank].critical[record] = true;
        }
        if (!text.empty() && text.back() == ',')
            SC_REPORT_FATAL(name(), "Trailing delimiter in FMU input profile");
    }

    // System FMU ERRIMPDEF.DE[8:4] maps to STATUS.IERR[12:8].
    // Physical ECC/parity checking is outside this functional pin/CSR model.
    void record_error(Bank& bank, unsigned int index, uint32_t causes,
                      bool new_event = true)
    {
        if (!(bank.ctlr[index] & CTLR_ED)) return;
        causes &= cause_mask(index) & (bank.impdef[index] << 4);
        if (!causes) return;
        bool critical = bank.critical[index];
        if (!critical) {
            auto& impdef = bank.impdef[index];
            const uint32_t count = (impdef >> 16) & 0xff;
            const uint32_t threshold = impdef >> 24;
            critical = (impdef & IMPDEF_UE) && count >= threshold;
            if (new_event) impdef = (impdef & ~IMPDEF_COUNT_MASK) |
                (std::min(count + 1, 255u) << 16);
        }
        const uint32_t old = bank.status[index];
        // Internal errors have one syndrome record. Retain the first syndrome
        // and report loss of a subsequent error through OF, as specified.
        if (index == MAX_RECORDS - 1 && (old & STATUS_V)) {
            bank.status[index] |= STATUS_OF;
        } else {
            bank.status[index] = (old & STATUS_V ? old : 0) |
                STATUS_V | causes | STATUS_SERR_SW;
        }
        bank.status[index] |= critical ? STATUS_CI :
            bank.corrected[index] ? (2u << 24) : STATUS_UE;
    }

    bool require_unlock(Bank& bank)
    {
        if (!p_enforce_sys_key.get_value()) {
            return true;
        }

        if (bank.unlocked) {
            bank.unlocked = false;
            return true;
        }

        set_sequence_error(bank);
        return false;
    }

    void set_internal_error(Bank& bank, uint32_t cause)
    {
        if (record_count() == MAX_RECORDS) record_error(bank, MAX_RECORDS - 1, cause);
        update_irqs();
    }

    void set_sequence_error(Bank& bank)
    {
        set_internal_error(bank, STATUS_IERR_INC_SEQ);
    }

    void set_external_fault()
    {
        const unsigned int index = p_fault_input_record.get_value();
        if (!p_fault_input_enabled.get_value() || bank_count() == 0 ||
            index >= record_count()) {
            return;
        }

        append_event("source", true);
        m_external_fault_pending = true;
        const bool critical = m_banks[0].critical[index];
        record_error(m_banks[0], index, STATUS_IERR_ERR_IN);
        update_irqs();
        append_event("record", true);
        append_event("sink_assert", critical ? m_critical_irq
                                               : m_non_critical_irq);
    }

    void fault_input_changed(bool value)
    {
        if (value == m_fault_input_level) {
            return;
        }
        m_fault_input_level = value;
        if (value) {
            set_external_fault();
        }
    }

    void clear_record_status(Bank& bank, unsigned int index, uint32_t value)
    {
        const bool observed_clear =
            m_external_fault_pending && &bank == &m_banks[0] &&
            index == p_fault_input_record.get_value() &&
            (bank.status[index] & STATUS_V) != 0 &&
            (value & STATUS_V) != 0;
        if (observed_clear) {
            append_event("clear", false);
        }

        uint32_t status = bank.status[index];
        if (status & STATUS_V) status &= ~(value & STATUS_W1C_MASK);

        if (bank.status[index] & STATUS_V) {
            status = (status & ~STATUS_RW_WHEN_VALID_MASK) |
                     (value & (STATUS_SERR_MASK | cause_mask(index)));
        }

        bank.status[index] = status;
        update_irqs();

        if (observed_clear && (status & STATUS_V) == 0) {
            const bool critical = m_banks[0].critical[index];
            append_event("sink_deassert",
                         critical ? m_critical_irq : m_non_critical_irq);
            append_event("recovery", true);
            m_external_fault_pending = false;
        }
    }

    void write_ctlr(Bank& bank, unsigned int index, uint32_t value)
    {
        bank.ctlr[index] = value & ctlr_mask(bank, index);
        update_irqs();
    }

    void write_impdef(Bank& bank, unsigned int index, uint32_t value)
    {
        bank.impdef[index] = value & stored_mask(bank, index);
        // IE and IC are source-side pulses, not writes to the RAS status
        // register (Zena CSS guide Table 9-883). Our injected pulse completes
        // within this transaction: no persistent injected pin remains for IC
        // to clear. In particular, IC must neither acknowledge the latched
        // STATUS nor clear a hardware producer's level. STATUS is W1C; a held
        // hardware input re-latches it through refresh_levels().
        const uint32_t causes = (value >> 1) & cause_mask(index);
        if (causes) {
            record_error(bank, index, causes);
        }
        update_irqs();
    }

    uint32_t group_status_word(const Bank& bank, unsigned int group, bool high) const
    {
        const unsigned int base = group * 64 + (high ? 32 : 0);
        uint32_t value = 0;

        for (unsigned int i = 0; i < 32; ++i) {
            const unsigned int rec = base + i;
            if (rec >= record_count()) {
                break;
            }
            if ((bank.status[rec] & STATUS_V) != 0) {
                value |= 1u << i;
            }
        }

        return value;
    }

    uint32_t pidcid_value(uint32_t reg) const
    {
        switch (reg) {
        case PIDR4:
            return p_pidr4.get_value();
        case PIDR0:
            return p_pidr0.get_value();
        case PIDR1:
            return p_pidr1.get_value();
        case PIDR2:
            return p_pidr2.get_value();
        case PIDR3:
            return p_pidr3.get_value();
        case CIDR0:
            return p_cidr0.get_value();
        case CIDR1:
            return p_cidr1.get_value();
        case CIDR2:
            return p_cidr2.get_value();
        case CIDR3:
            return p_cidr3.get_value();
        default:
            return 0;
        }
    }

    uint32_t read32(uint64_t offset)
    {
        unsigned int bank_index = 0;
        uint32_t reg = 0;
        if (!decode(offset, bank_index, reg)) {
            return 0;
        }

        Bank& bank = m_banks[bank_index];
        unsigned int index = 0;
        uint32_t field = 0;

        if (decode_record(reg, index, field)) {
            switch (field) {
            case ERR_FR_OFFSET:
                return features(bank, index);
            case ERR_CTLR_OFFSET:
                return bank.ctlr[index];
            case ERR_STATUS_OFFSET:
                return bank.status[index];
            default:
                return 0;
            }
        }

        if (decode_impdef(reg, index)) {
            return bank.impdef[index];
        }

        if (reg == SYS_KEY) {
            return bank.unlocked ? SYS_KEY_VALUE : 0;
        }

        if (reg >= ERRGSR_LOW_BASE &&
            reg < ERRGSR_LOW_BASE + 6 * ERRGSR_STRIDE) {
            const uint32_t rel = reg - ERRGSR_LOW_BASE;
            if ((rel % ERRGSR_STRIDE) == 0) {
                return group_status_word(bank, rel / ERRGSR_STRIDE, false);
            }
        }

        if (reg >= ERRGSR_HIGH_BASE &&
            reg < ERRGSR_HIGH_BASE + 6 * ERRGSR_STRIDE) {
            const uint32_t rel = reg - ERRGSR_HIGH_BASE;
            if ((rel % ERRGSR_STRIDE) == 0) {
                return group_status_word(bank, rel / ERRGSR_STRIDE, true);
            }
        }

        return pidcid_value(reg);
    }

    void write32(uint64_t offset, uint32_t value)
    {
        unsigned int bank_index = 0;
        uint32_t reg = 0;
        if (!decode(offset, bank_index, reg)) {
            return;
        }

        Bank& bank = m_banks[bank_index];
        unsigned int index = 0;
        uint32_t field = 0;

        if (reg == SYS_KEY) {
            bank.unlocked = (value == SYS_KEY_VALUE);
            if (!bank.unlocked) {
                set_sequence_error(bank);
            }
            return;
        }

        if (decode_record(reg, index, field)) {
            if (!require_unlock(bank)) {
                return;
            }

            switch (field) {
            case ERR_CTLR_OFFSET:
                write_ctlr(bank, index, value);
                break;
            case ERR_STATUS_OFFSET:
                clear_record_status(bank, index, value);
                break;
            default:
                break;
            }
            return;
        }

        if (decode_impdef(reg, index)) {
            if (!require_unlock(bank)) {
                return;
            }
            write_impdef(bank, index, value);
            return;
        }

        require_unlock(bank);
    }

    bool access(tlm::tlm_generic_payload& trans, bool debug)
    {
        const uint64_t offset = trans.get_address();
        const unsigned int len = trans.get_data_length();
        uint8_t* data = trans.get_data_ptr();

        trans.set_dmi_allowed(false);
        if (data == nullptr || offset >= static_cast<uint64_t>(bank_count()) * BANK_BYTES) {
            trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            return false;
        }
        Bank& bank = m_banks[offset / BANK_BYTES];
        RequestContextTlmExtension* context = nullptr;
        trans.get_extension(context);
        const bool non_secure = context && context->get_context().secure_valid &&
            !context->get_context().secure;
        bool full_strobes = true;
        if (trans.get_byte_enable_ptr()) {
            full_strobes = trans.get_byte_enable_length() != 0;
            for (unsigned int i = 0; full_strobes && i < len; ++i)
                full_strobes = trans.get_byte_enable_ptr()[i % trans.get_byte_enable_length()] == 0xff;
        }
        if (len != 4 || !is_aligned32(offset) || trans.get_streaming_width() < 4 ||
            !full_strobes || non_secure) {
            if (trans.is_write()) bank.unlocked = false;
            set_internal_error(bank, STATUS_IERR_APB_SW);
            if (trans.is_read()) std::memset(data, 0, len);
            trans.set_response_status(tlm::TLM_GENERIC_ERROR_RESPONSE);
            return false;
        }
        if (trans.is_read()) {
            const uint32_t value = read32(offset);
            std::memcpy(data, &value, sizeof(value));
        } else if (trans.is_write()) {
            uint32_t value;
            std::memcpy(&value, data, sizeof(value));
            write32(offset, value);
        } else {
            trans.set_response_status(tlm::TLM_COMMAND_ERROR_RESPONSE);
            return false;
        }

        trace_access(trans, offset, len, debug);
        trans.set_response_status(tlm::TLM_OK_RESPONSE);
        return true;
    }

    void trace_access(tlm::tlm_generic_payload& trans, uint64_t offset,
                      unsigned int len, bool debug)
    {
        if (!p_trace.get_value() || m_trace_count >= p_trace_limit.get_value()) {
            return;
        }

        uint32_t value = 0;
        if (len <= sizeof(value)) {
            std::memcpy(&value, trans.get_data_ptr(), len);
        }

        ++m_trace_count;
        std::cerr << name() << " "
                  << (debug ? "dbg_" : "")
                  << (trans.get_command() == tlm::TLM_READ_COMMAND ? "read" : "write")
                  << " offset=0x" << std::hex << offset
                  << " len=0x" << len
                  << " value=0x" << value
                  << std::dec << std::endl;
    }

    void reset_registers()
    {
        for (auto& bank : m_banks) {
            bank = Bank {};
        }
        // Legacy low-64 root mask remains a default; explicit pin profiles
        // supply the actual class of configured bank/record routes.
        for (unsigned int i = 0; i < std::min(record_count(), 64u); ++i)
            m_banks[0].critical[i] = (p_critical_mask.get_value() >> i) & 1;
        parse_profile(p_critical_records.get_value(), false);
        parse_profile(p_corrected_records.get_value(), true);
        for (auto& bank : m_banks) {
            for (unsigned int i = 0; i < MAX_RECORDS; ++i) {
                bank.ctlr[i] = p_default_ctlr.get_value() & ctlr_mask(bank, i);
                bank.impdef[i] = default_impdef(i);
            }
        }
        m_critical_irq = false;
        m_non_critical_irq = false;
        m_critical_ssu = false;
        m_fault_input_level = false;
        m_external_fault_pending = false;
        m_observed_events.clear();
        m_event_sequence = 0;
    }

    bool critical_output(const Bank& bank, unsigned int index) const
    {
        return (bank.status[index] & STATUS_V) && (bank.status[index] & STATUS_CI) &&
            (bank.ctlr[index] & CTLR_CI);
    }

    bool non_critical_output(const Bank& bank, unsigned int index) const
    {
        const uint32_t status = bank.status[index], ctlr = bank.ctlr[index];
        return (status & STATUS_V) && !(status & STATUS_CI) && (ctlr & CTLR_FI) &&
            (((status & STATUS_UE) && (ctlr & CTLR_UE)) ||
             ((status & STATUS_CE_MASK) && (ctlr & CTLR_CFI)));
    }

    void refresh_levels(unsigned int bank_index)
    {
        auto& bank = m_banks[bank_index];
        std::array<bool, MAX_RECORDS> levels = bank.summary_level;
        // SI GICT pins are distinct from the GIC leaf FMU outputs (203/204).
        if (bank_index == 4) {
            levels[201] = gic_fhi.read();
            levels[202] = gic_eri.read();
        }
        for (const auto& source : m_device_levels) {
            if (source.first.second / BANK_BYTES == bank_index)
                levels[(source.first.second % BANK_BYTES) / RECORD_STRIDE] =
                    levels[(source.first.second % BANK_BYTES) / RECORD_STRIDE] || source.second;
        }
        for (unsigned int index = 0; index < record_count(); ++index) {
            const bool detected = levels[index] && (bank.ctlr[index] & CTLR_ED) &&
                (bank.impdef[index] & (1u << 8));
            if (detected) {
                // A held pin re-latches after ACK, but does not create a new
                // event/counter increment on each unrelated MMIO transaction.
                if (!bank.detected_level[index]) {
                    record_error(bank, index, STATUS_IERR_ERR_IN);
                    bank.level_flags[index] = bank.status[index] &
                        (STATUS_CI | STATUS_UE | STATUS_CE_MASK);
                } else if (!(bank.status[index] & STATUS_V)) {
                    bank.status[index] = STATUS_V | STATUS_IERR_ERR_IN |
                        STATUS_SERR_SW | bank.level_flags[index];
                } else bank.status[index] |= STATUS_IERR_ERR_IN;
            }
            bank.detected_level[index] = detected;
        }
    }

    void latch_child_fault_summaries()
    {
        auto& root = m_banks[0];
        root.summary_level.fill(false);
        for (unsigned int bank_index = 1; bank_index < bank_count(); ++bank_index) {
            refresh_levels(bank_index);
            bool critical = false, non_critical = false;
            for (unsigned int index = 0; index < record_count(); ++index) {
                critical |= critical_output(m_banks[bank_index], index);
                non_critical |= non_critical_output(m_banks[bank_index], index);
            }
            const unsigned int record = (bank_index - 1) * 2;
            if (record < record_count()) root.summary_level[record] = critical;
            if (record + 1 < record_count()) root.summary_level[record + 1] = non_critical;
        }
        refresh_levels(0);
    }

    void device_fault_transport(int source, tlm::tlm_generic_payload& trans,
                                sc_core::sc_time& delay)
    {
        (void)delay;
        trans.set_dmi_allowed(false);
        const uint64_t address = trans.get_address();
        const unsigned int bank = address / BANK_BYTES;
        const unsigned int record = (address % BANK_BYTES) / RECORD_STRIDE;
        if (!trans.is_write() || !trans.get_data_ptr() ||
            trans.get_data_length() != 4 || trans.get_streaming_width() < 4 ||
            trans.get_byte_enable_ptr() || bank >= bank_count() ||
            record >= record_count() || address % RECORD_STRIDE != 0) {
            trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            return;
        }
        uint32_t value;
        std::memcpy(&value, trans.get_data_ptr(), sizeof(value));
        // The critical bit checks the wiring contract, it cannot dynamically
        // change the hardware pin's FR/CTLR class. Reject without side effects.
        if ((value & ~3u) || record == MAX_RECORDS - 1 ||
            (bool(value & 2) != m_banks[bank].critical[record])) {
            trans.set_response_status(tlm::TLM_GENERIC_ERROR_RESPONSE);
            return;
        }
        m_device_levels[{source, address}] = value & 1;
        update_irqs();
        trans.set_response_status(tlm::TLM_OK_RESPONSE);
    }

    void update_irqs()
    {
        bool critical = false, non_critical = false;
        latch_child_fault_summaries();
        const Bank& root = m_banks[0];
        for (unsigned int index = 0; index < record_count(); ++index) {
            critical |= critical_output(root, index);
            non_critical |= non_critical_output(root, index);
        }
        // Cfg2 reports SI GICT ERI via FHI to CL0 but raises ERRC at the SSU.
        const bool ssu = critical || (non_critical && non_critical_output(m_banks[4], 202));
        if (critical != m_critical_irq || non_critical != m_non_critical_irq ||
            ssu != m_critical_ssu) {
            m_critical_ssu = ssu;
            m_critical_irq = critical;
            m_non_critical_irq = non_critical;
            emit_irqs();
        }
    }

    void emit_irqs()
    {
        if (critical_irq.size() != 0) {
            critical_irq->write(m_critical_irq);
        }
        if (critical_ssu.size() != 0) {
            critical_ssu->write(m_critical_ssu);
        }
        if (non_critical_irq.size() != 0) {
            non_critical_irq->write(m_non_critical_irq);
        }
        if (non_critical_ssu.size() != 0) {
            non_critical_ssu->write(m_non_critical_irq);
        }
    }

public:
    cci::cci_param<bool> p_trace;
    cci::cci_param<unsigned int> p_trace_limit;
    cci::cci_param<bool> p_enforce_sys_key;
    cci::cci_param<bool> p_fault_input_enabled;
    cci::cci_param<unsigned int> p_fault_input_record;
    cci::cci_param<std::string> p_fault_source;
    cci::cci_param<std::string> p_fault_id;
    cci::cci_param<std::string> p_fault_sink;
    cci::cci_param<std::string> p_event_log;
    cci::cci_param<unsigned int> p_bank_count;
    cci::cci_param<unsigned int> p_record_count;
    cci::cci_param<std::string> p_critical_records;
    cci::cci_param<std::string> p_corrected_records;
    cci::cci_param<uint64_t> p_critical_mask;
    cci::cci_param<uint64_t> p_non_critical_mask;
    cci::cci_param<uint32_t> p_default_ctlr;
    cci::cci_param<uint32_t> p_pidr4;
    cci::cci_param<uint32_t> p_pidr0;
    cci::cci_param<uint32_t> p_pidr1;
    cci::cci_param<uint32_t> p_pidr2;
    cci::cci_param<uint32_t> p_pidr3;
    cci::cci_param<uint32_t> p_cidr0;
    cci::cci_param<uint32_t> p_cidr1;
    cci::cci_param<uint32_t> p_cidr2;
    cci::cci_param<uint32_t> p_cidr3;

    tlm_utils::simple_target_socket_optional<zena_fmu, DEFAULT_TLM_BUSWIDTH>
        target_socket;
    tlm_utils::multi_passthrough_target_socket_optional<zena_fmu,
        DEFAULT_TLM_BUSWIDTH> device_fault_socket;
    TargetSignalSocket<bool> reset_in;
    InitiatorSignalSocket<bool> critical_irq;
    InitiatorSignalSocket<bool> non_critical_irq;
    InitiatorSignalSocket<bool> critical_ssu;
    InitiatorSignalSocket<bool> non_critical_ssu;
    TargetSignalSocket<bool> fault_in;
    TargetSignalSocket<bool> gic_fhi {"gic_fhi"};
    TargetSignalSocket<bool> gic_eri {"gic_eri"};

    explicit zena_fmu(sc_core::sc_module_name name)
        : sc_core::sc_module(name)
        , p_trace("trace", false)
        , p_trace_limit("trace_limit", 64)
        , p_enforce_sys_key("enforce_sys_key", true)
        , p_fault_input_enabled("fault_input_enabled", false)
        , p_fault_input_record("fault_input_record", 0)
        , p_fault_source("fault_source", "")
        , p_fault_id("fault_id", "")
        , p_fault_sink("fault_sink", "")
        , p_event_log("event_log", "")
        , p_bank_count("bank_count", 5)
        , p_record_count("record_count", MAX_RECORDS)
        , p_critical_records("critical_records", "")
        , p_corrected_records("corrected_records", "")
        , p_critical_mask("critical_mask", 0x1ull)
        , p_non_critical_mask("non_critical_mask", ~0x1ull)
        , p_default_ctlr("default_ctlr", CTLR_ED | CTLR_FI | CTLR_UE | CTLR_CFI | CTLR_CI)
        , p_pidr4("pidr4", 0x00000004)
        , p_pidr0("pidr0", 0x000000d0)
        , p_pidr1("pidr1", 0x000000b3)
        , p_pidr2("pidr2", 0x0000000b)
        , p_pidr3("pidr3", 0x00000000)
        , p_cidr0("cidr0", 0x0000000d)
        , p_cidr1("cidr1", 0x000000f0)
        , p_cidr2("cidr2", 0x00000005)
        , p_cidr3("cidr3", 0x000000b1)
        , target_socket("target_socket")
        , device_fault_socket("device_fault_socket")
        , reset_in("reset_in")
        , critical_irq("critical_irq")
        , non_critical_irq("non_critical_irq")
        , critical_ssu("critical_ssu")
        , non_critical_ssu("non_critical_ssu")
        , fault_in("fault_in")
    {
        reset_registers();
        target_socket.register_b_transport(this, &zena_fmu::b_transport);
        target_socket.register_transport_dbg(this, &zena_fmu::transport_dbg);
        device_fault_socket.register_b_transport(this, &zena_fmu::device_fault_transport);
        reset_in.register_value_changed_cb([this](bool value) {
            if (value) {
                reset_registers();
                emit_irqs();
            } else {
                update_irqs();
            }
        });
        fault_in.register_value_changed_cb(
            [this](bool value) { fault_input_changed(value); });
        gic_fhi.register_value_changed_cb([this](bool) { update_irqs(); });
        gic_eri.register_value_changed_cb([this](bool) { update_irqs(); });
    }

    void before_end_of_elaboration() override
    {
        reset_registers();
    }

    void b_transport(tlm::tlm_generic_payload& trans, sc_core::sc_time& delay)
    {
        (void)delay;
        trans.set_dmi_allowed(false);
        access(trans, false);
    }

    unsigned int transport_dbg(tlm::tlm_generic_payload& trans)
    {
        return access(trans, true) ? trans.get_data_length() : 0;
    }
};

extern "C" void module_register();
