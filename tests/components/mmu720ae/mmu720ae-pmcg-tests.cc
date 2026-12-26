/* SPDX-License-Identifier: BSD-3-Clause */

#include <cci/utils/broker.h>
#include <gtest/gtest.h>
#include <mmu720ae_pmcg.h>

namespace {
class Bench : public sc_core::sc_module
{
public:
    using Socket = tlm_utils::simple_initiator_socket<Bench, DEFAULT_TLM_BUSWIDTH>;
    sc_core::sc_vector<Socket> regs {"regs", 6}, master {"master", 5};
    sc_core::sc_vector<tlm_utils::simple_target_socket_tagged<Bench, DEFAULT_TLM_BUSWIDTH>> mem {"mem", 5};
    TargetSignalSocket<bool> irq {"irq"};
    InitiatorSignalSocket<bool> reset {"reset"};
    unsigned edges = 0, invalidations = 0, transfers = 0;

    explicit Bench(sc_core::sc_module_name name) : sc_core::sc_module(name)
    {
        irq.register_value_changed_cb([this](bool high) { if (high) ++edges; });
        for (unsigned i = 0; i < master.size(); ++i) {
            mem[i].register_b_transport(this, &Bench::receive, i);
            mem[i].register_transport_dbg(this, &Bench::debug, i);
            mem[i].register_get_direct_mem_ptr(this, &Bench::grant, i);
            master[i].register_invalidate_direct_mem_ptr(this, &Bench::invalidate);
        }
    }

