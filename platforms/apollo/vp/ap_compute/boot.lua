local AP_SHARED_SRAM_BASE = 0x00000000
local AP_SDS_MEM_SIZE = 0x00000DC0

local boot = {}

local AP_BOOT = {
    sds_reset_syndrome_offset = 0x00000050;
    reset_syndrome_system_reset_req = 0x00000008;
    bl2_offset = 0x00082000;
}

function boot.define(ctx, platform)
    local options = ctx.options

    local HOST_AP_SDS_REGION_DATA = {
        0x1007AA7A, AP_SDS_MEM_SIZE,
        0x01000001, 0x00000011, 0x00000000, 0x00000000,
        0x01000002, 0x00000011, 0x00000000, 0x00000000,
        0x01000003, 0x00000011, 0x00000000, 0x00000000,
        0x01000004, 0x00000011, 0x20000000, 0x00000003,
        0x01000005, 0x00000011, 0x00000000, 0x00000000,
        0x01000006, 0x00000011, 0x00000007, 0x00000000,
        0x01000009, 0x00000021, 0x00000000, 0x00000000,
        0x00000000, 0x00000000,
    }

    local HOST_AP_TRUSTED_NVCTR_DATA = {
        0x0000001F;
        0x000000DF;
    }

    assert(platform.ap_bl2_reset_loader == nil, "duplicate AP boot loader")
    if options.enable_ap_cpus then
        platform.ap_bl2_reset_loader = {
            moduletype = "loader";
            request_origin_id = ctx.request_context.origin.ap_loader;
            request_domain_id = ctx.request_context.domain.ap;
            request_capabilities = ctx.request_context.capability.boot_loader;
            request_secure = true;
            request_secure_valid = true;
            initiator_socket = {bind = "&system_router.target_socket"};
            -- BL2 text and data come from the authenticated RSE image.
            {
                address = (AP_SHARED_SRAM_BASE + AP_BOOT.sds_reset_syndrome_offset);
                data = {AP_BOOT.reset_syndrome_system_reset_req};
            };
            log_level = 0;
        }
    end

    platform.host_ap_shared_sram.map_file = options.host_ap_shared_sram_map_file
    platform.host_ap_shared_sram.shared_memory = options.host_sram_shared_memory_enabled(options.host_ap_shared_sram_map_file)
    platform.host_ap_shared_sram.shared_memory_prefix = "ra-aps-"
    platform.host_ap_shared_sram.init_mem = options.host_ap_shared_sram_map_file == ""

    platform.host_ap_bl2_header_sram.map_file = options.host_ap_bl2_header_sram_map_file
    platform.host_ap_bl2_header_sram.shared_memory = options.host_sram_shared_memory_enabled(options.host_ap_bl2_header_sram_map_file)
    platform.host_ap_bl2_header_sram.shared_memory_prefix = "ra-aph-"
    platform.host_ap_bl2_header_sram.init_mem = false

    platform.host_ap_flash.trace = options.boot_flash_trace
    platform.host_ap_flash.trace_limit = options.boot_flash_trace_limit
    platform.host_ap_flash.dmi_ranges = options.ap_flash_dmi_ranges
    platform.host_ap_flash.backing_file = options.flash_writeback and options.ap_flash or ""
    platform.host_ap_flash.defer_backing_write = true
    platform.host_ap_flash.defer_backing_flush_interval = options.flash_defer_backing_flush_interval
    platform.host_ap_flash.stats_file = options.ap_flash_stats_file
    platform.host_ap_flash.stats_interval = options.flash_stats_interval
    platform.host_ap_flash.load = {bin_file = options.ap_flash, offset = 0}

    platform.host_ap_shared_sram.load = {data = HOST_AP_SDS_REGION_DATA; offset = 0}
    platform.host_ap_trusted_nvctr.load = {data = HOST_AP_TRUSTED_NVCTR_DATA; offset = 0}
    for i = 0, options.AP_NUM_CPUS - 1 do
        local cpu = platform["ap_cpu_" .. i]
        if cpu then
            cpu.rvbar = AP_SHARED_SRAM_BASE + AP_BOOT.bl2_offset
        end
    end
end

return boot
