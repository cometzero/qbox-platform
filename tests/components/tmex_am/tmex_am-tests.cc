// SPDX-License-Identifier: BSD-3-Clause
#include <cci/utils/broker.h>
#include <gtest/gtest.h>
#include <tlm_utils/simple_initiator_socket.h>
#include <tlm_utils/simple_target_socket.h>
#include <tmex_am.h>
#include <tmex_csf_mcu.h>
#include "tmex_aw_tests.h"
#include "tmex_heap_tests.h"
#include "tmex_mmu_tests.h"
#include "tmex_preempt_tests.h"

namespace {
class Driver : public sc_core::sc_module
{
public:
    using Socket = tlm_utils::simple_initiator_socket<Driver, DEFAULT_TLM_BUSWIDTH>;
    Socket sys {"sys"}, pc {"pc"}, rg {"rg"}, aw {"aw"};
    InitiatorSignalSocket<bool> reset {"reset"};
    TargetSignalSocket<bool> aw_irq {"aw_irq"};
    TargetSignalSocket<bool> system_irq {"system_irq"};
    sc_core::sc_vector<TargetSignalSocket<bool>> pc_irq {"pc_irq", 4}, rg_irq {"rg_irq", 4};

    tlm_utils::simple_target_socket<Driver, DEFAULT_TLM_BUSWIDTH> ram {"ram"};
    static constexpr uint64_t base = 0x890000000ULL;
    std::array<uint64_t, 0x20000 / 8> words {};

    unsigned reads = 0, writes = 0;

    explicit Driver(sc_core::sc_module_name name) : sc_core::sc_module(name)
    {
        ram.register_b_transport(this, &Driver::dma);
        ram.register_get_direct_mem_ptr(this, &Driver::grant);
    }

    bool grant(tlm::tlm_generic_payload&, tlm::tlm_dmi& dmi)
    {
        dmi.set_start_address(base);
        dmi.set_end_address(base + sizeof(words) - 1);
        dmi.set_dmi_ptr(reinterpret_cast<uint8_t*>(words.data()));
        dmi.allow_read();
        return true;
    }

