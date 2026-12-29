/* SPDX-License-Identifier: BSD-3-Clause */

#include <array>
#include <map>
#include <set>

#include <cci/utils/broker.h>
#include <gtest/gtest.h>
#include <host_ni710ae_apu_gate.h>
#include <host_ni710ae_nci.h>
#include <zena_ni710ae_fmu.h>

namespace {
using pas = gs::QemuSecuritySpace;
using command = tlm::tlm_command;
constexpr auto rd = tlm::TLM_READ_COMMAND;
constexpr auto wr = tlm::TLM_WRITE_COMMAND;
constexpr uint32_t cl0 = 4, cl1 = 5;

struct bench : sc_core::sc_module
{
    using port = tlm_utils::simple_initiator_socket<bench, DEFAULT_TLM_BUSWIDTH>;
    sc_core::sc_vector<host_ni710ae_nci> nci{"nci", 4};
    sc_core::sc_vector<port> config{"config", 4};
    host_ni710ae_apu_gate gate{"gate"};
    zena_ni710ae_fmu fmu{"fmu"};
    port master{"master"}, ras{"ras"};
    tlm_utils::simple_target_socket<bench, DEFAULT_TLM_BUSWIDTH> ram{"ram"};
    host_ni710ae_apu_gate fixed{"fixed"};
    host_ni710ae_apu_gate si{"si"};
    port si_cpu{"si_cpu"};
    tlm_utils::simple_target_socket<bench, DEFAULT_TLM_BUSWIDTH> si_ram{"si_ram"};
    unsigned si_invalidations = 0;
    port cpu{"cpu"};
    tlm_utils::simple_target_socket<bench, DEFAULT_TLM_BUSWIDTH> memory{"memory"};
    std::array<unsigned char, 8192> bytes{};
    unsigned invalidations = 0;
    unsigned forwarded = 0;

    explicit bench(sc_core::sc_module_name name) : sc_core::sc_module(name)
    {
        for (unsigned p = 0; p < 4; ++p) {
            nci[p].p_topology = 5 + p;
            config[p].bind(nci[p].target_socket);
        }
        gate.p_nci = "nci_3";
        gate.p_apu_offset = 0x1d000u; // SMD AMNI5
        master.bind(gate.target_socket);
        gate.initiator_socket.bind(ram);
        ram.register_b_transport(this, &bench::receive);
        ram.register_transport_dbg(this, &bench::debug);
        fixed.p_nci = "nci_3";
        fixed.p_apu_offset = 0x1d000u;
        fixed.p_apuid = 0;
        fixed.p_dual_pas_dmi = true;
        cpu.bind(fixed.target_socket);
        fixed.initiator_socket.bind(memory);
        memory.register_get_direct_mem_ptr(this, &bench::get_dmi);
        cpu.register_invalidate_direct_mem_ptr(this, &bench::invalidate);
        si.p_nci = "nci_3";
        si.p_apu_offset = 0x1d000u;
        si.p_apuid = 32;
        si.p_alt_domain = cl1;
        si.p_alt_apuid = 34;
        si.p_secure_atu_dmi = true;
        si_cpu.bind(si.target_socket);
        si.initiator_socket.bind(si_ram);
        si_ram.register_b_transport(this, &bench::receive);
        si_ram.register_transport_dbg(this, &bench::debug);
        si_ram.register_get_direct_mem_ptr(this, &bench::get_dmi);
        si_cpu.register_invalidate_direct_mem_ptr(this, &bench::invalidate_si);
        nci[3].fmu_error_socket.bind(fmu.error_socket);
        ras.bind(fmu.target_socket);
    }

    bool get_dmi(tlm::tlm_generic_payload& tx, tlm::tlm_dmi& dmi)
    {
        dmi.set_start_address(tx.get_address());
        dmi.set_end_address(tx.get_address() + bytes.size() - 1);
        dmi.set_dmi_ptr(bytes.data());
        dmi.allow_read_write();
        return true;
    }

    void invalidate_si(sc_dt::uint64, sc_dt::uint64) { ++si_invalidations; }
    void invalidate(sc_dt::uint64, sc_dt::uint64) { ++invalidations; }

