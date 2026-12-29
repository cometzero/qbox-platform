-- SPDX-License-Identifier: BSD-3-Clause
-- RD-Aspen host NIs programmed by RSE BL2. Addresses are on the output
-- side of the ATUs and must reach the gates without translation to offsets.
local ni = {}

local function bridge(platform, name, source, destination, address, size, priority)
    platform[name] = {
        moduletype = "addrtr";
        mapped_base_addr = address;
        target_socket = {
            address = address; size = size; priority = priority;
            relative_addresses = false; bind = "&" .. source .. ".initiator_socket";
        };
        initiator_socket = {bind = "&" .. destination .. ".target_socket"};
        log_level = 0;
    }
end

local function bank(platform, name, topology, address, router)
    local nci = "host_ni710ae_" .. name
    platform[nci] = {
        moduletype = "host_ni710ae_nci"; topology = topology;
        target_socket = {
            address = address; size = 0x100000; priority = 0;
            bind = "&" .. router .. ".initiator_socket";
        };
        log_level = 0;
    }
    bridge(platform, "ap_to_" .. nci, "ap_router", router, address, 0x100000, 0)
end

-- Each entry describes one hardware APU. Aliases share the same programmed
-- region table; the gates on different master ports reference that same NCI.
local peripheral = {
    {name = "gic", nci = "sysctrl", offset = 0x18000,
     address = 0x20000000, size = 0x08000000};
    {name = "peripherals", nci = "peripheral", offset = 0x8000,
     address = 0, size = 0x08000000, aliases = {
         uart_watchdog_sid = {address = 0x1a400000; size = 0xb0000};
         timer = {address = 0x1a800000; size = 0x70000};
     }};
}
local smd = {
    {name = "ap_expansion", nci = "smd", offset = 0x1b000,
     address = 0, size = 0x100000000, aliases = {
         cluster_utility = {address = 0x140000000; size = 0xec0000000};
     }};
    {name = "smb_expansion", nci = "smd", offset = 0x27000,
     address = 0x20000d8000000, size = 0x8000000};
    {name = "smb_sram", nci = "smd", offset = 0x1d000,
     address = 0x2000060000000, size = 0x100000};
}

local function gated_view(platform, name, port, windows, destination)
    platform[name] = {moduletype = "router"; log_level = 0}
    -- The system physical address space is 52 bits. Regions outside these
    -- interfaces continue to downstream decode. Router priority also clips DMI.
    bridge(platform, name .. "_other", name, destination, 0, 0x10000000000000, 20)
    for _, w in ipairs(windows) do
        platform[name .. "_" .. w.name] = {
            moduletype = "host_ni710ae_apu_gate";
            nci = "host_ni710ae_" .. w.nci; apu_offset = w.offset; apuid = port.id;
            alt_domain = port.alt_domain; alt_apuid = port.alt_apuid;
            target_socket = {
                address = w.address; size = w.size; aliases = w.aliases;
                priority = 0; relative_addresses = false;
                bind = "&" .. name .. ".initiator_socket";
            };
            initiator_socket = {bind = "&" .. destination .. ".target_socket"};
            log_level = 0;
        }
    end
    return "&" .. name .. ".target_socket"
end

function ni.connect_ap_cmn(cmn)
    cmn.ap_socket = {
        address = 0x100000000; size = 0x10000000; priority = 0;
        bind = "&ap_router.initiator_socket";
    }
    cmn.pmu_irq = {bind = "&ap_gic.spi_in_17"}
end

