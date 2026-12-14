/*
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <random>
#include <vector>

#include <async_event.h>
#include <cci_configuration>
#include <module_factory_registery.h>
#include <ports/initiator-signal-socket.h>
#include <ports/target-signal-socket.h>
#include <systemc>
#include <tlm>
#include <tlm_sockets_buswidth.h>
#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/simple_target_socket.h>

class host_smcf_mgi : public sc_core::sc_module
{
    static constexpr uint64_t REG_BYTES = 0x10000;

    static constexpr uint32_t GRP_ID = 0x000;
    static constexpr uint32_t DATA_INFO = 0x008;
    static constexpr uint32_t FEAT0 = 0x010;
    static constexpr uint32_t FEAT1 = 0x018;
    static constexpr uint32_t SMP_EN = 0x030;
    static constexpr uint32_t SMP_CFG = 0x038;
    static constexpr uint32_t SMP_PER = 0x040;
    static constexpr uint32_t SMP_DLY = 0x048;
    static constexpr uint32_t MON_REQ = 0x060;
    static constexpr uint32_t MON_STAT = 0x070;
    static constexpr uint32_t MODE_REQ0 = 0x090;
    static constexpr uint32_t MODE_REQ1 = 0x098;
    static constexpr uint32_t MODE_REQ2 = 0x0a0;
    static constexpr uint32_t MODE_REQ3 = 0x0a8;
    static constexpr uint32_t MODE_STAT0 = 0x0c0;
    static constexpr uint32_t MODE_STAT1 = 0x0c8;
    static constexpr uint32_t MODE_STAT2 = 0x0d0;
    static constexpr uint32_t MODE_STAT3 = 0x0d8;
    static constexpr uint32_t IRQ_STAT = 0x100;
    static constexpr uint32_t IRQ_MASK = 0x110;
    static constexpr uint32_t WREN = 0x160;
    static constexpr uint32_t WRCFG = 0x168;
    static constexpr uint32_t WADDR = 0x170;
    static constexpr uint32_t DATA = 0x700;
    static constexpr uint32_t SMPID_START = 0xf40;
    static constexpr uint32_t SMPID_END = 0xf48;
    static constexpr uint32_t ERR_CODE = 0x150;
    static constexpr uint32_t DVLD = 0xf00;
    static constexpr uint32_t IIDR = 0xfc0;
    static constexpr uint32_t AIDR = 0xfc8;

    static constexpr uint32_t FEAT0_DMA_IF = (1u << 28);
    static constexpr uint32_t FEAT0_PER_TIMER = (1u << 31);
    static constexpr uint32_t SMP_EN_ENABLE = (1u << 0);

    std::array<uint8_t, REG_BYTES> m_regs{};
    static constexpr uint32_t IRQ_SAMPLE = 1u << 0;
    static constexpr uint32_t IRQ_MONITOR = 1u << 1;
    static constexpr uint32_t IRQ_MODE = 1u << 2;
    static constexpr uint32_t IRQ_ERROR = 1u << 4;
    static constexpr uint32_t IRQ_WRITE = 1u << 8;
    static constexpr uint32_t SUPPORTED_IRQS =
        IRQ_SAMPLE | IRQ_MONITOR | IRQ_MODE | IRQ_ERROR | IRQ_WRITE;

    unsigned int m_trace_count = 0;
    gs::async_event m_sampling_changed{false};
    gs::async_event m_irq_changed{false};
    std::mutex m_mutex;
    std::mt19937 m_sample_source;
    uint64_t m_generation = 0;

    static bool is_supported_length(unsigned int len)
    {
        return len == 1 || len == 2 || len == 4 || len == 8;
    }

    uint32_t load32(uint32_t offset) const
    {
        return uint32_t(m_regs[offset]) | (uint32_t(m_regs[offset + 1]) << 8) |
               (uint32_t(m_regs[offset + 2]) << 16) | (uint32_t(m_regs[offset + 3]) << 24);
    }

    void store32(uint32_t offset, uint32_t value)
    {
        for (unsigned int i = 0; i < sizeof(value); ++i)
            m_regs[offset + i] = static_cast<uint8_t>(value >> (8 * i));
    }

    uint32_t monitor_mask() const
    {
        const auto count = p_monitor_count.get_value();
        if (count >= 32)
            return UINT32_MAX;
        return (1u << count) - 1u;
    }

    uint32_t make_grp_id() const
    {
        const auto count = p_monitor_count.get_value();
        const auto encoded_count = count == 0 ? 0 : count - 1;
        return (p_group_id.get_value() & 0x7ffu) |
            ((encoded_count & 0x1fu) << 16);
    }

    uint32_t make_data_info() const
    {
        const auto data_values = p_data_values_per_monitor.get_value();
        const auto data_width = p_data_width_bits.get_value();
        const auto encoded_values = data_values == 0 ? 0 : data_values - 1;
        const auto encoded_width = data_width == 0 ? 0 : data_width - 1;
        return (encoded_values & 0xffffu) | ((encoded_width & 0x3fu) << 22) |
            (p_packed ? 1u << 20 : 0u);
    }

    uint32_t make_feat0() const
    {
        uint32_t value = 0;
        if (p_dma_supported.get_value())
            value |= FEAT0_DMA_IF;
        if (p_periodic_timer_supported.get_value())
            value |= FEAT0_PER_TIMER;
        return value;
    }

    uint32_t make_feat1() const
    {
        const auto mode_registers = p_mode_registers.get_value();
        const auto mode_bits = p_mode_bits.get_value();
        const auto encoded_registers =
            mode_registers == 0 ? 0 : mode_registers - 1;
        const auto encoded_bits = mode_bits == 0 ? 0 : mode_bits - 1;
        return (encoded_registers & 0x7u) | ((encoded_bits & 0x1fu) << 8) |
            ((p_sample_delay_bits.get_value() & 0x3fu) << 16);
    }

    void reset_registers()
    {
        m_regs.fill(0);
        store32(GRP_ID, make_grp_id());
        store32(DATA_INFO, make_data_info());
        store32(FEAT0, make_feat0());
        store32(FEAT1, make_feat1());
        store32(IRQ_MASK, SUPPORTED_IRQS);
        m_sample_source.seed(p_source_seed.get_value());
        store32(IIDR, p_iidr.get_value());
        store32(AIDR, p_aidr.get_value());
    }

    static bool is_read_only(uint32_t offset)
    {
        return offset == GRP_ID || offset == DATA_INFO || offset == FEAT0 ||
            offset == FEAT1 || offset == MON_STAT || offset == MODE_STAT0 ||
            offset == MODE_STAT1 || offset == MODE_STAT2 ||
            offset == MODE_STAT3 || offset == ERR_CODE || offset == DVLD ||
            offset == IIDR || offset == AIDR || offset == SMPID_START ||
            offset == SMPID_END || (offset >= DATA && offset < DVLD);
    }

    void mirror_mode_status(uint32_t offset, uint32_t value)
    {
        if (offset == MODE_REQ0)
            store32(MODE_STAT0, value);
        else if (offset == MODE_REQ1)
            store32(MODE_STAT1, value);
        else if (offset == MODE_REQ2)
            store32(MODE_STAT2, value);
        else if (offset == MODE_REQ3)
            store32(MODE_STAT3, value);
    }

    void set_irq(uint32_t bits)
    {
        store32(IRQ_STAT, load32(IRQ_STAT) | bits);
        m_irq_changed.notify(sc_core::SC_ZERO_TIME);
    }

    void drive_irq()
    {
        bool level;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            level = (load32(IRQ_STAT) & ~load32(IRQ_MASK)) != 0;
        }
        if (irq.size())
            irq->write(level);
    }

    void sample_error(uint32_t code)
    {
        const auto previous = load32(ERR_CODE);
        store32(ERR_CODE, (previous & (1u << 30)) ? previous | (1u << 31) :
                                                     (1u << 30) | code);
        set_irq(IRQ_ERROR);
    }

    // An Apollo MLI supplies twelve packed bytes. The SCP unpacks them into
    // 32-bit sample values. Configure sample_words to drive fixed raw stimuli.
    bool capture_words(std::vector<uint32_t>& frame)
    {
        const auto count = p_data_values_per_monitor.get_value();
        const auto width = p_data_width_bits.get_value();
        const auto monitors = p_monitor_count.get_value();
        if (!count || !width || width > 64 || !monitors || monitors > 32)
            return false;
        const unsigned int lanes = p_packed && width <= 16 ? (width <= 8 ? 4 : 2) : 1;
        const uint64_t stride = ((uint64_t(count) + lanes - 1) / lanes) *
                                (width > 32 ? 2 : 1);
        const auto word_count = stride * monitors;
        const auto& stimulus = p_sample_words.get_value();
        if (word_count > (DVLD - DATA) / 4 ||
            (!stimulus.empty() && stimulus.size() != word_count))
            return false;
        for (size_t i = 0; i < word_count; ++i) {
            const uint32_t word = stimulus.empty() ? m_sample_source() : stimulus[i];
            store32(DATA + 4 * i, word);
            frame.push_back(word);
        }
        return true;
    }

    bool dma_word(uint64_t address, uint32_t value)
    {
        if (!dma.size())
            return false;
        unsigned char data[4] = {static_cast<uint8_t>(value),
                                 static_cast<uint8_t>(value >> 8),
                                 static_cast<uint8_t>(value >> 16),
                                 static_cast<uint8_t>(value >> 24)};
        tlm::tlm_generic_payload tx;
        tx.set_command(tlm::TLM_WRITE_COMMAND);
        tx.set_address(address);
        tx.set_data_ptr(data);
        tx.set_data_length(sizeof(data));
        tx.set_streaming_width(sizeof(data));
        sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
        dma->b_transport(tx, delay);
        if (delay != sc_core::SC_ZERO_TIME)
            sc_core::wait(delay);
        return tx.is_response_ok();
    }

    void take_sample(uint64_t generation)
    {
        std::vector<uint32_t> frame;
        size_t end_id = 0;
        uint32_t id;
        bool write;
        uint64_t address;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (generation != m_generation)
                return;
            const uint32_t valid = load32(MON_STAT);
            if (!valid) {
                sample_error(1); // Sample on disabled monitor.
                return;
            }
            const auto format = load32(WRCFG);
            id = 0x80000000u | ((load32(SMPID_START) + 1) & 0x0fffffffu);
            if (format & (1u << 8))
                frame.push_back(make_grp_id());
            if (format & (1u << 9))
                frame.push_back(valid);
            const auto ids = (format >> 4) & 3u;
            if (ids && (format & (1u << 10))) {
                frame.push_back(id);
                if (ids == 2) {
                    end_id = frame.size();
                    frame.push_back(0);
                }
            }
            if (!capture_words(frame)) {
                sample_error(0);
                return;
            }
            store32(DVLD, valid);
            store32(SMPID_START, id);
            store32(SMPID_END, id);
            write = p_dma_supported && (load32(WREN) & 1u);
            address = load32(WADDR) | (uint64_t(load32(WADDR + 4)) << 32);
        }

        // Publish the end count after all payload words. Readers detect an
        // interrupted or incomplete transfer by comparing the two counts.
        bool complete = true;
        if (write) {
            for (size_t i = 0; complete && i < frame.size(); ++i) {
                complete = dma_word(address + 4 * i, frame[i]);
                // A reset during the annotated DMA delay invalidates this frame.
                std::lock_guard<std::mutex> lock(m_mutex);
                if (generation != m_generation)
                    return;
            }
            if (complete && end_id)
                complete = dma_word(address + 4 * end_id, id);
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        if (generation != m_generation)
            return;
        if (!complete) {
            sample_error(0);
            return;
        }
        set_irq(IRQ_SAMPLE | (write ? IRQ_WRITE : 0));
    }

    void sample_thread()
    {
        uint64_t last_generation = 0;
        sc_core::sc_time last_start = sc_core::SC_ZERO_TIME;
        for (;;) {
            uint64_t generation;
            uint32_t cycles;
            bool enabled;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                enabled = load32(SMP_EN) & SMP_EN_ENABLE;
                generation = m_generation;
                cycles = load32(generation != last_generation ? SMP_DLY : SMP_PER);
            }
            if (!enabled) {
                sc_core::wait(m_sampling_changed);
                continue;
            }
            const sc_core::sc_time duration(std::max(1u, cycles) *
                                            double(p_clock_period_ns.get_value()),
                                            sc_core::SC_NS);
            const auto now = sc_core::sc_time_stamp();
            const auto deadline = (generation == last_generation ? last_start : now) + duration;
            if (deadline > now) {
                sc_core::wait(deadline - now, m_sampling_changed);
                if (sc_core::sc_time_stamp() < deadline)
                    continue;
            }
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (generation != m_generation)
                    continue;
            }
            last_generation = generation;
            last_start = sc_core::sc_time_stamp();
            take_sample(generation);
            std::lock_guard<std::mutex> lock(m_mutex);
            if (generation == m_generation && load32(SMP_CFG) != 1)
                store32(SMP_EN, 0);
        }
    }

    void write32(uint32_t offset, uint32_t value, uint32_t mask)
    {
        if (is_read_only(offset))
            return;
        if (offset != IRQ_STAT)
            value = (load32(offset) & ~mask) | (value & mask);

        if (offset == MON_REQ) {
            const auto mask = monitor_mask();
            if (load32(MON_STAT) != (value & mask))
                set_irq(IRQ_MONITOR);
            store32(MON_REQ, value & mask);
            store32(MON_STAT, value & mask);
            return;
        }

        if (offset == SMP_EN) {
            if (load32(SMP_EN) != (value & SMP_EN_ENABLE)) {
                store32(SMP_EN, value & SMP_EN_ENABLE);
                ++m_generation;
                m_sampling_changed.notify(sc_core::SC_ZERO_TIME);
            }
            return;
        }

        if (offset == IRQ_STAT) {
            store32(IRQ_STAT, load32(IRQ_STAT) & ~value);
            if (value & IRQ_ERROR)
                store32(ERR_CODE, 0);
            m_irq_changed.notify(sc_core::SC_ZERO_TIME);
            return;
        }
        if (offset == IRQ_MASK) {
            store32(IRQ_MASK, value & SUPPORTED_IRQS);
            m_irq_changed.notify(sc_core::SC_ZERO_TIME);
            return;
        }

        store32(offset, value);
        if (offset >= MODE_REQ0 && offset <= MODE_REQ3 && !(offset & 7)) {
            mirror_mode_status(offset, value);
            set_irq(IRQ_MODE);
        }
    }

    bool access(tlm::tlm_generic_payload& trans, bool debug)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const uint64_t offset = trans.get_address();
        const unsigned int len = trans.get_data_length();
        uint8_t* data = trans.get_data_ptr();

        if (data == nullptr || !is_supported_length(len) ||
            offset > m_regs.size() - len) {
            trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            return false;
        }

        if (trans.get_byte_enable_ptr() != nullptr) {
            trans.set_response_status(tlm::TLM_BYTE_ENABLE_ERROR_RESPONSE);
            return false;
        }
        if (trans.get_streaming_width() != 0 && trans.get_streaming_width() < len) {
            trans.set_response_status(tlm::TLM_BURST_ERROR_RESPONSE);
            return false;
        }
        if (trans.get_command() == tlm::TLM_READ_COMMAND) {
            std::memcpy(data, &m_regs[offset], len);
        } else if (trans.get_command() == tlm::TLM_WRITE_COMMAND) {
            for (unsigned int i = 0; i < len;) {
                const auto address = static_cast<uint32_t>(offset + i);
                const unsigned int lane = address % 4;
                const auto bytes = std::min(4 - lane, len - i);
                uint32_t value = 0, mask = 0;
                for (unsigned int j = 0; j < bytes; ++j) {
                    const unsigned int shift = 8 * (lane + j);
                    value |= uint32_t(data[i + j]) << shift;
                    mask |= 0xffu << shift;
                }
                write32(address - lane, value, mask);
                i += bytes;
            }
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
        if (!p_trace.get_value() || m_trace_count >= p_trace_limit.get_value())
            return;

        ++m_trace_count;
        uint32_t value = 0;
        if (len <= sizeof(value))
            std::memcpy(&value, trans.get_data_ptr(), len);

        std::cerr << name() << " "
                  << (debug ? "dbg_" : "")
                  << (trans.get_command() == tlm::TLM_READ_COMMAND ? "read" :
                                                                      "write")
                  << " offset=0x" << std::hex << offset
                  << " len=0x" << len
                  << " value=0x" << value
                  << std::dec << std::endl;
    }

public:
    cci::cci_param<uint32_t> p_group_id;
    cci::cci_param<uint32_t> p_monitor_count;
    cci::cci_param<uint32_t> p_data_values_per_monitor;
    cci::cci_param<uint32_t> p_data_width_bits;
    cci::cci_param<bool> p_packed;
    cci::cci_param<uint32_t> p_source_seed;
    cci::cci_param<std::vector<uint32_t>> p_sample_words;
    cci::cci_param<uint32_t> p_clock_period_ns;
    cci::cci_param<bool> p_dma_supported;
    cci::cci_param<bool> p_periodic_timer_supported;
    cci::cci_param<uint32_t> p_mode_registers;
    cci::cci_param<uint32_t> p_mode_bits;
    cci::cci_param<uint32_t> p_sample_delay_bits;
    cci::cci_param<uint32_t> p_iidr;
    cci::cci_param<uint32_t> p_aidr;
    cci::cci_param<bool> p_trace;
    cci::cci_param<unsigned int> p_trace_limit;
    tlm_utils::simple_target_socket<host_smcf_mgi, DEFAULT_TLM_BUSWIDTH>
        target_socket;

    tlm_utils::simple_initiator_socket_optional<host_smcf_mgi, DEFAULT_TLM_BUSWIDTH> dma;
    InitiatorSignalSocket<bool> irq;
    TargetSignalSocket<bool> reset_in{"reset_in"};

    explicit host_smcf_mgi(sc_core::sc_module_name name)
        : sc_core::sc_module(name)
        , p_group_id("group_id", 0)
        , p_monitor_count("monitor_count", 1)
        , p_data_values_per_monitor("data_values_per_monitor", 12)
        , p_data_width_bits("data_width_bits", 32)
        , p_packed("packed", false)
        , p_source_seed("source_seed", 1)
        , p_sample_words("sample_words", std::vector<uint32_t>{})
        , p_clock_period_ns("clock_period_ns", 8)
        , p_dma_supported("dma_supported", true)
        , p_periodic_timer_supported("periodic_timer_supported", true)
        , p_mode_registers("mode_registers", 1)
        , p_mode_bits("mode_bits", 1)
        , p_sample_delay_bits("sample_delay_bits", 0)
        , p_iidr("iidr", 0)
        , p_aidr("aidr", 0)
        , p_trace("trace", false)
        , p_trace_limit("trace_limit", 64)
        , target_socket("target_socket")
        , dma("dma")
        , irq("irq")
    {
        SC_THREAD(sample_thread);
        SC_METHOD(drive_irq);
        sensitive << m_irq_changed;
        reset_registers();
        reset_in.register_value_changed_cb([this](bool asserted) {
            if (!asserted)
                return;
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_generation;
            reset_registers();
            m_sampling_changed.notify(sc_core::SC_ZERO_TIME);
            m_irq_changed.notify(sc_core::SC_ZERO_TIME);
        });
        target_socket.register_b_transport(this, &host_smcf_mgi::b_transport);
        target_socket.register_transport_dbg(this,
                                             &host_smcf_mgi::transport_dbg);
    }

    void before_end_of_elaboration() override
    {
        if (p_clock_period_ns.get_value() == 0)
            SC_REPORT_FATAL(name(), "clock_period_ns must be positive");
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
