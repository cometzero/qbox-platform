/* SPDX-License-Identifier: BSD-3-Clause */

#include <array>
#include <atomic>
#include <cinttypes>
#include <cstdio>

#include "test/cpu.h"
#include "test/tester/mmio.h"
#include "arm_gicv3.h"
#include "cortex-a720ae.h"
#include "gicx00_multiview.h"

class ApolloSiGicAeTest : public CpuTestBenchBase
{
    static constexpr uint64_t DIST = 0x20800000;
    static constexpr uint64_t REDIST = 0x20880000;

    QemuInstanceManager m_manager;
    QemuInstance m_inst;
    QemuInstance m_inst1;
    cpu_arm_cortexA720AE m_cpu;
    cpu_arm_cortexA720AE m_cpu1;
    cpu_arm_cortexA720AE m_cpu2;
    cpu_arm_cortexA720AE m_cpu3;
    cpu_arm_cortexA720AE m_cpu4;
    arm_gicv3 m_gic;
    arm_gicv3 m_gic1;
    gicx00_multiview m_front;
    gs::router<> m_backend;
    CpuTesterMmio m_tester;
    global_peripheral_initiator m_gpi;
    sc_core::sc_out<bool> m_reset;
    gs::async_event m_keepalive;
    gs::async_event m_progress;
    std::array<std::atomic<uint64_t>, 6> m_results {};

    void observe()
    {
        sc_core::sc_unsuspendable();
        while (m_results[3].load() == 0) wait(m_progress);
        const bool pass = m_results[3].load() == 1 && m_results[1].load() == 8 && m_results[5].load() == 15;
        std::printf("SI_GIC_AE_2BACKEND stages=%" PRIu64 " discovery_mask=%" PRIu64 " detail=%" PRIu64 " result=%s\n",
                    m_results[1].load(), m_results[5].load(), m_results[4].load(), pass ? "PASS" : "FAIL");
        std::fflush(stdout);
        m_cpu.halt_cb(true);
        m_cpu1.halt_cb(true);
        m_cpu2.halt_cb(true);
        m_cpu3.halt_cb(true);
        m_cpu4.halt_cb(true);
        m_keepalive.async_detach_suspending();
        sc_core::sc_stop();
        TEST_ASSERT(pass);
        sc_core::sc_suspendable();
    }

public:
    SC_HAS_PROCESS(ApolloSiGicAeTest);