    void receive(tlm::tlm_generic_payload& tx, sc_core::sc_time&)
    {
        ++forwarded;
        EXPECT_EQ(tx.get_address() >> 32, 0x20000u);
        if (tx.is_read())
            std::memset(tx.get_data_ptr(), 0xa5, tx.get_data_length());
        tx.set_response_status(tlm::TLM_OK_RESPONSE);
        tx.set_dmi_allowed(true);
    }

    unsigned debug(tlm::tlm_generic_payload& tx)
    {
        sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
        receive(tx, delay);
        return tx.get_data_length();
    }

    uint32_t access(port& bus, command op, uint64_t addr, uint32_t val = 0,
                    tlm::tlm_response_status expected = tlm::TLM_OK_RESPONSE,
                    pas space = pas::Secure, int apuid = 62, bool dbg = false,
                    uint32_t request_domain = UINT32_MAX, bool expect_dmi_hint = false)
    {
        tlm::tlm_generic_payload tx;
        gs::QemuMemTxSpaceTlmExtension domain;
        domain.value = space;
        RequestContext context;
        context.domain_valid = request_domain != UINT32_MAX;
        context.domain_id = request_domain;
        context.requester_valid = apuid >= 0;
        context.requester_id = apuid;
        // In particular, Root/Realm cannot fall back to this binary attribute.
        context.secure_valid = true;
        context.secure = true;
        RequestContextTlmExtension identity(context);
        tx.set_extension(&domain);
        tx.set_extension(&identity);
        tx.set_address(addr);
        tx.set_command(op);
        tx.set_data_ptr(reinterpret_cast<unsigned char*>(&val));
        tx.set_data_length(4);
        tx.set_streaming_width(4);
        sc_core::sc_time delay = sc_core::SC_ZERO_TIME;
        if (dbg) {
            auto n = bus->transport_dbg(tx);
            EXPECT_EQ(n, expected == tlm::TLM_OK_RESPONSE ? 4u : 0u);
        } else {
            bus->b_transport(tx, delay);
        }
        EXPECT_EQ(tx.get_response_status(), expected) << "addr 0x" << std::hex << addr;
        EXPECT_EQ(tx.is_dmi_allowed(), expect_dmi_hint);
        tx.clear_extension<gs::QemuMemTxSpaceTlmExtension>();
        tx.clear_extension<RequestContextTlmExtension>();
        return val;
    }

    unsigned walk(port& cfg, uint32_t node, std::set<uint32_t>& visited,
                  std::map<uint32_t, uint32_t>& apus)
    {
        if (!visited.insert(node).second) {
            ADD_FAILURE() << "Repeated discovery page " << node;
            return 0;
        }
        const auto info = access(cfg, rd, node);
        const auto type = info & 0xffffu;
        unsigned count = 1;
        if (type <= 3) {
            const auto children = access(cfg, rd, node + 4);
            for (unsigned i = 0; i < children; ++i) {
                auto page = access(cfg, rd, node + 8 + 4 * i);
                EXPECT_EQ(page & 0xfffu, 0u);
                count += walk(cfg, page, visited, apus);
            }
        } else if (type != 6 && access(cfg, rd, node + 0x24)) {
            EXPECT_EQ(access(cfg, rd, node + 0x28), 0u);
            auto page = access(cfg, rd, node + 0x2c);
            EXPECT_TRUE(apus.emplace(info, page).second);
            EXPECT_EQ(access(cfg, rd, page + 0xff8), 8u);
            EXPECT_EQ(access(cfg, rd, page + 0xffc), 1u);
            ++count;
        }
        return count;
    }

    void end_of_elaboration() override
    {
        // Mirrors the image loader's debug access in an elaboration callback.
        EXPECT_EQ(access(master, rd, 0x2000060000000ull, 0,
                         tlm::TLM_OK_RESPONSE, pas::Secure, 62, true), 0xa5a5a5a5u);
    }

