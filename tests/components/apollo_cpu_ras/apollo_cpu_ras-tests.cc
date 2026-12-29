/*
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <cstdint>
#include <vector>

#include <apollo_cpu_ras.h>
#include <cci/utils/broker.h>
#include <gtest/gtest.h>
#include <ports/initiator-signal-socket.h>
#include <ports/target-signal-socket.h>
#include <systemc>
#include <tlm>
#include <tlm_sockets_buswidth.h>
#include <tlm_utils/simple_initiator_socket.h>

namespace {

constexpr uint64_t ERR_STATUS = 0x10;
constexpr uint64_t STATUS_V = 1ull << 30;
constexpr uint64_t STATUS_UE = 1ull << 29;

class TlmInitiator : public sc_core::sc_module
{
public:
    tlm_utils::simple_initiator_socket<TlmInitiator, DEFAULT_TLM_BUSWIDTH> socket;

    explicit TlmInitiator(sc_core::sc_module_name name)
        : sc_core::sc_module(name)
        , socket("socket")
    {
    }
};

class FaultSource : public sc_core::sc_module
{
public:
    InitiatorSignalSocket<uint32_t> signal;

    explicit FaultSource(sc_core::sc_module_name name)
        : sc_core::sc_module(name)
        , signal("signal")
    {
    }
};

class SignalSink : public sc_core::sc_module
{
public:
    TargetSignalSocket<bool> signal;
    std::vector<bool> observed;

    explicit SignalSink(sc_core::sc_module_name name)
        : sc_core::sc_module(name)
        , signal("signal")
    {
        signal.register_value_changed_cb(
            [this](bool value) { observed.push_back(value); });
    }
};

uint64_t access_record(TlmInitiator& initiator, uint64_t offset,
                  tlm::tlm_command command, uint64_t value = 0,
                  unsigned int width = sizeof(uint64_t),
                  tlm::tlm_response_status expected = tlm::TLM_OK_RESPONSE)
{
    tlm::tlm_generic_payload trans;
    trans.set_address(offset);
    trans.set_command(command);
    trans.set_data_length(width);
    trans.set_streaming_width(width);
    trans.set_data_ptr(reinterpret_cast<unsigned char*>(&value));
    sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
    initiator.socket->b_transport(trans, delay);
    EXPECT_EQ(trans.get_response_status(), expected);
    return value;
}

}

TEST(ApolloCpuRasTest, UncontainableFaultPublishesRecordAndClusterIrq)
{
    apollo_cpu_ras dut("ras");
    TlmInitiator initiator("initiator");
    FaultSource fault("fault");
    SignalSink irq("irq");

    initiator.socket.bind(dut.record_2);
    fault.signal.bind(dut.cpu_fault_2);
    dut.cluster_irq.bind(irq.signal);
    sc_core::sc_start(sc_core::SC_ZERO_TIME);
    fault.signal->write(STATUS_V | STATUS_UE);
    sc_core::sc_start(sc_core::sc_time(2, sc_core::SC_PS));

    EXPECT_EQ(
        access_record(initiator, ERR_STATUS, tlm::TLM_READ_COMMAND),
        STATUS_V | STATUS_UE);
    ASSERT_FALSE(irq.observed.empty());
    EXPECT_TRUE(irq.observed.front());
    EXPECT_EQ(access_record(initiator, ERR_STATUS + 3, tlm::TLM_READ_COMMAND, 0, 1), 0x60u);
    EXPECT_EQ(access_record(initiator, ERR_STATUS + 2, tlm::TLM_READ_COMMAND, 0, 2), 0x6000u);
    access_record(initiator, ERR_STATUS + 3, tlm::TLM_WRITE_COMMAND, 0x60, 1,
                  tlm::TLM_ADDRESS_ERROR_RESPONSE);
    access_record(initiator, UINT64_MAX, tlm::TLM_READ_COMMAND, 0, 1,
                  tlm::TLM_ADDRESS_ERROR_RESPONSE);
    EXPECT_TRUE(irq.observed.back());

    (void)access_record(
        initiator,
        ERR_STATUS,
        tlm::TLM_WRITE_COMMAND,
        STATUS_V | STATUS_UE);
    EXPECT_EQ(access_record(initiator, ERR_STATUS, tlm::TLM_READ_COMMAND), 0u);
    EXPECT_FALSE(irq.observed.back());

    fault.signal->write(0);
    fault.signal->write(0x101a); // no valid, uncorrected record
    EXPECT_FALSE(irq.observed.back());
    for (uint32_t ierr : {0u, 4u, 12u, 16u, 17u, 31u}) {
        const uint32_t status = STATUS_V | STATUS_UE | (ierr << 8) | 0x1a;
        fault.signal->write(status);
        fault.signal->write(0);
        sc_core::sc_start(sc_core::sc_time(2, sc_core::SC_PS));
        EXPECT_TRUE(irq.observed.back());
        EXPECT_EQ(access_record(initiator, ERR_STATUS, tlm::TLM_READ_COMMAND), status);
        EXPECT_EQ(access_record(initiator, ERR_STATUS + 1, tlm::TLM_READ_COMMAND, 0, 1), ierr);
        access_record(initiator, ERR_STATUS, tlm::TLM_WRITE_COMMAND, status);
        EXPECT_FALSE(irq.observed.back());
        EXPECT_EQ(access_record(initiator, ERR_STATUS, tlm::TLM_READ_COMMAND), 0u);
    }
}

int sc_main(int argc, char* argv[])
{
    cci_utils::consuming_broker broker("global_broker");
    cci_register_broker(broker);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
