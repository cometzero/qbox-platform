// SPDX-License-Identifier: BSD-3-Clause
#include <cci/utils/broker.h>
#include <gtest/gtest.h>
#include <ports/initiator-signal-socket.h>
#include <r82ae_ras.h>
#include <zena_fmu.h>

namespace {
class Driver : public sc_core::sc_module
{
public:
    using Socket = tlm_utils::simple_initiator_socket<Driver, DEFAULT_TLM_BUSWIDTH>;
    Socket cl0 {"cl0"}, cl1 {"cl1"}, sibling {"sibling"}, fmu {"fmu"};
    InitiatorSignalSocket<bool> reset {"reset"};
    explicit Driver(sc_core::sc_module_name name) : sc_core::sc_module(name) {}
};

uint64_t transfer(Driver::Socket& port, unsigned offset, tlm::tlm_command command,
                  uint64_t value = 0, unsigned size = 8)
{
    tlm::tlm_generic_payload tx;
    tx.set_address(offset);
    tx.set_command(command);
    tx.set_data_ptr(reinterpret_cast<unsigned char*>(&value));
    tx.set_data_length(size);
    tx.set_streaming_width(size);
    sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
    port->b_transport(tx, delay);
    EXPECT_EQ(tx.get_response_status(), tlm::TLM_OK_RESPONSE);
    return value;
}

TEST(R82aeRas, RoutesPrivateAndSharedRecordsToFmu3)
{
    auto broker = cci::cci_get_global_broker(cci::cci_originator("r82ae_ras_test"));
    broker.set_preset_cci_value("fmu.corrected_records", cci::cci_value(std::string("3:23")));
    zena_fmu fmu("fmu");
    r82ae_ras ras("ras");
    Driver d("driver");
    d.cl0.bind(ras.core[0]);
    d.cl1.bind(ras.core[1]);
    d.sibling.bind(ras.core[2]);
    d.fmu.bind(fmu.target_socket);
    d.reset.bind(ras.reset_in);
    ras.fault_socket.bind(fmu.device_fault_socket);
    sc_core::sc_start(sc_core::SC_ZERO_TIME);
    EXPECT_STREQ(ras.core[0].name(), "ras.core_0");
    auto fmu_status = [&](unsigned node) {
        return transfer(d.fmu, 0x30010 + node * 0x40, tlm::TLM_READ_COMMAND, 0, 4);
    };
    EXPECT_EQ(transfer(d.cl0, 0x840, tlm::TLM_READ_COMMAND), 0x40000062u);
    EXPECT_EQ(transfer(d.cl0, 0x880, tlm::TLM_READ_COMMAND), 0u);
    transfer(d.cl0, 0x48, tlm::TLM_WRITE_COMMAND, 0x10d);
    transfer(d.cl0, 0x64, tlm::TLM_WRITE_COMMAND, 0x7f, 4);
    transfer(d.cl0, 0x850, tlm::TLM_WRITE_COMMAND, 1);
    transfer(d.cl0, 0x848, tlm::TLM_WRITE_COMMAND, 0x80000040);
    EXPECT_EQ(transfer(d.cl0, 0xe00, tlm::TLM_READ_COMMAND), 0u);
    sc_core::sc_start(9, sc_core::SC_NS);
    EXPECT_EQ(transfer(d.cl0, 0xe00, tlm::TLM_READ_COMMAND), 2u);
    EXPECT_EQ(transfer(d.cl0, 0x50, tlm::TLM_READ_COMMAND), 0x4e000012u);
    EXPECT_EQ(fmu_status(23) & 0x42001000u, 0x42001000u);
    transfer(d.cl0, 0x50, tlm::TLM_WRITE_COMMAND, 0x4e000012);
    EXPECT_EQ(transfer(d.cl0, 0xe00, tlm::TLM_READ_COMMAND), 0u);

    transfer(d.cl1, 0x108, tlm::TLM_WRITE_COMMAND, 0x10d);
    transfer(d.sibling, 0x908, tlm::TLM_WRITE_COMMAND, 0x80000004);
    transfer(d.sibling, 0x48, tlm::TLM_WRITE_COMMAND, 0x10d);
    transfer(d.sibling, 0x848, tlm::TLM_WRITE_COMMAND, 0x80000002);
    sc_core::sc_start(9, sc_core::SC_NS);
    EXPECT_EQ(transfer(d.cl1, 0xe00, tlm::TLM_READ_COMMAND), 0x10u);
    EXPECT_EQ(transfer(d.sibling, 0xe00, tlm::TLM_READ_COMMAND), 0x12u);
    EXPECT_EQ(transfer(d.cl1, 0x110, tlm::TLM_READ_COMMAND), 0x60100012u);
    EXPECT_TRUE(fmu_status(129) & (1u << 30));
    EXPECT_TRUE(fmu_status(161) & (1u << 30));
    EXPECT_EQ(fmu_status(155), 0u);

    transfer(d.cl0, 0x848, tlm::TLM_WRITE_COMMAND, 0x80000020);
    d.reset->write(true);
    sc_core::sc_start(9, sc_core::SC_NS);
    EXPECT_EQ(transfer(d.cl0, 0x848, tlm::TLM_READ_COMMAND), 0x1000u);
    EXPECT_EQ(transfer(d.cl0, 0xe00, tlm::TLM_READ_COMMAND), 0u);
    EXPECT_EQ(transfer(d.sibling, 0xe00, tlm::TLM_READ_COMMAND), 0u);
}
}

int sc_main(int argc, char* argv[])
{
    cci_utils::consuming_broker broker("global_broker");
    cci_register_broker(broker);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
