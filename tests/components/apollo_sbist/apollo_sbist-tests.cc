/*
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <apollo_sbist.h>
#include <cci/utils/broker.h>
#include <gtest/gtest.h>
#include <zena_fmu.h>
#include <zena_ssu.h>

namespace {

using namespace sc_core;
using namespace tlm;

class Testbench : public sc_module
{
    apollo_sbist dut{"sbist"};
    apollo_sbist last_cluster{"last_cluster"};
    zena_fmu fmu{"fmu"};
    zena_ssu ssu{"ssu"};
    tlm_utils::simple_initiator_socket<Testbench, DEFAULT_TLM_BUSWIDTH> fmu_regs{"fmu_regs"};
    tlm_utils::simple_initiator_socket<Testbench, DEFAULT_TLM_BUSWIDTH> ssu_regs{"ssu_regs"};
    InitiatorSignalSocket<bool> reset{"reset"};

    template <class T, class Device>
    T access(Device& device, uint64_t address, tlm_command command = TLM_READ_COMMAND,
             T value = 0, sc_time delay = SC_ZERO_TIME,
             tlm_response_status expected = TLM_OK_RESPONSE)
    {
        tlm_generic_payload trans;
        trans.set_command(command);
        trans.set_address(address);
        trans.set_data_ptr(reinterpret_cast<unsigned char*>(&value));
        trans.set_data_length(sizeof(value));
        trans.set_streaming_width(sizeof(value));
        device.b_transport(trans, delay);
        EXPECT_EQ(trans.get_response_status(), expected);
        EXPECT_EQ(delay, SC_ZERO_TIME);
        return value;
    }

    void keyed(uint64_t address, uint32_t value)
    {
        access<uint32_t>(fmu, (address & 0x10000) + 0x8bfc, TLM_WRITE_COMMAND, 0xbe);
        access<uint32_t>(fmu, address, TLM_WRITE_COMMAND, value);
    }

    uint32_t status(unsigned int record)
    {
        return access<uint32_t>(fmu, 0x10010 + record * 0x40);
    }

    unsigned int count(unsigned int record)
    {
        return (access<uint32_t>(fmu, 0x18000 + record * 8) >> 16) & 0xff;
    }

    void run()
    {
        constexpr uint64_t unit = 1ull << 32;
        constexpr uint32_t critical = 0x40081001;
        constexpr uint64_t c0 = 0, c1 = 0x10000, c2 = 0x20000, c3 = 0x30000;
        for (unsigned int record : {190, 191, 192, 193, 210, 211, 212, 213})
            keyed(0x18000 + record * 8, 0x181);

        EXPECT_EQ(access<uint64_t>(dut, c0), 160 * unit);
        EXPECT_EQ(access<uint64_t>(dut, c0 + 24), 0x41000000u);
        access<uint32_t>(dut, c0, TLM_WRITE_COMMAND, 4, SC_ZERO_TIME, TLM_BURST_ERROR_RESPONSE);
        access<uint64_t>(dut, 0x40000, TLM_WRITE_COMMAND, 4, SC_ZERO_TIME, TLM_ADDRESS_ERROR_RESPONSE);
        EXPECT_EQ(count(210), 0u);

        // Same FREQ across running states retains the original deadline.
        access<uint64_t>(dut, c0, TLM_WRITE_COMMAND, unit | 1, sc_time(5, SC_NS));
        EXPECT_EQ(sc_time_stamp(), sc_time(5, SC_NS));
        access<uint64_t>(dut, c0 + 16, TLM_WRITE_COMMAND, 2);
        access<uint64_t>(dut, c1, TLM_WRITE_COMMAND, unit | 2);
        access<uint64_t>(dut, c2, TLM_WRITE_COMMAND, unit | 1);
        access<uint64_t>(dut, c3, TLM_WRITE_COMMAND, unit | 2);
        wait(128, SC_NS);
        access<uint64_t>(dut, c0, TLM_WRITE_COMMAND, unit | 2);
        access<uint64_t>(dut, c1, TLM_WRITE_COMMAND, 2 * unit | 2);
        access<uint64_t>(dut, c2, TLM_WRITE_COMMAND, 3);
        access<uint64_t>(dut, c3, TLM_WRITE_COMMAND, 5);
        wait(127, SC_NS);
        EXPECT_EQ(access<uint64_t>(dut, c0), unit | 2);
        EXPECT_EQ(status(190), 0u);
        EXPECT_EQ(status(210), 0u);
        wait(1, SC_NS);
        EXPECT_EQ(access<uint64_t>(dut, c0), unit | 4);
        EXPECT_EQ(access<uint64_t>(dut, c0 + 16), 1u);
        EXPECT_EQ(status(190), critical);
        EXPECT_EQ(status(210), critical);
        EXPECT_EQ(access<uint32_t>(fmu, 0x10), critical);
        EXPECT_EQ(access<uint32_t>(ssu, 0x808), 8u);
        for (unsigned int record : {191, 192, 193, 211, 212, 213})
            EXPECT_EQ(count(record), 0u);

        // Only V and CI are W1C. Writing back the syndrome preserves it.
        for (auto address : {0x10010 + 190 * 0x40, 0x10010 + 210 * 0x40, 0x10})
            keyed(address, 0x40080000);
        wait(383, SC_NS);
        EXPECT_EQ(status(190), 0u);
        EXPECT_EQ(status(210), 0u);
        EXPECT_EQ(access<uint32_t>(fmu, 0x10), 0u);
        EXPECT_EQ(access<uint64_t>(dut, c1), 2 * unit | 2);
        wait(2, SC_NS);
        EXPECT_EQ(status(191), critical);
        EXPECT_EQ(status(211), critical);

        // Two simultaneous expiries and a software FAIL on another CPU.
        access<uint64_t>(dut, c2, TLM_WRITE_COMMAND, unit | 1);
        access<uint64_t>(dut, c3, TLM_WRITE_COMMAND, unit | 2);
        access<uint64_t>(dut, c0, TLM_WRITE_COMMAND, 4);
        wait(512, SC_NS);
        for (unsigned int record : {190, 191, 192, 193, 211, 212, 213})
            EXPECT_EQ(count(record), 1u) << record;
        EXPECT_EQ(count(210), 2u);
        EXPECT_EQ(status(190), 0u);
        EXPECT_EQ(status(210), critical);

        access<uint64_t>(dut, c3, TLM_WRITE_COMMAND, unit | 1);
        wait(255, SC_NS);
        reset->write(true);
        access<uint64_t>(dut, c0, TLM_WRITE_COMMAND, 4);
        reset->write(false);
        wait(512, SC_NS);
        EXPECT_EQ(access<uint64_t>(dut, c3), 160 * unit);
        EXPECT_EQ(access<uint64_t>(dut, c3 + 16), 0u);
        EXPECT_EQ(count(193), 1u);
        EXPECT_EQ(count(213), 1u);
        EXPECT_EQ(count(210), 2u);
        // Before SCP enables upgrade both bank 1 inputs are non-critical.
        access<uint64_t>(last_cluster, c3, TLM_WRITE_COMMAND, 1);
        wait(1, SC_NS);
        EXPECT_EQ(status(205), 0x60001001u);
        EXPECT_EQ(status(225), 0x60001001u);
        EXPECT_EQ(count(193), 1u);
        EXPECT_EQ(count(213), 1u);

        access<uint64_t>(dut, c0 + 8, TLM_WRITE_COMMAND, ~0ull);
        EXPECT_EQ(access<uint64_t>(dut, c0 + 8), 0x3f3fffffu);
        access<uint64_t>(dut, c0, TLM_WRITE_COMMAND, 0xffffffff00000006ull);
        EXPECT_EQ(access<uint64_t>(dut, c0), 0xffffffff00000004ull);
        EXPECT_EQ(access<uint64_t>(dut, c0 + 32), 0x11u);
        access<uint64_t>(dut, c0 + 32, TLM_WRITE_COMMAND, 0x11);
        EXPECT_EQ(access<uint64_t>(dut, c0 + 32), 0u);
        access<uint64_t>(dut, c0 + 16, TLM_WRITE_COMMAND, 3, SC_ZERO_TIME, TLM_GENERIC_ERROR_RESPONSE);
        EXPECT_EQ(access<uint64_t>(dut, c0 + 32), 0x2021u);
        EXPECT_EQ(count(190), 1u);
        EXPECT_EQ(count(210), 4u);
        done = true;
    }

public:
    bool done = false;

    explicit Testbench(sc_module_name name) : sc_module(name)
    {
        dut.fault_socket.bind(fmu.device_fault_socket);
        last_cluster.p_cpu_base.set_value(12);
        last_cluster.fault_socket.bind(fmu.device_fault_socket);
        reset.bind(dut.reset_in);
        fmu_regs.bind(fmu.target_socket);
        fmu.critical_ssu.bind(ssu.critical_in);
        ssu_regs.bind(ssu.target_socket);
        SC_THREAD(run);
    }
};

TEST(ApolloSbistTest, IndependentWatchdogsRouteThroughSiFmuAndSsu)
{
    Testbench bench("bench");
    sc_start(3, SC_US);
    EXPECT_TRUE(bench.done);
}

}

int sc_main(int argc, char* argv[])
{
    cci_utils::consuming_broker broker("global_broker");
    cci_register_broker(broker);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
