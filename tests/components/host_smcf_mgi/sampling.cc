/*
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <array>
#include <cci/utils/broker.h>
#include <gtest/gtest.h>
#include <host_smcf_mgi.h>
#include <ports/target-signal-socket.h>

namespace {
constexpr uint64_t base = 0x100004000ull;
constexpr uint32_t sample_irq = 1u;
constexpr uint32_t write_irq = 1u << 8;

struct sampling_bench : sc_core::sc_module
{
    host_smcf_mgi mgi{"mgi"};
    InitiatorSignalSocket<bool> reset{"reset"};
    tlm_utils::simple_initiator_socket<sampling_bench, DEFAULT_TLM_BUSWIDTH> cpu{"cpu"};
    tlm_utils::simple_target_socket<sampling_bench, DEFAULT_TLM_BUSWIDTH> ram{"ram"};
    TargetSignalSocket<bool> irq{"irq"};
    std::array<uint32_t, 5> buffer{};
    std::vector<uint64_t> writes;
    bool level = false;
    bool reject_data = false;

    explicit sampling_bench(sc_core::sc_module_name name) : sc_core::sc_module(name)
    {
        cpu.bind(mgi.target_socket);
        reset.bind(mgi.reset_in);
        mgi.dma.bind(ram);
        mgi.irq.bind(irq);
        mgi.p_data_width_bits = 8;
        mgi.p_packed = true;
        mgi.p_sample_words = std::vector<uint32_t>{0x03020100, 0x07060504, 0x0b0a0908};
        irq.register_value_changed_cb([this](bool state) { level = state; });
        ram.register_b_transport(this, &sampling_bench::dma_write);
    }

    void dma_write(tlm::tlm_generic_payload& tx, sc_core::sc_time& delay)
    {
        const auto address = tx.get_address();
        EXPECT_TRUE(tx.is_write());
        EXPECT_EQ(tx.get_data_length(), 4u);
        if (address < base || address >= base + sizeof(buffer) || (address & 3) ||
            (reject_data && address == base + 8)) {
            tx.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            return;
        }
        writes.push_back(address - base);
        const auto* data = tx.get_data_ptr();
        buffer[(address - base) / 4] = uint32_t(data[0]) | (uint32_t(data[1]) << 8) |
                                       (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
        tx.set_response_status(tlm::TLM_OK_RESPONSE);
        delay += sc_core::sc_time(1, sc_core::SC_NS);
    }

    uint32_t reg(uint32_t offset, tlm::tlm_command command, uint32_t value)
    {
        tlm::tlm_generic_payload tx;
        tx.set_address(offset);
        tx.set_command(command);
        tx.set_data_ptr(reinterpret_cast<uint8_t*>(&value));
        tx.set_data_length(sizeof(value));
        tx.set_streaming_width(sizeof(value));
        sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
        cpu->b_transport(tx, delay);
        EXPECT_TRUE(tx.is_response_ok());
        return value;
    }
    void write(uint32_t offset, uint32_t value) { reg(offset, tlm::TLM_WRITE_COMMAND, value); }
    uint32_t read(uint32_t offset) { return reg(offset, tlm::TLM_READ_COMMAND, 0); }
};
} // namespace

TEST(SmcfSampling, ProgrammedDmaIrqAndCountPublication)
{
    sampling_bench tb("tb");
    const auto run = [](int ns) { sc_core::sc_start(ns, sc_core::SC_NS); };
    run(1);
    EXPECT_EQ(tb.read(0x008), 0x01d0000bu);
    tb.write(0x060, 1);               // Enable the monitor.
    tb.write(0x100, ~0u);             // Acknowledge its status change.
    tb.write(0x170, uint32_t(base));
    tb.write(0x174, uint32_t(base >> 32));
    tb.write(0x168, 0x420);           // Count ID and end ID, followed by data.
    tb.write(0x160, 1);
    tb.write(0x038, 1);               // Periodic sampling.
    tb.write(0x040, 8'000'000);       // Apollo SI0, 125 MHz REFCLK.
    tb.write(0x048, 10);
    tb.write(0x030, 1);
    auto deadline = sc_core::sc_time_stamp() + sc_core::sc_time(80, sc_core::SC_NS);
    run(79);
    EXPECT_TRUE(tb.writes.empty());
    run(10);
    EXPECT_EQ(tb.writes, (std::vector<uint64_t>{0, 4, 8, 12, 16, 4}));
    EXPECT_EQ(tb.buffer, (std::array<uint32_t, 5>{0x80000001, 0x80000001,
                                                  0x03020100, 0x07060504, 0x0b0a0908}));
    EXPECT_EQ(tb.read(0xf00), 1u);
    EXPECT_EQ(tb.read(0x100), sample_irq | write_irq);
    EXPECT_FALSE(tb.level);
    tb.write(0x110, ~write_irq);      // Unmask an already pending source.
    run(1);
    EXPECT_TRUE(tb.level);
    tb.write(0x100, write_irq);
    run(1);
    EXPECT_FALSE(tb.level);
    EXPECT_EQ(tb.read(0x100), sample_irq);
    for (unsigned frame = 2; frame <= 4; ++frame) {
        deadline += sc_core::sc_time(64, sc_core::SC_MS);
        sc_core::sc_start(deadline - sc_core::sc_time_stamp() - sc_core::sc_time(1, sc_core::SC_NS));
        EXPECT_EQ(tb.writes.size(), 6u * (frame - 1));
        EXPECT_FALSE(tb.level);
        run(8); // One ns to the sample, then six 1 ns DMA writes and IRQ.
        EXPECT_EQ(tb.writes.size(), 6u * frame);
        EXPECT_EQ(tb.read(0xf48), 0x80000000u | frame);
        EXPECT_EQ(tb.buffer[0], tb.buffer[1]);
        EXPECT_TRUE(tb.level);
        tb.write(0x100, ~0u);
    }

    tb.write(0x030, 0);
    run(65'000'000);
    EXPECT_EQ(tb.writes.size(), 24u);
    tb.mgi.p_clock_period_ns = 1;
    tb.write(0x038, 0);               // One manual sample.
    tb.write(0x110, ~(1u << 4));      // Observe the error source.
    tb.reject_data = true;
    tb.write(0x030, 1);
    run(25);
    EXPECT_TRUE(tb.level);
    EXPECT_EQ(tb.read(0x100), 1u << 4);
    EXPECT_NE(tb.read(0x150) & (1u << 30), 0u);
    EXPECT_EQ(tb.read(0x030), 0u);
    EXPECT_EQ(tb.buffer[1], 0u);      // Failed frame was never published.
    tb.write(0x100, 1u << 4);
    run(1);
    EXPECT_FALSE(tb.level);

    tb.reject_data = false;
    tb.mgi.p_sample_words = std::vector<uint32_t>{}; // Use modeled sensor input.
    tb.write(0x030, 1);
    run(26);
    const auto first = tb.buffer;
    tb.write(0x030, 1);
    run(26);
    EXPECT_NE(first[2], tb.buffer[2]);
    EXPECT_EQ(tb.buffer[0], tb.buffer[1]);

    tb.write(0x110, ~write_irq);
    tb.write(0x038, 1);
    tb.write(0x030, 1);
    run(13); // Reset while a DMA transfer is in progress and the old IRQ is high.
    EXPECT_TRUE(tb.level);
    EXPECT_EQ(tb.buffer[1], 0u);
    const auto count = tb.writes.size();
    tb.reset->write(true);
    run(1);
    tb.reset->write(false);
    run(60);
    EXPECT_FALSE(tb.level);
    EXPECT_EQ(tb.read(0x030), 0u);
    EXPECT_EQ(tb.read(0x100), 0u);
    EXPECT_EQ(tb.writes.size(), count);
    EXPECT_EQ(tb.buffer[1], 0u);
}

int sc_main(int argc, char* argv[])
{
    cci_utils::consuming_broker broker("global_broker");
    cci_register_broker(broker);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