    void run()
    {
        constexpr std::array<unsigned, 4> allocated = {29, 16, 20, 41};
        std::array<std::map<uint32_t, uint32_t>, 4> apus;
        for (unsigned p = 0; p < 4; ++p) {
            auto& cfg = config[p];
            EXPECT_EQ(access(cfg, rd, 0xfe0), 0x3du);
            access(cfg, wr, 0xfe0, 42);
            EXPECT_EQ(access(cfg, rd, 0xfe0), 0x3du);
            access(cfg, rd, 0xfe0, 0, tlm::TLM_ADDRESS_ERROR_RESPONSE, pas::NonSecure);
            access(cfg, rd, 0xfe0, 0, tlm::TLM_ADDRESS_ERROR_RESPONSE, pas::Realm);
            std::set<uint32_t> visited;
            EXPECT_EQ(walk(cfg, 0, visited, apus[p]) - 1, allocated[p]);
        }
        EXPECT_EQ(apus[0][0x80005], 0x18000u);
        EXPECT_EQ(apus[1][0x10004], 0x8000u);
        EXPECT_EQ(apus[2].size(), 3u);
        EXPECT_EQ(apus[3][0x00005], 0x1b000u);
        EXPECT_EQ(apus[3][0x40005], 0x27000u);
        EXPECT_EQ(apus[3][0x50005], 0x1d000u);

        auto& cfg = config[3];
        constexpr uint32_t a = 0x1d000;
        constexpr uint64_t address = 0x2000060000000ull;
        constexpr auto deny = tlm::TLM_GENERIC_ERROR_RESPONSE;
        auto region = [&](unsigned i, unsigned page, unsigned count, bool bg,
                          unsigned valid, uint32_t ids) {
            auto bar = a + 32 * i;
            access(cfg, wr, bar + 4, address >> 32);
            access(cfg, wr, bar + 8, uint32_t(address) + (page + count) * 4096 - 4096 + valid);
            access(cfg, wr, bar + 12, address >> 32);
            access(cfg, wr, bar + 16, ids);
            access(cfg, wr, bar, uint32_t(address) + page * 4096 + (bg ? 3 : 1));
        };
        EXPECT_EQ(access(master, rd, address), 0xa5a5a5a5u);
        // BG grants Secure RW to RSE and NS read to other known masters through ID0 default.
        region(0, 0, 3, true, 2, 0x0a3e0400);
        access(cfg, wr, a + 0xff8, 5);
        EXPECT_EQ(access(master, rd, address), 0xa5a5a5a5u);
        access(master, wr, address);
        EXPECT_EQ(access(master, rd, address, 0, tlm::TLM_OK_RESPONSE, pas::NonSecure, 32, true), 0xa5a5a5a5u);
        const auto before = forwarded;
        access(master, wr, address, 0, deny, pas::NonSecure, 32, true);
        access(master, rd, address, 0, deny, pas::Secure, -1);
        access(master, rd, address, 0, deny, pas::Realm);
        access(master, rd, address, 0, deny, pas::Root);
        EXPECT_EQ(forwarded, before);

        // A secure read-only foreground region overrides the background.
        region(1, 1, 1, false, 1, 0x083e);
        access(master, rd, address + 4096);
        access(master, wr, address + 4094, 0, deny);
        access(master, wr, address + 4096, 0, deny);
        region(2, 1, 1, false, 1, 0x0a3e);
        access(master, rd, address + 4096, 0, deny);
        access(cfg, wr, a + 2 * 32, 0);
        access(cfg, wr, a + 32, uint32_t(address) + 4096 + 5); // lock foreground
        access(cfg, wr, a + 32 + 16, 0x0a3e);
        EXPECT_EQ(access(cfg, rd, a + 32 + 16), 0x083eu);
        access(cfg, wr, a + 8 * 32, 0, tlm::TLM_ADDRESS_ERROR_RESPONSE);

        access(ras, wr, 0xe200, 0xbe);
        access(ras, wr, 0xe210, 0x50005);
        access(ras, wr, 0xe214, 0);
        access(ras, wr, 0xe200, 0xbe);
        access(ras, wr, 0xe204, 1u << 10);
        access(cfg, wr, a + 0xff8, 2); // enable is sticky; synchronous fault disabled
        EXPECT_EQ(access(cfg, rd, a + 0xff8), 11u);
        const auto deliveries = forwarded;
        EXPECT_EQ(access(master, rd, address + 3 * 4096, 0xffffffff), 0u);
        EXPECT_EQ(forwarded, deliveries);
        EXPECT_EQ(access(ras, rd, 0x50) & 0x4000ff00u, 0x40000a00u);
        tlm::tlm_generic_payload probe;
        tlm::tlm_dmi dmi;
        EXPECT_FALSE(master->get_direct_mem_ptr(probe, dmi));
        nci[3].reset_model();
        EXPECT_EQ(access(cfg, rd, a + 0xff8), 8u);
        EXPECT_EQ(access(master, rd, address + 3 * 4096), 0xa5a5a5a5u);

        sc_core::sc_start(1, sc_core::SC_NS); // Drain the preceding reset invalidation.
        probe.set_command(rd);
        probe.set_address(address);
        gs::QemuMemTxSpaceTlmExtension space;
        probe.set_extension(&space);
        auto grant = [&](pas domain) {
            space.value = domain;
            dmi.init();
            return cpu->get_direct_mem_ptr(probe, dmi);
        };
        region(0, 0, 2, true, 1, 0x0f00);
        EXPECT_FALSE(grant(pas::Secure)); // APU disabled
        access(cfg, wr, a + 0xff8, 5);
        EXPECT_FALSE(grant(pas::Realm));
        EXPECT_FALSE(grant(pas::Root));
        EXPECT_TRUE(grant(pas::Secure));
        EXPECT_EQ(dmi.get_dmi_ptr(), bytes.data());
        memory->invalidate_direct_mem_ptr(address, address + 4095);
        EXPECT_EQ(invalidations, 1u);
        EXPECT_TRUE(grant(pas::NonSecure));
        region(1, 1, 1, false, 1, 0x0a00); // Second page denies Non-secure.
        sc_core::sc_start(1, sc_core::SC_NS);
        EXPECT_EQ(invalidations, 2u);
        EXPECT_FALSE(grant(pas::Secure));
        access(cfg, wr, a + 32, 0);
        EXPECT_TRUE(grant(pas::Secure));
        nci[3].reset_model();
        sc_core::sc_start(1, sc_core::SC_NS);
        EXPECT_EQ(invalidations, 3u);
        EXPECT_FALSE(grant(pas::Secure));
        // Before APU enablement, access() also verifies the DMI hint is clear.
        EXPECT_EQ(access(si_cpu, rd, address), 0xa5a5a5a5u);
        region(0, 0, 2, true, 3, 0x0a220a20); // Secure RW for both SI requesters.
        access(cfg, wr, a + 0xff8, 5);
        space.value = pas::NonSecure;
        EXPECT_FALSE(si_cpu->get_direct_mem_ptr(probe, dmi));
        space.value = pas::Secure;
        EXPECT_TRUE(si_cpu->get_direct_mem_ptr(probe, dmi));
        region(1, 1, 1, false, 3, 0x08220a20); // Only MID loses write on page two.
        sc_core::sc_start(1, sc_core::SC_NS);
        EXPECT_EQ(si_invalidations, 1u);
        EXPECT_FALSE(si_cpu->get_direct_mem_ptr(probe, dmi));

        // RSE smd_sram uses PRID2 for SI_MIN and PRID3 for SMB_EXP. With
        // ID0 invalid its Secure RW default also admits SI_MID.
        nci[3].reset_model();
        sc_core::sc_start(1, sc_core::SC_NS);
        region(0, 0, 256, true, 0xe, 0x0a3e0a00);
        access(cfg, wr, a + 20, 0x0a100a20);
        access(cfg, wr, a + 0xff8, 7);
        for (int id : {0, 16, 32, 34, 62}) {
            SCOPED_TRACE(id);
            EXPECT_EQ(access(master, rd, address, 0, tlm::TLM_OK_RESPONSE, pas::Secure, id), 0xa5a5a5a5u);
        }
        RequestContextTlmExtension source;
        source.get_context().domain_valid = true;
        probe.set_extension(&source);
        auto check_shared_dmi = [&](bool expected) {
            for (auto id : {cl0, cl1}) {
                SCOPED_TRACE(id);
                source.get_context().domain_id = id;
                dmi.init();
                EXPECT_EQ(si_cpu->get_direct_mem_ptr(probe, dmi), expected);
            }
        };
        check_shared_dmi(true);

        // Require explicit membership. Losing MID revokes the shared mapping
        // even though MIN transfers still work on the same physical socket.
        access(cfg, wr, a + 8, uint32_t(address) + 0xff000 + 0xf);
        check_shared_dmi(false);
        sc_core::sc_start(1, sc_core::SC_NS);
        EXPECT_EQ(si_invalidations, 2u);
        check_shared_dmi(false);
        constexpr uint64_t limit = address + 0x100000;
        access(si_cpu, wr, limit - 4, 0, tlm::TLM_OK_RESPONSE, pas::Secure, 62, false, cl0, true);
        auto clear_fmu = [&] {
            const auto status = access(ras, rd, 0x50);
            access(ras, wr, 0xe200, 0xbe);
            access(ras, wr, 0x50, status);
            EXPECT_EQ(access(ras, rd, 0x50) & 0x40000000u, 0u);
        };
        clear_fmu();
        const auto accepted = forwarded;
        // The SI domain wins over the payload's RSE requester.
        EXPECT_EQ(access(si_cpu, rd, address, 0xffffffff, deny, pas::Secure, 62, false, cl1), 0u);
        EXPECT_EQ(nci[3].last_denied_domain(), cl1);
        EXPECT_EQ(nci[3].last_denied_requester(), 34u);
        EXPECT_EQ(nci[3].last_denied_address(), address);
        EXPECT_EQ(access(ras, rd, 0x50) & 0x4000ff00u, 0x40000a00u);
        access(si_cpu, wr, address - 1, 0, deny, pas::Secure, 62, false, cl0);
        access(si_cpu, wr, limit - 3, 0, deny, pas::Secure, 62, false, cl0);
        access(si_cpu, rd, limit, 0, deny, pas::Secure, 62, true, cl0);
        access(si_cpu, rd, address, 0, deny, pas::NonSecure, 62, false, cl0);
        EXPECT_EQ(nci[3].denied_count(), 5u);
        EXPECT_EQ(forwarded, accepted);

        // Exchange the PRID2 member without changing the region limits.
        access(cfg, wr, a + 20, 0x0a100a22);
        sc_core::sc_start(1, sc_core::SC_NS);
        check_shared_dmi(false);
        clear_fmu();
        access(si_cpu, wr, address, 0, deny, pas::Secure, 62, true, cl0);
        EXPECT_EQ(nci[3].last_denied_domain(), cl0);
        EXPECT_EQ(nci[3].last_denied_requester(), 32u);
        EXPECT_EQ(access(ras, rd, 0x50) & 0x4000ff00u, 0x40000a00u);
        access(si_cpu, wr, address, 0, deny); // Missing domain defaults to MIN.
        EXPECT_EQ(nci[3].last_denied_requester(), 32u);
        access(si_cpu, wr, address, 0, tlm::TLM_OK_RESPONSE, pas::Secure, 62, true, cl1);
        EXPECT_EQ(forwarded, accepted + 1);
        access(cfg, wr, a + 20, 0x0a220a20); // Restore both IDs.
        check_shared_dmi(true);
        nci[3].reset_model();
        sc_core::sc_start(1, sc_core::SC_NS);
        EXPECT_EQ(si_invalidations, 3u);
        check_shared_dmi(false);
        probe.clear_extension<RequestContextTlmExtension>();
        probe.clear_extension<gs::QemuMemTxSpaceTlmExtension>();
    }
};
}

TEST(Cfg2HostNi710Ae, DiscoversAndEnforcesProgrammedEndpointPolicy)
{
    cci::cci_get_global_broker(cci::cci_originator("test")).set_preset_cci_value("cfg2_ni_bench.fmu.node_info",
        cci::cci_value(std::vector<uint64_t>{0x61, 0x50005}));
    bench top("cfg2_ni_bench");
    sc_core::sc_start(sc_core::SC_ZERO_TIME);
    top.run();
}

int sc_main(int argc, char** argv)
{
    cci_utils::consuming_broker broker("broker");
    cci_register_broker(broker);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