function ni.connect(ctx, platform)
    bank(platform, "sysctrl", 5, 0x11000000, "system_router")
    bank(platform, "peripheral", 6, 0x12000000, "system_router")
    for cluster = 0, 3 do
        bank(platform, "dsu" .. cluster, 7, 0x140e20000 + cluster * 0x4000000, "system_router")
    end
    bank(platform, "smd", 8, 0x20000d3020000, "smd_router")
    if ctx.config.si_cl0.si_ni_trace then
        for _, nci in ipairs({platform.host_ni710ae_smd, platform.host_ni710ae_peripheral}) do
            nci.trace = true
            nci.trace_limit = 4096
        end
    end
    platform.host_ni710ae_sysctrl.fmu_error_socket = {bind = "&si_cl0_ni710ae_sys_ctrl.error_socket"}
    platform.host_ni710ae_smd.fmu_error_socket = {bind = "&si_cl0_ni710ae_smd.error_socket"}

    -- RSE, SI, AP and SMB expansion are hardware ingress IDs, independent
    -- of the originating CPU index. The ATU supplies the translated PAS.
    local ports = {
        {name = "rse", atu = "rse_atu_regs", id = 62};
        -- CL0_MM and CL1_MM share the SI ATU but enter the SI NI at ASNI 0 and 2.
        {name = "si", atu = "host_si_atu", id = 32,
         alt_domain = ctx.request_context.domain.si_cl1, alt_apuid = 34};
        {name = "ap", atu = "host_ap_atu", id = 0};
        {name = "smb", atu = "host_smdexp2smd_atu", id = 16};
    }
    for _, port in ipairs(ports) do
        local p = "ni_" .. port.name .. "_peripheral"
        gated_view(platform, p, port, peripheral, "system_router")
        local upstream = gated_view(platform, "ni_" .. port.name .. "_smd", port, smd, p)
        if platform[port.atu].initiator_socket then
            platform[port.atu].initiator_socket.bind = upstream
        end
    end

    -- SI can cache only the HIPC backing store, and only with a forced
    -- Secure ATU output and RW permission for both masters at both endpoints.
    local hipc = platform.host_ap_bl2_header_sram
    if hipc and platform.host_si_atu.translation_socket and ctx.options.atu_dmi and ctx.options.host_memory_dmi then
        local ram = hipc.target_socket
        platform.host_si_atu.secure_dmi_window = {ram.address, ram.address + ram.size - 1}
        platform.host_si_atu.enable_dmi = true
        platform.ni_si_smd_ap_expansion.secure_atu_dmi = true
        platform.ni_si_peripheral_peripherals.secure_atu_dmi = true
    end

    -- The host-side targets for UARTs, watchdogs, SID and timers live in
    -- the AP peripheral decoder, alongside the existing GIC and SRAM bridges.
    bridge(platform, "system_to_ap_uart_wdog", "system_router", "ap_router", 0x1a400000, 0xb0000, 0)
    bridge(platform, "system_to_ap_timer", "system_router", "ap_router", 0x1a800000, 0x70000, 0)

    -- Direct AP accesses reach the peripheral NI first. Traffic targeting
    -- an AP ATU window subsequently enters the SMD fabric at the AP port.
    local ap = gated_view(platform, "ni_ap_direct", {id = 0}, peripheral, "ap_router")
    -- The direct Cortex-A720AE port has a fixed APUID and only Secure/Non-secure PAS.
    platform.ni_ap_direct_peripherals.dual_pas_dmi = ctx.options.host_memory_dmi
    local cmn = platform.si_cl0_cmn_cyprus
    if cmn and ctx.options.enable_ap_cpus then
        ni.connect_ap_cmn(cmn)
        local low = platform.host_ap_dram1.target_socket
        local high = platform.host_ap_dram2.target_socket
        cmn.dma_origin = ctx.request_context.origin.ap_global_peripheral
        cmn.dram_in = {
            address = low.address; size = low.size; priority = 0;
            aliases = {dram2 = {address = high.address; size = high.size}};
            relative_addresses = false;
            bind = "&ni_ap_direct.initiator_socket";
        }
        cmn.dram_out = {bind = "&ap_router.target_socket"}
    end
    for i = 0, ctx.options.AP_NUM_CPUS - 1 do
        local cpu = platform["ap_cpu_" .. i]
        if cpu then cpu.mem.bind = ap end
    end
    local initiators = {
        ap_global_peripheral_initiator = "global_initiator";
        ap_gpex_0 = "bus_master"; ap_pcie_epc = "local_master";
        ap_smmu_0 = "dma"; ap_smmu_lti00 = "downstream_socket";
        dma350_0 = "initiator_socket"; dma350_1 = "initiator_socket";
    }
    for name, socket in pairs(initiators) do
        local device = platform[name]
        if device and device[socket] and device[socket].bind == "&ap_router.target_socket" then
            device[socket].bind = ap
        end
    end
    for cluster = 0, 3 do
        platform["si_cl0_smcf_ap_cluster_mgi_" .. cluster].dma.bind = ap
    end
end

return ni