    void dma(tlm::tlm_generic_payload& tx, sc_core::sc_time&)
    {
        const auto offset = tx.get_address() - base;
        const auto size = tx.get_data_length();
        ASSERT_LE(size, sizeof(words));
        ASSERT_LE(offset, sizeof(words) - size);
        auto* ptr = reinterpret_cast<uint8_t*>(words.data()) + offset;
        if (tx.is_write()) std::memcpy(ptr, tx.get_data_ptr(), size);
        else std::memcpy(tx.get_data_ptr(), ptr, size);
        ++(tx.is_write() ? writes : reads);
        tx.set_dmi_allowed(true);
        tx.set_response_status(tlm::TLM_OK_RESPONSE);
    }
};

uint32_t transfer(Driver::Socket& port, uint64_t address, tlm::tlm_command command,
                  uint32_t value = 0, tlm::tlm_response_status expected = tlm::TLM_OK_RESPONSE,
                  unsigned size = 4, bool debug = false, bool byte_enable = false)
{
    tlm::tlm_generic_payload tx;
    unsigned char enable = 0xff;
    tx.set_command(command);
    tx.set_address(address);
    tx.set_data_ptr(reinterpret_cast<unsigned char*>(&value));
    tx.set_data_length(size);
    tx.set_streaming_width(size);
    if (byte_enable) {
        tx.set_byte_enable_ptr(&enable);
        tx.set_byte_enable_length(1);
    }
    tx.set_dmi_allowed(true);
    if (debug) {
        EXPECT_EQ(port->transport_dbg(tx), expected == tlm::TLM_OK_RESPONSE ? size : 0);
    } else {
        sc_core::sc_time delay(7, sc_core::SC_NS);
        port->b_transport(tx, delay);
        EXPECT_EQ(delay, sc_core::sc_time(7, sc_core::SC_NS));
    }
    EXPECT_FALSE(tx.is_dmi_allowed());
    EXPECT_EQ(tx.get_response_status(), expected) << port.name() << " @" << address;
    return value;
}

uint32_t read32(Driver::Socket& port, unsigned offset)
{
    return transfer(port, offset, tlm::TLM_READ_COMMAND);
}

void write32(Driver::Socket& port, unsigned offset, uint32_t value)
{
    transfer(port, offset, tlm::TLM_WRITE_COMMAND, value);
}

void bind_ports(Driver& d, tmex_am& am)
{
    d.sys.bind(am.system_socket);
    d.pc.bind(am.pc_socket);
    d.rg.bind(am.rg_socket);
    d.aw.bind(am.aw_socket);
    am.dma.bind(d.ram);
    am.aw_irq.bind(d.aw_irq);
    d.reset.bind(am.reset);
    am.system_irq.bind(d.system_irq);
    for (unsigned i = 0; i < 4; ++i) {
        am.pc_irq[i].bind(d.pc_irq[i]);
        am.rg_irq[i].bind(d.rg_irq[i]);
    }
}

TEST(TmexAm, BoundedSliceDelay)
{
    EXPECT_EQ(tmex::slice_delay_ns(0, 100), 1000u);
    EXPECT_EQ(tmex::slice_delay_ns(100, 100), 1000u);
    EXPECT_EQ(tmex::slice_delay_ns(200, 100), 1000u);
    EXPECT_EQ(tmex::slice_delay_ns(10000099, 100), 1000u);
    EXPECT_EQ(tmex::slice_delay_ns(10000100, 100), 10000000u);
    EXPECT_EQ(tmex::slice_delay_ns(277240150155, 270499143398), 10000000u);
}

TEST(TmexAm, ControlPath)
{
    auto broker = cci::cci_get_global_broker(cci::cci_originator("tmex_test"));
    broker.set_preset_cci_value("native.panthor", cci::cci_value(true));
    tmex_am am("am"), native("native");
    Driver d("driver"), gpu("gpu");
    struct Mcu : sc_core::sc_module {
        Driver::Socket io {"io"}, shared {"shared"};
        TargetSignalSocket<bool> reset {"reset"};
        sc_core::sc_vector<TargetSignalSocket<bool>> streams {"streams", 4}, iterators {"iterators", 3};
        TargetSignalSocket<bool> db_irq {"db_irq"}, gpu_irq {"gpu_irq"};
        TargetSignalSocket<bool> system_irq {"system_irq"}, cycle_irq {"cycle_irq"};
        explicit Mcu(sc_core::sc_module_name name) : sc_core::sc_module(name) {}
    } mcu("mcu");
    broker.set_preset_cci_value("live.panthor", cci::cci_value(true));
    tmex_am live("live");
    tmex_csf_mcu regs("regs");
    Driver ap("ap");
    bind_ports(ap, live);
    mcu.io.bind(regs.target_socket);
    mcu.shared.bind(live.csf_shared);
    live.csf_reset.bind(mcu.reset);
    live.csf_io_reset.bind(regs.reset);
    regs.power.bind(live.csf_power);
    regs.engine.bind(live.csf_engine);
    live.csf_stream_irq.bind(mcu.streams);
    live.csf_iter_irq.bind(mcu.iterators);
    regs.job_irq.bind(live.csf_job_irq);
    live.csf_doorbell.bind(regs.doorbell);
    live.csf_queue_db.bind(regs.queue_doorbell);
    regs.doorbell_irq.bind(mcu.db_irq);
    regs.gpu_irq.bind(mcu.gpu_irq);
    regs.system_irq.bind(mcu.system_irq);
    regs.cycle_irq.bind(mcu.cycle_irq);
    bind_ports(d, am);
    bind_ports(gpu, native);
    sc_core::sc_start(sc_core::SC_ZERO_TIME);
    ASSERT_TRUE(mcu.reset.read());
    transfer(mcu.io, 0x22000, tlm::TLM_READ_COMMAND, 0, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    write32(ap.pc, 0x100, 0xf0030);
    write32(ap.pc, 0x100, 0x21);
    write32(ap.aw, 0x3100, 2);
    sc_core::sc_start(1, sc_core::SC_NS);
    EXPECT_FALSE(mcu.reset.read());
    EXPECT_EQ(read32(ap.aw, 0x1000), 0u);
    EXPECT_EQ(read32(mcu.io, 0x30000), 0x10010844u);
    EXPECT_EQ(read32(mcu.io, 0x30004), 0u);
    EXPECT_EQ(read32(mcu.io, 0x25100), 2u);
    for (auto addr : {0x20204u, 0x22010u, 0x25028u, 0x2547cu, 0x300d4u, 0x360a4u,
                      0x36100u, 0x36184u}) {
        EXPECT_EQ(read32(mcu.io, addr), 0u);
        transfer(mcu.io, addr, tlm::TLM_WRITE_COMMAND, 1, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    }
    transfer(mcu.io, 0x30004, tlm::TLM_WRITE_COMMAND, 1, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    for (unsigned i = 0; i < 4; ++i) {
        EXPECT_EQ(read32(mcu.io, 0x30010 + i * 4), tmex::Channel::reg_count);
        EXPECT_EQ(read32(mcu.io, 0x34130 + i * 0x200), 0u);
        write32(mcu.io, 0x34100 + i * 0x200, 0x1000 * (i + 1));
        write32(mcu.io, 0x381fc + i * 0x400, 17 + i);
        write32(mcu.io, 0x340a0 + i * 0x200, tmex::Channel::SAVED);
    }
    for (unsigned i = 0; i < 4; ++i) {
        EXPECT_EQ(read32(mcu.io, 0x34100 + i * 0x200), 0x1000 * (i + 1));
        EXPECT_EQ(read32(mcu.io, 0x381fc + i * 0x400), 17 + i);
        write32(mcu.io, 0x34020 + i * 0x200, 6);
        for (unsigned j = 0; j < 4; ++j) EXPECT_EQ(mcu.streams[j].read(), i == j);
        write32(mcu.io, 0x3409c + i * 0x200, tmex::Channel::SAVED);
        EXPECT_FALSE(mcu.streams[i].read());
    }
    for (auto offset : {0x34800u, 0x38200u, 0x38600u, 0x38a00u, 0x38e00u, 0x39000u})
        transfer(mcu.io, offset, tlm::TLM_READ_COMMAND, 0, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned base = 0x31000 + 0x1000 * i, binding = 0x34628 + 4 * i;
        transfer(mcu.io, binding, tlm::TLM_WRITE_COMMAND, 0x80000000, tlm::TLM_ADDRESS_ERROR_RESPONSE);
        write32(mcu.io, base, 2);
        EXPECT_EQ(read32(mcu.io, base + 4), 2u);
        EXPECT_EQ(read32(mcu.io, base + 0xd0), 1u);
        EXPECT_EQ(read32(mcu.io, base + 0xdc), 0u);
        write32(mcu.io, base + 0xd8, 1);
        write32(mcu.io, base + 0xd4, 0x85);
        EXPECT_FALSE(mcu.iterators[i].read());
        transfer(mcu.io, binding, tlm::TLM_WRITE_COMMAND, 0x80000001, tlm::TLM_ADDRESS_ERROR_RESPONSE);
        write32(mcu.io, binding, 0x80000000);
        transfer(mcu.io, binding - 0x200, tlm::TLM_WRITE_COMMAND, 0x80000000, tlm::TLM_ADDRESS_ERROR_RESPONSE);
        EXPECT_EQ(read32(mcu.io, binding), 0x80000000u);
        EXPECT_EQ(read32(mcu.io, binding - 0x200), 0u);
        write32(mcu.io, binding, 0);
        write32(mcu.io, binding - 0x200, 0x80000000);
        write32(mcu.io, 0x34420, 0);
        EXPECT_EQ(read32(mcu.io, binding - 0x200), 0u);
        write32(mcu.io, binding, 0x80000000);
        transfer(mcu.io, base + 0x90, tlm::TLM_READ_COMMAND, 0, tlm::TLM_ADDRESS_ERROR_RESPONSE);
        write32(mcu.io, base, 6);
        EXPECT_EQ(read32(mcu.io, binding), 0u);
        EXPECT_TRUE(mcu.iterators[i].read());
        write32(mcu.io, base + 0xd8, 1);
        EXPECT_EQ(read32(mcu.io, base + 0x90), 0u);
        transfer(mcu.io, base + 0x94, tlm::TLM_WRITE_COMMAND, 1, tlm::TLM_ADDRESS_ERROR_RESPONSE);
        write32(mcu.io, base + 0x94, 0);
        EXPECT_EQ(read32(mcu.io, base + 0x98), 0u);
        write32(mcu.io, base, 0);
        EXPECT_EQ(read32(mcu.io, base + 0xdc), 1u);
        for (unsigned j = 0; j < 3; ++j) EXPECT_EQ(mcu.iterators[j].read(), i == j);
        write32(mcu.io, base + 0xd8, 1);
        EXPECT_FALSE(mcu.iterators[i].read());
    }
    write32(mcu.io, 0x22000, 11);
    write32(mcu.io, 0x22608, 0x30000000);
    EXPECT_EQ(read32(mcu.io, 0x22000), 11u);
    EXPECT_EQ(read32(mcu.io, 0x22608), 0x30000000u);
    EXPECT_EQ(read32(mcu.io, 0x25a00), 0x01010101u);
    EXPECT_EQ(read32(mcu.io, 0x25a08), 0u);
    write32(ap.aw, 0x3830, 0x10001);
    write32(ap.aw, 0x3828, 0x810);
    EXPECT_EQ(read32(mcu.io, 0x25a08), 0x10001u);
    write32(ap.aw, 0x3828, 0x811);
    EXPECT_EQ(read32(mcu.io, 0x25a08), 0u);
    EXPECT_EQ(read32(mcu.io, 0x25a40), 0u);
    EXPECT_EQ(read32(mcu.io, 0x25820), 0u);
    write32(ap.aw, 0x3828, 0x820);
    write32(ap.aw, 0x3828, 0x120);
    EXPECT_EQ(read32(mcu.io, 0x25820), 0x102u);
    EXPECT_EQ(read32(ap.aw, 0x3820) >> 16, 0x102u);
    write32(mcu.io, 0x25830, 0x100);
    write32(mcu.io, 0x25834, 0);
    write32(mcu.io, 0x25828, 0x810);
    EXPECT_EQ(read32(ap.aw, 0x3a08), 0x100u);
    EXPECT_EQ(read32(ap.aw, 0x3830), 0x10001u);
    write32(mcu.io, 0x25828, 0x811);
    EXPECT_EQ(read32(ap.aw, 0x3a08), 0u);
    write32(ap.aw, 0x3828, 0x821);
    EXPECT_EQ(read32(mcu.io, 0x25820), 2u);
    transfer(mcu.io, 0x25828, tlm::TLM_WRITE_COMMAND, 0x810, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    transfer(mcu.io, 0x25828, tlm::TLM_WRITE_COMMAND, 0x31, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    transfer(mcu.io, 0x25a00, tlm::TLM_WRITE_COMMAND, 0, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    EXPECT_EQ(read32(mcu.io, 0x25824), read32(ap.aw, 0x3824));
    EXPECT_EQ(read32(mcu.io, 0x25498), read32(ap.aw, 0x3098));
    EXPECT_EQ(read32(mcu.io, 0x25498), read32(mcu.io, 0x24010));
    EXPECT_EQ(read32(mcu.io, 0x2549c), read32(ap.aw, 0x309c));
    write32(mcu.io, 0x24000, 1);
    write32(mcu.io, 0x24018, 100);
    EXPECT_EQ(read32(mcu.io, 0x24018), 100u);
    EXPECT_EQ(read32(mcu.io, 0x24004), 0u);
    EXPECT_EQ(read32(mcu.io, 0x24038), 0u);
    const auto before = read32(mcu.io, 0x24010);
    sc_core::sc_start(80, sc_core::SC_NS);
    EXPECT_EQ(read32(mcu.io, 0x24010) - before, 10u);
    EXPECT_FALSE(mcu.system_irq.read());
    write32(mcu.io, 0x24018, 8);
    write32(mcu.io, 0x24038, 2);
    write32(mcu.io, 0x24004, 1);
    sc_core::sc_start(63, sc_core::SC_NS);
    EXPECT_FALSE(mcu.system_irq.read());
    EXPECT_FALSE(mcu.cycle_irq.read());
    write32(mcu.io, 0x24038, 1); // Cancel the earlier GPU deadline.
    sc_core::sc_start(2, sc_core::SC_NS);
    EXPECT_TRUE(mcu.system_irq.read());
    EXPECT_FALSE(mcu.cycle_irq.read());
    write32(mcu.io, 0x24000, 0);
    EXPECT_FALSE(mcu.system_irq.read());
    sc_core::sc_start(31, sc_core::SC_NS);
    EXPECT_TRUE(mcu.cycle_irq.read());
    write32(mcu.io, 0x24004, 0);
    EXPECT_FALSE(mcu.cycle_irq.read());
    write32(mcu.io, 0x24004, 1);
    transfer(mcu.io, 0x24000, tlm::TLM_WRITE_COMMAND, 2, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    transfer(mcu.io, 0x254fc, tlm::TLM_READ_COMMAND, 0, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    auto ring = [&] {
        live.csf_doorbell->write(true);
        live.csf_doorbell->write(false);
    };
    ring();
    EXPECT_EQ(read32(mcu.io, 0x20080), 1u);
    EXPECT_EQ(read32(mcu.io, 0x20000), 0u);
    EXPECT_FALSE(mcu.db_irq.read());
    write32(mcu.io, 0x20280, 1);
    EXPECT_TRUE(mcu.db_irq.read());
    EXPECT_EQ(read32(mcu.io, 0x20000), 1u);
    write32(mcu.io, 0x20180, 2);
    EXPECT_TRUE(mcu.db_irq.read());
    write32(mcu.io, 0x20180, 1);
    EXPECT_FALSE(mcu.db_irq.read());
    ring();
    EXPECT_TRUE(mcu.db_irq.read());
    constexpr uint32_t clean = 1u << 17;
    live.csf_queue_db->write(4);
    live.csf_queue_db->write(0);
    EXPECT_EQ(read32(mcu.io, 0x20080), 5u);
    write32(mcu.io, 0x20300, 1);
    EXPECT_FALSE(mcu.db_irq.read());
    write32(mcu.io, 0x20280, 4);
    EXPECT_TRUE(mcu.db_irq.read());
    write32(mcu.io, 0x20180, 4);
    EXPECT_FALSE(mcu.db_irq.read());
    EXPECT_EQ(read32(mcu.io, 0x20080), 1u);
    EXPECT_EQ(read32(mcu.io, 0x25420), 0u);
    write32(mcu.io, 0x25430, 0x823304);
    EXPECT_EQ(read32(mcu.io, 0x25420), clean);
    EXPECT_EQ(read32(mcu.io, 0x2542c), 0u);
    EXPECT_FALSE(mcu.gpu_irq.read());
    write32(mcu.io, 0x25428, clean);
    EXPECT_TRUE(mcu.gpu_irq.read());
    EXPECT_EQ(read32(mcu.io, 0x2542c), clean);
    EXPECT_EQ(read32(ap.aw, 0x3020) & clean, 0u);
    write32(mcu.io, 0x25424, clean);
    EXPECT_EQ(read32(mcu.io, 0x25420), 0u);
    EXPECT_FALSE(mcu.gpu_irq.read());
    EXPECT_EQ(read32(ap.aw, 0x3100) >> 31, 0u);
    write32(mcu.io, 0x25430, 0x10);
    EXPECT_EQ(read32(ap.aw, 0x3100) >> 31, 1u);
    transfer(mcu.io, 0x25430, tlm::TLM_WRITE_COMMAND, 0xff, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    transfer(mcu.io, 0x22000, tlm::TLM_READ_COMMAND, 0, tlm::TLM_BURST_ERROR_RESPONSE, 2);
    transfer(mcu.shared, 0xfffe, tlm::TLM_READ_COMMAND, 0, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    // No AS0 page table: a spurious firmware IRQ must not complete boot.
    write32(mcu.io, 0x1000, 1u << 31);
    sc_core::sc_start(1, sc_core::SC_NS);
    EXPECT_EQ(read32(ap.aw, 0x3104), 3u);
    EXPECT_EQ(read32(ap.aw, 0x1000), 0u);
    write32(ap.aw, 0x3100, 0);
    sc_core::sc_start(1, sc_core::SC_NS);
    EXPECT_TRUE(mcu.reset.read());
    EXPECT_FALSE(mcu.db_irq.read());
    write32(ap.aw, 0x3100, 1);
    sc_core::sc_start(1, sc_core::SC_NS);
    EXPECT_EQ(read32(mcu.io, 0x22000), 0u);
    EXPECT_EQ(read32(mcu.io, 0x22608), 0u);
    EXPECT_EQ(read32(mcu.io, 0x20080), 0u);
    EXPECT_EQ(read32(mcu.io, 0x20200), 0u);
    EXPECT_EQ(read32(mcu.io, 0x25428), 0u);
    EXPECT_EQ(read32(mcu.io, 0x24000), 0u);
    EXPECT_EQ(read32(mcu.io, 0x24004), 0u);
    sc_core::sc_start(900, sc_core::SC_NS);
    EXPECT_FALSE(mcu.system_irq.read());
    EXPECT_FALSE(mcu.cycle_irq.read());
    EXPECT_EQ(read32(mcu.io, 0x25830), 0u);
    write32(mcu.io, 0x1000, 1u << 31);
    write32(ap.aw, 0x3828, 0x31);
    sc_core::sc_start(1, sc_core::SC_NS);
    EXPECT_TRUE(mcu.reset.read());
    EXPECT_EQ(read32(ap.aw, 0x3104), 0u);
    EXPECT_EQ(read32(ap.aw, 0x1000), 0u);
    // With no MCU interface, an uncancelled submission raises a GPU fault.
    write32(gpu.pc, 0x100, 0xf0030);
    write32(gpu.pc, 0x100, 0x21);
    write32(gpu.aw, 0x80000, 0);
    EXPECT_EQ(read32(gpu.aw, 0x3020), 0u);
    write32(gpu.aw, 0x3828, 0x31);
    sc_core::sc_start(1, sc_core::SC_NS);
    EXPECT_EQ(read32(gpu.aw, 0x3020), 0u);
    write32(gpu.aw, 0x3028, 1u << 19);
    write32(gpu.aw, 0x80000, 0);
    EXPECT_FALSE(gpu.aw_irq.read());
    sc_core::sc_start(1, sc_core::SC_NS);
    EXPECT_EQ(read32(gpu.aw, 0x3020), 1u << 19);
    EXPECT_TRUE(gpu.aw_irq.read());

    EXPECT_STREQ(am.pc_irq[0].name(), "am.pc_irq_0");
    EXPECT_STREQ(am.rg_irq[3].name(), "am.rg_irq_3");
    auto discover = [](Driver::Socket& port, unsigned base) {
        EXPECT_EQ(read32(port, base + 4), 0x0f0e0005u);
        EXPECT_EQ(read32(port, base + 8), 0x04041004u);
        EXPECT_EQ(read32(port, base + 12), 1u);
        EXPECT_EQ(read32(port, base + 16), 8u);
        EXPECT_EQ(read32(port, base + 24), 0x01010101u);
        for (unsigned off : {0, 20, 28, 32, 36}) EXPECT_EQ(read32(port, base + off), 0u);
    };
    discover(d.sys, 0);
    discover(d.sys, 0x10000);
    for (unsigned i = 0; i < 4; ++i) {
        discover(d.pc, i << 16);
        discover(d.rg, i << 16);
        EXPECT_EQ(read32(d.pc, (i << 16) + 0x60), 0xf00u);
        for (unsigned off : {0x40, 0x44, 0x48})
            EXPECT_EQ(read32(d.rg, (i << 16) + off), i ? 0u : off == 0x48 ? 0xffffu : 0xfu);
    }

    // System probe masks interrupts, polls RESET_COMPLETED, then clears both halves.
    write32(d.sys, 0xc4, 0x10);
    EXPECT_EQ(read32(d.sys, 0x40), 2u);
    EXPECT_FALSE(d.system_irq.read());
    write32(d.sys, 0x58, 6);
    write32(d.sys, 0x5c, 0);
    EXPECT_TRUE(d.system_irq.read());
    write32(d.sys, 0xc4, 0xfe);
    write32(d.sys, 0x48, 2);
    write32(d.sys, 0x4c, 0);
    EXPECT_EQ(read32(d.sys, 0x70), 4u);
    EXPECT_TRUE(d.system_irq.read());
    write32(d.sys, 0x48, 4);
    EXPECT_FALSE(d.system_irq.read());
    for (unsigned base = 0x1000; base <= 0x4000; base += 0x1000) {
        EXPECT_EQ(read32(d.sys, base + 0x200), 1u);
        for (unsigned off : {0x300, 0x304, 0x310, 0x314, 0x318, 0x410, 0x45c}) {
            write32(d.sys, base + off, 1);
            EXPECT_EQ(read32(d.sys, base + off), 1u);
        }
    }

    // Split RG0 resources, including the highest AW nibble, then restore.
    write32(d.sys, 0x10044, 0x10);
    write32(d.sys, 0x10048, 0x10);
    write32(d.sys, 0x10084, 0x10000000);
    EXPECT_EQ(read32(d.rg, 0x40), 0xdu);
    EXPECT_EQ(read32(d.rg, 0x10044), 2u);
    EXPECT_EQ(read32(d.rg, 0x10048), 0x8000u);
    write32(d.rg, 0x10088, 0x10000);
    write32(d.rg, 0x1010c, 42); // AW0 belongs to RG0.
    EXPECT_TRUE(d.rg_irq[1].read());
    write32(d.rg, 0x10084, 0x10000);
    EXPECT_FALSE(d.rg_irq[1].read());
    write32(d.pc, 0x10048, 0x48);
    write32(d.pc, 0x10100, 0x10030); // slice 0 unavailable in RG1
    EXPECT_EQ(read32(d.pc, 0x1004c), 0x40u);
    EXPECT_EQ(read32(d.pc, 0x10060), 0xf00u);
    write32(d.pc, 0x10044, 0x40);
    write32(d.sys, 0x10048, 4); // nonexistent RG
    EXPECT_EQ(read32(d.sys, 0x10048), 0x10u);
    EXPECT_TRUE(d.system_irq.read());
    write32(d.sys, 0xc4, 0x11);
    write32(d.sys, 0x48, 2);

    // Match the bare-metal partition sequence. AW masks are managed by the
    // driver. Opening an individual window is a separate PC command.
    write32(d.pc, 0x48, 0x48);
    write32(d.pc, 0x100, 0xf0030);
    EXPECT_EQ(read32(d.pc, 0x60), 0xf0000u);
    EXPECT_TRUE(d.pc_irq[0].read());
    write32(d.pc, 0x48, 0);
    EXPECT_FALSE(d.pc_irq[0].read());
    EXPECT_EQ(read32(d.pc, 0x40), 8u);
    write32(d.pc, 0x48, 8);
    EXPECT_TRUE(d.pc_irq[0].read());
    write32(d.pc, 0x44, 8);
    EXPECT_FALSE(d.pc_irq[0].read());
    write32(d.pc, 0x10100, 0x10030);
    EXPECT_EQ(read32(d.pc, 0x10040), 0x40u);
    EXPECT_EQ(read32(d.pc, 0x10060), 0xf00u);
    write32(d.pc, 0x100, 0xf21);
    EXPECT_EQ(read32(d.pc, 0x60), 0xff700u);
    write32(d.pc, 0x100, 0x31);
    EXPECT_EQ(read32(d.pc, 0x60), 0xff700u);
    write32(d.pc, 0x100, 0x20);
    write32(d.pc, 0x100, 0x31);
    EXPECT_EQ(read32(d.pc, 0x60), 0xf00u);
    write32(d.pc, 0x100, 0xf0030);

    for (uint64_t addr : {0x101ULL, 0x40000ULL, 0xffffffffffffffffULL})
        transfer(d.pc, addr, tlm::TLM_WRITE_COMMAND, 0x31, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    transfer(d.sys, 0x20000, tlm::TLM_READ_COMMAND, 0, tlm::TLM_ADDRESS_ERROR_RESPONSE);
    transfer(d.pc, 0x100, tlm::TLM_WRITE_COMMAND, 0x31, tlm::TLM_BURST_ERROR_RESPONSE, 2);
    transfer(d.pc, 0x100, tlm::TLM_WRITE_COMMAND, 0x31, tlm::TLM_COMMAND_ERROR_RESPONSE, 4, true);
    transfer(d.pc, 0x100, tlm::TLM_WRITE_COMMAND, 0x31,
             tlm::TLM_BYTE_ENABLE_ERROR_RESPONSE, 4, false, true);
    EXPECT_EQ(transfer(d.pc, 0x60, tlm::TLM_READ_COMMAND, 0, tlm::TLM_OK_RESPONSE, 4, true),
              0xf0000u);
    EXPECT_TRUE(d.pc_irq[0].read());
    // Submit a v15 MOV/MOV/IADD_IMM/STORE shader with a non-demo immediate.
    auto upload = [&](unsigned offset, uint64_t word) {
        write32(d.aw, 0x10000 + offset, uint32_t(word));
        write32(d.aw, 0x10004 + offset, word >> 32);
    };
    auto dispatch = [&](unsigned expected) {
        write32(d.aw, 12, 1);
        EXPECT_TRUE(d.aw_irq.read());
        EXPECT_EQ(read32(d.aw, 16), expected);
        write32(d.aw, 16, expected);
        EXPECT_FALSE(d.aw_irq.read());
    };
    EXPECT_EQ(read32(d.aw, 0), 0x31534351u);
    write32(d.aw, 20, 15);
    write32(d.aw, 8, 7);
    upload(0,  0x0108000000000200ULL);
    upload(8,  0x0209000001000000ULL);
    upload(16, 0x0110000000000103ULL);
    upload(24, 0x0225000000000001ULL);
    upload(32, 0x0226000000000001ULL);
    upload(40, 0x0227000000000001ULL);
    upload(48, 0x0400000000000001ULL);
    upload(0x100, 0x00300018);
    upload(0x108, 0x400);
    upload(0x200, 0x800);
    upload(0x400, 0x0061080000200000ULL);
    upload(0x408, 0x0061090000200001ULL);
    upload(0x410, 0x006d0a0000002ac0ULL);
    upload(0x418, 0x3f200a9900000008ULL);
    dispatch(1);
    EXPECT_EQ(read32(d.aw, 0x10800), 42u);

    // Fetch the same stream via TLM, then retry after a read-only output fault.
    for (unsigned i = 0; i < 3; ++i)
        d.words[512 * i] = (d.base + (i + 1) * 4096) | 3;
    d.words[1536] = (d.base + 0x10000) | 0x443;
    d.words[1537] = (d.base + 0x11000) | 0x4c3;
    for (unsigned i = 0; i < 0x420; i += 8)
        d.words[(0x10000 + i) / 8] = read32(d.aw, 0x10000 + i) |
                                      (uint64_t(read32(d.aw, 0x10004 + i)) << 32);
    d.words[0x10200 / 8] = 0x1000;
    write32(d.aw, 20, 31);
    write32(d.aw, 24, uint32_t(d.base));
    write32(d.aw, 28, d.base >> 32);
    dispatch(16);
    EXPECT_EQ(read32(d.aw, 32), 0x3cbu);
    EXPECT_EQ(read32(d.aw, 36), 0x1000u);
    EXPECT_EQ(d.words[0x11000 / 8], 0u);
    d.words[1537] &= ~0x80ULL;
    dispatch(1);
    EXPECT_EQ(d.words[0x11000 / 8], 42u);
    EXPECT_EQ(read32(d.aw, 32), 0u);
    d.reads = d.writes = 0;
    dispatch(1);
    EXPECT_EQ(d.reads, 0u);
    EXPECT_EQ(d.writes, 1u); // Read-only DMI cannot authorize stores.
    d.ram->invalidate_direct_mem_ptr(d.base, d.base + sizeof(d.words) - 1);
    dispatch(1);
    EXPECT_GT(d.reads, 0u);
    EXPECT_EQ(d.writes, 2u);
    write32(d.aw, 24, 0);
    write32(d.aw, 28, 0);
    upload(0x200, 0x10000);
    dispatch(4);
    upload(0x400, UINT64_MAX);
    dispatch(4);
    write32(d.aw, 4, 65528);
    dispatch(2);
    write32(d.pc, 0x100, 0x21);
    dispatch(8);
    write32(d.pc, 0x100, 0x20);
    write32(d.aw, 12, 1);
    EXPECT_TRUE(d.aw_irq.read());
    d.reset->write(true);
    d.reset->write(false);
    EXPECT_FALSE(d.aw_irq.read());
    EXPECT_EQ(read32(d.aw, 0x10800), 0u);
    EXPECT_FALSE(d.pc_irq[0].read());
    EXPECT_FALSE(d.system_irq.read());
    EXPECT_EQ(read32(d.pc, 0x60), 0xf00u);
    EXPECT_EQ(read32(d.pc, 0x40), 0u);
    EXPECT_EQ(read32(d.pc, 0x48), 0u);
    EXPECT_EQ(read32(d.rg, 0x48), 0xffffu);
}
}

int sc_main(int argc, char* argv[])
{
    cci_utils::consuming_broker broker("global_broker");
    cci_register_broker(broker);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