    explicit ApolloSiGicAeTest(sc_core::sc_module_name name)
        : CpuTestBenchBase(name, qemu::Target::AARCH64)
        , m_manager("inst_manager")
        , m_inst("inst", &m_manager, qemu::Target::AARCH64)
        , m_inst1("inst1", &m_manager, qemu::Target::AARCH64)
        , m_cpu("cpu", m_inst)
        , m_cpu1("cpu1", m_inst1)
        , m_cpu2("cpu2", m_inst1)
        , m_cpu3("cpu3", m_inst1)
        , m_cpu4("cpu4", m_inst1)
        , m_gic("gic", m_inst, 1)
        , m_gic1("gic1", m_inst1, 4)
        , m_front("front")
        , m_backend("backend")
        , m_tester("tester", *this)
        , m_gpi("gpi", m_inst, m_cpu)
        , m_reset("reset")
        , m_keepalive("keepalive")
        , m_progress("progress")
    {
        for (auto* cpu : {&m_cpu, &m_cpu1, &m_cpu2, &m_cpu3, &m_cpu4}) {
            cpu->p_has_el3 = true;
            cpu->p_has_el2 = true;
            cpu->p_start_in_reset = true;
            cpu->p_start_powered_off = false;
            cpu->p_reset_power_on = true;
            cpu->p_psci_conduit = "disabled";
        }
        m_cpu.p_mp_affinity = 0;
        m_cpu1.p_mp_affinity = 0x10000;
        m_cpu2.p_mp_affinity = 0x10100;
        m_cpu3.p_mp_affinity = 0x10200;
        m_cpu4.p_mp_affinity = 0x10300;
        m_front.p_backend_redist_count = 5;
        m_front.p_view_redist_stride = 0x40000;
        m_front.p_backend_view2_dist_base = 0x60200000;
        m_front.p_backend_multi_view = true;
        m_front.p_backend_dist_base = 0x60000000;
        m_front.p_backend_redist_base = 0x61000000;
        m_reset.bind(m_cpu.reset);
        m_router.add_initiator(m_cpu.socket);
        m_router.add_initiator(m_cpu1.socket);
        m_router.add_initiator(m_cpu2.socket);
        m_router.add_initiator(m_cpu3.socket);
        m_router.add_initiator(m_cpu4.socket);
        m_router.add_initiator(m_gpi.m_initiator);
        m_router.add_target(m_front.view0_dist, 0x20000000, 0x10000);
        m_router.add_target(m_front.view0_redist_0, 0x20080000, 0x40000);
        m_router.add_target(m_front.view0_redist_1, 0x200c0000, 0x40000);
        m_router.add_target(m_front.view0_redist_2, 0x20100000, 0x40000);
        m_router.add_target(m_front.view0_redist_3, 0x20140000, 0x40000);
        m_router.add_target(m_front.view0_redist_4, 0x20180000, 0x40000);
        m_router.add_target(m_front.view1_dist, DIST, 0x10000);
        m_router.add_target(m_front.view1_redists, REDIST, 0x80000);
        m_router.add_target(m_front.view2_dist, 0x21000000, 0x10000);
        m_router.add_target(m_front.view2_redists, 0x21080000, 0x140000);
        m_front.internal_spi.bind(m_gic.internal_spi);
        m_front.internal_spi_view2.bind(m_gic1.internal_spi);
        m_backend.add_initiator(m_front.backend_socket);
        m_backend.add_target(m_gic.dist_iface, 0x60000000, 0x200000);
        m_backend.add_target(m_gic1.dist_iface, 0x60200000, 0x200000);
        m_backend.add_target(m_gic.redist_iface[0], 0x61000000, 0x40000);
        for (unsigned i = 0; i < 4; ++i)
            m_backend.add_target(m_gic1.redist_iface[i], 0x61040000 + i * 0x40000, 0x40000);
        m_gic.irq_out[0].bind(m_cpu.irq_in);
        m_gic.fiq_out[0].bind(m_cpu.fiq_in);
        m_gic.virq_out[0].bind(m_cpu.virq_in);
        m_gic.vfiq_out[0].bind(m_cpu.vfiq_in);
        std::array<cpu_arm_cortexA720AE*, 4> cl1 {{&m_cpu1, &m_cpu2, &m_cpu3, &m_cpu4}};
        for (unsigned i = 0; i < cl1.size(); ++i) {
            m_gic1.irq_out[i].bind(cl1[i]->irq_in);
            m_gic1.fiq_out[i].bind(cl1[i]->fiq_in);
            m_gic1.virq_out[i].bind(cl1[i]->virq_in);
            m_gic1.vfiq_out[i].bind(cl1[i]->vfiq_in);
        }
        m_keepalive.async_attach_suspending();
        load_firmware_binary(FIRMWARE_BIN_PATH, 0);
        SC_THREAD(observe);
        m_cpu.reset_cb(false);
        m_cpu1.reset_cb(false);
        m_cpu2.reset_cb(false);
        m_cpu3.reset_cb(false);
        m_cpu4.reset_cb(false);
    }

    uint64_t mmio_read(int, uint64_t address, size_t size) override
    {
        if (size != 8 || address >= 48 || address % 8) return 0;
        return m_results[address / 8].load();
    }

    void mmio_write(int, uint64_t address, uint64_t data, size_t size) override
    {
        if (size == 8 && address == 48) {
            m_front.spi_in[1]->write(data & 1);
            m_front.espi_in[1023]->write(data & 2);
            m_gic.eppi_in[0][63]->write(data & 4);
            return;
        }
        if (size != 8 || address >= 48 || address % 8) {
            m_results[3].store(2);
        } else m_results[address / 8].store(data);
        m_progress.async_notify();
    }

    void map_irqs_to_cpus(sc_core::sc_vector<InitiatorSignalSocket<bool>>&) override {}
};


int sc_main(int argc, char* argv[])
{
    return run_testbench<ApolloSiGicAeTest>(argc, argv);
}
