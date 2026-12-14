local AP_GIC_FMU_BASE = 0x20000D2500000
local AP_GIC_FAULT_SPI = 348 - 32
local AP_GIC_ERROR_SPI = 349 - 32
local AP_FMU_CL0_BASE = 0x1D000000
local AP_REGISTER_WINDOW_SIZE = 0x00010000
local AP_FMU_CL1_BASE = 0x1D100000
local AP_FMU_CL2_BASE = 0x1D200000
local AP_FMU_CL3_BASE = 0x1D300000
local AP_SBIST_CLUSTER0_BASE = 0x140100000
local AP_SI_CL0_FMU_BASE = 0x2A510000
local AP_SBIST_SIZE = 0x00100000

local safety = {}

function safety.define(ctx, platform)
    local options = ctx.options
    if options.enable_ap_cpus then
        -- GICT reports directly to SI CL0. FMU faults use System FMU bank 1.
        local gic = platform.ap_gic_multiview
        gic.ras_fault = {bind = "&si_cl0_gic.spi_in_" .. AP_GIC_FAULT_SPI}
        gic.ras_error = {bind = "&si_cl0_gic.spi_in_" .. AP_GIC_ERROR_SPI}
        gic.fmu_error_socket = {bind = "&ap_gic_fmu.error_socket"}
        assert(platform.ap_gic_fmu == nil, "duplicate Apollo object")
        platform.ap_gic_fmu = {
            moduletype = "zena_device_fmu";
            clock_period_ns = 8;
            parent_bank = 1;
            parent_critical_record = 78;
            parent_non_critical_record = 77;
            target_socket = {
                address = AP_GIC_FMU_BASE;
                size = AP_REGISTER_WINDOW_SIZE;
                bind = "&smd_router.initiator_socket";
            };
            fault_socket = {bind = "&si_cl0_fmu.device_fault_socket"};
            log_level = 0;
        }
    end

    assert(platform.ap_cl0_ni710ae_fmu == nil, "duplicate Apollo object")
    if options.enable_ap_cpus then
        platform.ap_cl0_ni710ae_fmu = {
            moduletype = "zena_ni710ae_fmu";
            node_index = 0xb;
            parent_bank = 1;
            parent_critical_record = 3;
            parent_non_critical_record = 1;
            parent_fault_record = 2;
            target_socket = {
                address = AP_FMU_CL0_BASE;
                size = AP_REGISTER_WINDOW_SIZE;
                bind = "&system_router.initiator_socket";
            };
            fault_socket = {bind = "&si_cl0_fmu.device_fault_socket"};
            log_level = 0;
        }
    end

    assert(platform.ap_cl1_ni710ae_fmu == nil, "duplicate Apollo object")
    if options.enable_ap_cpus then
        platform.ap_cl1_ni710ae_fmu = {
            moduletype = "zena_ni710ae_fmu";
            node_index = 0xb;
            parent_bank = 1;
            parent_critical_record = 18;
            parent_non_critical_record = 16;
            parent_fault_record = 17;
            target_socket = {
                address = AP_FMU_CL1_BASE;
                size = AP_REGISTER_WINDOW_SIZE;
                bind = "&system_router.initiator_socket";
            };
            fault_socket = {bind = "&si_cl0_fmu.device_fault_socket"};
            log_level = 0;
        }
    end

    assert(platform.ap_cl2_ni710ae_fmu == nil, "duplicate Apollo object")
    if options.enable_ap_cpus then
        platform.ap_cl2_ni710ae_fmu = {
            moduletype = "zena_ni710ae_fmu";
            node_index = 0xb;
            parent_bank = 1;
            parent_critical_record = 33;
            parent_non_critical_record = 31;
            parent_fault_record = 32;
            target_socket = {
                address = AP_FMU_CL2_BASE;
                size = AP_REGISTER_WINDOW_SIZE;
                bind = "&system_router.initiator_socket";
            };
            fault_socket = {bind = "&si_cl0_fmu.device_fault_socket"};
            log_level = 0;
        }
    end

    assert(platform.ap_cl3_ni710ae_fmu == nil, "duplicate Apollo object")
    if options.enable_ap_cpus then
        platform.ap_cl3_ni710ae_fmu = {
            moduletype = "zena_ni710ae_fmu";
            node_index = 0xb;
            parent_bank = 1;
            parent_critical_record = 48;
            parent_non_critical_record = 46;
            parent_fault_record = 47;
            target_socket = {
                address = AP_FMU_CL3_BASE;
                size = AP_REGISTER_WINDOW_SIZE;
                bind = "&system_router.initiator_socket";
            };
            fault_socket = {bind = "&si_cl0_fmu.device_fault_socket"};
            log_level = 0;
        }
    end

    if options.enable_ap_cpus then
        for cluster = 0, 3 do
            assert(platform["ap_sbist_cluster" .. cluster] == nil, "duplicate Apollo object")
            platform["ap_sbist_cluster" .. cluster] = {
                moduletype = "apollo_sbist";
                cpu_base = cluster * 4;
                fmu_base = AP_SI_CL0_FMU_BASE;
                target_socket = {
                    address = AP_SBIST_CLUSTER0_BASE + (cluster * 0x04000000);
                    size = AP_SBIST_SIZE;
                    bind = "&system_router.initiator_socket";
                    priority = 0;
                };
                fmu_initiator = {bind = "&si_cl0_router.target_socket"};
                log_level = 0;
            }
        end
    end
end

return safety
