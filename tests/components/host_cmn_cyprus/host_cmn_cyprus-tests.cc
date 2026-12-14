/*
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <cstdint>

#include <cci/utils/broker.h>
#include <gtest/gtest.h>
#include <host_cmn_cyprus.h>
#include <systemc>
#include <tlm>

namespace {

constexpr uint64_t CFGM_PERIPH_ID1 = 0x010;
constexpr uint64_t CFGM_CHILD_INFO = 0x080;
constexpr uint64_t CFGM_CHILD_POINTER = 0x100;
constexpr uint64_t MXP_BASE = 0x10000;
constexpr uint64_t NODE_STRIDE = 0x10000;
constexpr uint64_t MXP_PORT_CONNECT_INFO = 0x008;
constexpr uint64_t MXP_CHILD_INFO = 0x080;
constexpr uint64_t MXP_CHILD_POINTER = 0x100;
constexpr uint64_t MXP_PORT_DISABLE = 0xa70;
constexpr uint64_t HNS_SAM_CONTROL = 0xd00;
constexpr uint64_t RNSAM_UNIT_INFO0 = 0x900;
constexpr uint64_t RNSAM_UNIT_INFO1 = 0x908;
constexpr uint64_t RNSAM_STATUS = 0x1100;

constexpr uint64_t NODE_TYPE_CFG = 0x002;
constexpr uint64_t NODE_TYPE_HN_I = 0x004;
constexpr uint64_t NODE_TYPE_XP = 0x006;
constexpr uint64_t NODE_TYPE_RN_I = 0x00a;
constexpr uint64_t NODE_TYPE_RN_D = 0x00d;
constexpr uint64_t NODE_TYPE_RN_SAM = 0x00f;
constexpr uint64_t NODE_TYPE_CCRA = 0x103;
constexpr uint64_t NODE_TYPE_CCHA = 0x104;
constexpr uint64_t NODE_TYPE_CCLA = 0x105;
constexpr uint64_t NODE_TYPE_HN_S = 0x200;
constexpr uint64_t DEVICE_TYPE_RN_F_CHIF_ESAM = 0x21;
constexpr uint64_t RNSAM_NONHASH_RCOMP_EN = UINT64_C(1) << 31;
constexpr uint64_t RNSAM_HTG_RCOMP_EN = UINT64_C(1) << 27;

uint64_t node(uint64_t type, uint64_t node_id, uint64_t logical_id)
{
    return (logical_id << 32) | (node_id << 16) | type;
}

uint64_t access(host_cmn_cyprus& dut, uint64_t offset,
                tlm::tlm_command command, uint64_t value = 0,
                unsigned int len = sizeof(uint64_t),
                tlm::tlm_response_status expected = tlm::TLM_OK_RESPONSE)
{
    tlm::tlm_generic_payload trans;
    auto data = value;

    trans.set_address(offset);
    trans.set_command(command);
    trans.set_data_length(len);
    trans.set_streaming_width(len);
    trans.set_data_ptr(reinterpret_cast<unsigned char*>(&data));

    sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
    dut.b_transport(trans, delay);

    EXPECT_EQ(trans.get_response_status(), expected);
    return data;
}

uint64_t read64(host_cmn_cyprus& dut, uint64_t offset)
{
    return access(dut, offset, tlm::TLM_READ_COMMAND);
}

void write64(host_cmn_cyprus& dut, uint64_t offset, uint64_t value)
{
    (void)access(dut, offset, tlm::TLM_WRITE_COMMAND, value);
}

uint64_t find_node(host_cmn_cyprus& dut, uint16_t type)
{
    const auto xp_count = read64(dut, CFGM_CHILD_INFO) & 0xffffu;
    for (unsigned int xp_index = 0; xp_index < xp_count; ++xp_index) {
        const uint64_t xp = read64(
            dut, CFGM_CHILD_POINTER + (xp_index * sizeof(uint64_t)));
        const auto child_count = read64(dut, xp + MXP_CHILD_INFO) & 0xffffu;
        for (unsigned int child_index = 0; child_index < child_count;
             ++child_index) {
            const uint64_t child = read64(
                dut, xp + MXP_CHILD_POINTER +
                         (child_index * sizeof(uint64_t)));
            if ((read64(dut, child) & 0xffffu) == type)
                return child;
        }
    }
    return 0;
}

unsigned int count_nodes(host_cmn_cyprus& dut, uint16_t type)
{
    unsigned int count = 0;
    const auto xp_count = read64(dut, CFGM_CHILD_INFO) & 0xffffu;
    for (unsigned int xp_index = 0; xp_index < xp_count; ++xp_index) {
        const uint64_t xp = read64(
            dut, CFGM_CHILD_POINTER + (xp_index * sizeof(uint64_t)));
        const auto child_count = read64(dut, xp + MXP_CHILD_INFO) & 0xffffu;
        for (unsigned int child_index = 0; child_index < child_count;
             ++child_index) {
            const uint64_t child = read64(
                dut, xp + MXP_CHILD_POINTER +
                         (child_index * sizeof(uint64_t)));
            if ((read64(dut, child) & 0xffffu) == type)
                ++count;
        }
    }
    return count;
}

unsigned int count_rnf_ports(host_cmn_cyprus& dut)
{
    unsigned int count = 0;
    const auto xp_count = read64(dut, CFGM_CHILD_INFO) & 0xffffu;
    for (unsigned int xp_index = 0; xp_index < xp_count; ++xp_index) {
        const uint64_t xp = read64(
            dut, CFGM_CHILD_POINTER + (xp_index * sizeof(uint64_t)));
        const uint64_t xp_info = read64(dut, xp);
        const unsigned int port_count = (xp_info >> 48) & 0xfu;
        const auto child_count = read64(dut, xp + MXP_CHILD_INFO) & 0xffffu;
        for (unsigned int child_index = 0; child_index < child_count;
             ++child_index) {
            const uint64_t child = read64(
                dut, xp + MXP_CHILD_POINTER +
                         (child_index * sizeof(uint64_t)));
            const uint64_t child_info = read64(dut, child);
            if ((child_info & 0xffffu) != NODE_TYPE_RN_SAM)
                continue;

            const unsigned int node_id = (child_info >> 16) & 0xffffu;
            const unsigned int port = port_count <= 2 ?
                ((node_id >> 2) & 1u) : ((node_id >> 1) & 3u);
            const uint64_t device_type = read64(
                dut, xp + MXP_PORT_CONNECT_INFO +
                         (port * sizeof(uint64_t))) & 0x3fu;
            if (device_type == DEVICE_TYPE_RN_F_CHIF_ESAM)
                ++count;
        }
    }
    return count;
}

struct FaultMonitor : sc_core::sc_module {
    tlm_utils::simple_target_socket<FaultMonitor, DEFAULT_TLM_BUSWIDTH> socket;
    std::array<uint32_t, 4> levels {};
    explicit FaultMonitor(sc_core::sc_module_name name) : sc_module(name), socket("socket")
    {
        socket.register_b_transport(this, &FaultMonitor::transport);
    }
    void transport(tlm::tlm_generic_payload& tx, sc_core::sc_time&)
    {
        const uint64_t address = tx.get_address();
        ASSERT_TRUE(tx.is_write());
        ASSERT_EQ(tx.get_data_length(), sizeof(uint32_t));
        ASSERT_GE(address, 0x10f00u);
        ASSERT_LT(address, 0x11000u);
        ASSERT_EQ(address % 0x40, 0u);
        std::memcpy(&levels[(address - 0x10f00) / 0x40], tx.get_data_ptr(), sizeof(uint32_t));
        tx.set_response_status(tlm::TLM_OK_RESPONSE);
    }
};

} // namespace

TEST(HostCmnCyprusTest, ExposesCfgmRootAndMxpDiscovery)
{
    host_cmn_cyprus dut("host_cmn_cfgm");
    dut.before_end_of_elaboration();

    EXPECT_EQ(read64(dut, 0), node(NODE_TYPE_CFG, 0, 0));
    EXPECT_EQ(read64(dut, CFGM_PERIPH_ID1), 0x30u);
    EXPECT_EQ(read64(dut, CFGM_CHILD_INFO), 24u);
    EXPECT_EQ(read64(dut, CFGM_CHILD_POINTER), MXP_BASE);
    EXPECT_EQ(read64(dut, CFGM_CHILD_POINTER + (23 * sizeof(uint64_t))),
              MXP_BASE + (23 * NODE_STRIDE));
    EXPECT_EQ(read64(dut, MXP_BASE), node(NODE_TYPE_XP, 344, 23) |
                  (UINT64_C(4) << 48));
    EXPECT_EQ((read64(dut, MXP_BASE) >> 48) & 0xfu, 4u);
    EXPECT_EQ(read64(dut, MXP_BASE + MXP_CHILD_INFO), 6u);
}

TEST(HostCmnCyprusTest, ExposesApolloDiscoveryGraph)
{
    host_cmn_cyprus dut("host_cmn_nodes");
    dut.before_end_of_elaboration();

    EXPECT_EQ(count_nodes(dut, NODE_TYPE_RN_SAM), 21u);
    EXPECT_EQ(count_nodes(dut, NODE_TYPE_HN_S), 8u);
    EXPECT_EQ(count_nodes(dut, NODE_TYPE_RN_D), 3u);
    EXPECT_EQ(count_rnf_ports(dut), 8u);
    EXPECT_EQ(count_nodes(dut, NODE_TYPE_RN_I), 8u);
    EXPECT_EQ(count_nodes(dut, NODE_TYPE_CCRA), 2u);
    EXPECT_EQ(count_nodes(dut, NODE_TYPE_CCHA), 2u);
    EXPECT_EQ(count_nodes(dut, NODE_TYPE_CCLA), 2u);
}

TEST(HostCmnCyprusTest, RnSamAdvertisesRangeComparisonMode)
{
    host_cmn_cyprus dut("host_cmn_rnsam");
    dut.before_end_of_elaboration();

    const uint64_t rnsam = find_node(dut, NODE_TYPE_RN_SAM);
    ASSERT_NE(rnsam, 0u);
    EXPECT_EQ(read64(dut, rnsam + RNSAM_UNIT_INFO0),
              RNSAM_NONHASH_RCOMP_EN | RNSAM_HTG_RCOMP_EN);
    EXPECT_EQ(read64(dut, rnsam + RNSAM_UNIT_INFO1), (20u << 5) | 20u);
    EXPECT_EQ(read64(dut, rnsam + RNSAM_STATUS), 0x2u);
}

TEST(HostCmnCyprusTest, PreservesFirmwareProgrammingWrites)
{
    host_cmn_cyprus dut("host_cmn_writes");
    dut.before_end_of_elaboration();

    const uint64_t hns = find_node(dut, NODE_TYPE_HN_S);
    const uint64_t rnsam = find_node(dut, NODE_TYPE_RN_SAM);
    ASSERT_NE(hns, 0u);
    ASSERT_NE(rnsam, 0u);

    write64(dut, hns + HNS_SAM_CONTROL, 0x123456789abcdef0ULL);
    write64(dut, rnsam + RNSAM_STATUS, 0x0000000000000001ULL);
    write64(dut, MXP_BASE + MXP_PORT_DISABLE,
            0x00000000ffff0000ULL);

    EXPECT_EQ(read64(dut, hns + HNS_SAM_CONTROL), 0x123456789abcdef0ULL);
    EXPECT_EQ(read64(dut, rnsam + RNSAM_STATUS), 0x0000000000000001ULL);
    EXPECT_EQ(read64(dut, MXP_BASE + MXP_PORT_DISABLE),
              0x00000000ffff0000ULL);
}

TEST(HostCmnCyprusTest, ReportsAndClearsCmnFaults)
{
    host_cmn_cyprus dut("host_cmn_ras");
    FaultMonitor fmu("fmu");
    dut.fault_socket.bind(fmu.socket);
    const auto hns = find_node(dut, NODE_TYPE_HN_S);
    const auto hni = find_node(dut, NODE_TYPE_HN_I);
    ASSERT_NE(hns, 0u);
    ASSERT_NE(hni, 0u);
    const auto ldid = (read64(dut, hns) >> 32) & 0xffff;
    const auto entry = 0x7010 + 0x40 * ldid;
    EXPECT_EQ(read64(dut, hns + 0xe040), 0x5200008012c9a2ull);
    EXPECT_EQ(read64(dut, hni + 0xe800), 0x30001e25u);
    write64(dut, hns + 0xe848, 0x80000240);
    EXPECT_EQ(read64(dut, hns + 0xe050), 0u);

    write64(dut, hns + 0xe048, 0x109);
    write64(dut, hns + 0xe850, 1);
    write64(dut, hns + 0xe848, 0x80000240);
    EXPECT_EQ(read64(dut, hns + 0xe050), 0x51000000u);
    EXPECT_EQ(read64(dut, hns + 0xe010), 0u);
    EXPECT_EQ(read64(dut, hns + 0xee00), 2u);
    EXPECT_EQ(read64(dut, hns + 0xe060), 1ull << 32);
    EXPECT_EQ(read64(dut, 0x7e00), 1ull << ldid);
    EXPECT_EQ(read64(dut, entry), 0x41000000u);
    EXPECT_EQ(fmu.levels[3], 1u);
    write64(dut, entry, 0x41000000);
    EXPECT_EQ(read64(dut, 0x7e00), 0u);
    EXPECT_EQ(fmu.levels[3], 1u);
    write64(dut, hns + 0xe050, UINT64_MAX);
    EXPECT_EQ(fmu.levels[3], 0u);
    EXPECT_EQ(read64(dut, hns + 0xee00), 0u);

    write64(dut, hni + 0xe008, 0x109);
    write64(dut, hni + 0xe808, 0x80000240);
    EXPECT_EQ(read64(dut, hni + 0xe010), 0u);
    write64(dut, hni + 0xe808, 0x80000220);
    EXPECT_EQ(read64(dut, hni + 0xe010), 0x50800000u);
    EXPECT_EQ(read64(dut, 0xae00), 1ull << ((read64(dut, hni) >> 32) & 0xffff));
    EXPECT_EQ(fmu.levels[1], 1u);
    write64(dut, hns + 0xe008, 0x10d);
    write64(dut, hns + 0xe808, 0x80000004);
    EXPECT_EQ(read64(dut, hns + 0xe010), 0x60100000u);
    EXPECT_EQ(fmu.levels[0], 1u);
    write64(dut, hns + 0xe010, UINT64_MAX);
    EXPECT_EQ(fmu.levels[0], 0u);
    EXPECT_EQ(fmu.levels[1], 1u);
    write64(dut, hni + 0xe010, UINT64_MAX);
    EXPECT_EQ(fmu.levels[1], 0u);
}

TEST(HostCmnCyprusTest, UnseededRegistersReadAsZero)
{
    host_cmn_cyprus dut("host_cmn_zero");
    dut.before_end_of_elaboration();

    EXPECT_EQ(read64(dut, 0x1234560), 0u);
}

TEST(HostCmnCyprusTest, RejectsAccessOutsideOneGiBWindow)
{
    host_cmn_cyprus dut("host_cmn_bounds");
    dut.before_end_of_elaboration();

    (void)access(dut, 0x40000000, tlm::TLM_READ_COMMAND, 0, sizeof(uint64_t),
                 tlm::TLM_ADDRESS_ERROR_RESPONSE);
}

int sc_main(int argc, char* argv[])
{
    cci_utils::consuming_broker broker("global_broker");
    cci_register_broker(broker);

    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