    void receive(int port, tlm::tlm_generic_payload& tx, sc_core::sc_time&)
    {
        EXPECT_EQ(tx.get_address(), 0x8000u + 4 * port);
        ++transfers;
        tx.set_dmi_allowed(true);
        tx.set_response_status(tlm::TLM_OK_RESPONSE);
    }
    unsigned debug(int, tlm::tlm_generic_payload& tx) { return tx.get_data_length(); }
    bool grant(int, tlm::tlm_generic_payload&, tlm::tlm_dmi& dmi)
    {
        dmi.allow_read_write();
        return true;
    }
    void invalidate(sc_dt::uint64, sc_dt::uint64) { ++invalidations; }
};

uint64_t transfer(Bench::Socket& socket, uint32_t offset, tlm::tlm_command command,
                  uint64_t value = 0, unsigned size = 4, RequestContextTlmExtension* ctx = nullptr)
{
    tlm::tlm_generic_payload tx;
    tx.set_address(offset);
    tx.set_command(command);
    tx.set_data_ptr(reinterpret_cast<unsigned char*>(&value));
    tx.set_data_length(size);
    tx.set_streaming_width(size);
    if (ctx) tx.set_extension(ctx);
    sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
    socket->b_transport(tx, delay);
    if (ctx) tx.clear_extension<RequestContextTlmExtension>();
    EXPECT_EQ(tx.get_response_status(), tlm::TLM_OK_RESPONSE);
    return value;
}

TEST(Mmu720aePmcg, AggregatesFiveIngressesFiltersStreamsAndPulsesSharedIrq)
{
    Bench b("bench");
    mmu720ae_pmcg dut("pmcg");
    for (unsigned i = 0; i < b.regs.size(); ++i) b.regs[i].bind(dut.regs[i]);
    for (unsigned i = 0; i < b.master.size(); ++i) {
        b.master[i].bind(dut.upstream[i]);
        dut.downstream[i].bind(b.mem[i]);
    }
    dut.irq.bind(b.irq);
    b.reset.bind(dut.reset);
    sc_core::sc_start(sc_core::SC_ZERO_TIME);
    EXPECT_STREQ(dut.regs[5].name(), "pmcg.regs_5");
    using namespace tlm;
    tlm_generic_payload probe;
    tlm_dmi region;
    EXPECT_TRUE(b.master[2]->get_direct_mem_ptr(probe, region));
    for (auto& reg : b.regs) {
        EXPECT_EQ(transfer(reg, 0xe00, TLM_READ_COMMAND), 0x901f1fu);
        EXPECT_EQ(transfer(reg, 0xe20, TLM_READ_COMMAND, 0, 8), 2u);
        transfer(reg, 0x400, TLM_WRITE_COMMAND, 0x20000001);
        transfer(reg, 0xa00, TLM_WRITE_COMMAND, UINT32_MAX);
        transfer(reg, 0xc00, TLM_WRITE_COMMAND, 1, 8);
        transfer(reg, 0xc40, TLM_WRITE_COMMAND, 1, 8);
        transfer(reg, 0xe50, TLM_WRITE_COMMAND, 1);
        transfer(reg, 0xe04, TLM_WRITE_COMMAND, 1);
    }
    EXPECT_EQ(b.invalidations, 10u);
    EXPECT_FALSE(b.master[2]->get_direct_mem_ptr(probe, region));
    for (unsigned i = 0; i < b.master.size(); ++i) {
        transfer(b.master[i], 0x8000 + 4 * i, TLM_WRITE_COMMAND, 42);
        EXPECT_EQ(transfer(b.regs[i + 1], 0x10000, TLM_READ_COMMAND), 1u);
        EXPECT_EQ(transfer(b.regs[0], 0x10000, TLM_READ_COMMAND), i + 1);
    }

    // TBU2 matches StreamIDs 0x42 and 0x43; TCU counts only exact 0x40.
    auto& tbu = b.regs[3];
    transfer(tbu, 0x10000, TLM_WRITE_COMMAND, UINT32_MAX);
    transfer(tbu, 0xa00, TLM_WRITE_COMMAND, 0x42);
    transfer(b.regs[0], 0x400, TLM_WRITE_COMMAND, 1);
    transfer(b.regs[0], 0xa00, TLM_WRITE_COMMAND, 0x40);
    transfer(b.master[2], 0x8008, TLM_READ_COMMAND);
    EXPECT_EQ(b.edges, 0u);
    RequestContextTlmExtension context(make_request_context(0, 0, 0x43, 0));
    transfer(b.master[2], 0x8008, TLM_READ_COMMAND, 0, 4, &context);
    EXPECT_EQ(b.transfers, 7u);
    EXPECT_EQ(transfer(b.regs[0], 0x10000, TLM_READ_COMMAND), 6u);
    EXPECT_EQ(transfer(tbu, 0x10000, TLM_READ_COMMAND), 0u);
    EXPECT_EQ(b.edges, 1u);
    EXPECT_FALSE(b.irq.read());
    EXPECT_EQ(transfer(tbu, 0x10cc0, TLM_READ_COMMAND, 0, 8), 1u);
    transfer(tbu, 0x10c80, TLM_WRITE_COMMAND, 1, 8);
    EXPECT_EQ(transfer(tbu, 0x10cc0, TLM_READ_COMMAND, 0, 8), 0u);

    probe.set_data_length(4);
    EXPECT_EQ(b.master[2]->transport_dbg(probe), 4u);
    transfer(b.regs[0], 0xc20, TLM_WRITE_COMMAND, 1, 8);
    transfer(b.master[2], 0x8008, TLM_READ_COMMAND);
    EXPECT_EQ(transfer(b.regs[0], 0x10000, TLM_READ_COMMAND), 6u);
    b.reset->write(true);
    EXPECT_EQ(transfer(b.regs[0], 0x10000, TLM_READ_COMMAND), 0u);
    EXPECT_EQ(transfer(tbu, 0xe04, TLM_READ_COMMAND), 0u);
    EXPECT_TRUE(b.master[2]->get_direct_mem_ptr(probe, region));
}
} // namespace

int sc_main(int argc, char* argv[])
{
    cci_utils::consuming_broker broker("global_broker");
    cci_register_broker(broker);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
