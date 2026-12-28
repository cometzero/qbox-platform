local SI_CL1_SRAM_BASE = 0x140000000
local HOST_SI_CL1_CL_UTIL_BASE = 0x4000028800000
local SI_CL1_SCMI_SHMEM_BASE = 0x48000000

local HOST_SI_CL1_SRAM_PHYS_BASE = 0x4000140000000
local HOST_SI_SRAM_WINDOW_SIZE = 0x01000000
local HOST_SI_CL_UTIL_SIZE = 0x00800000
local SI_CL1_SRAM_SIZE = 0x00800000
local SI_CL1_SCMI_SHMEM_SIZE = 0x00001000

local module = {}

function module.create(ctx, _runtime)
    local host_si_sram_dmi = ctx.options.host_si_sram_dmi

    local block = {}

    function block.define_host(ctx, platform)
        assert(
            platform.host_si_cl1_sram == nil,
            "duplicate object: platform.host_si_cl1_sram")
        platform.host_si_cl1_sram = {
            moduletype = "gs_memory";
            dmi_allow = host_si_sram_dmi;
            target_socket = {
                address = HOST_SI_CL1_SRAM_PHYS_BASE;
                size = HOST_SI_SRAM_WINDOW_SIZE;
                bind = "&system_router.initiator_socket";
            };
            log_level = 0;
        }

        assert(
            platform.host_si_cl1_cub == nil,
            "duplicate object: platform.host_si_cl1_cub")
        platform.host_si_cl1_cub = {
            moduletype = "gs_memory";
            target_socket = {
                address = HOST_SI_CL1_CL_UTIL_BASE;
                size = HOST_SI_CL_UTIL_SIZE;
                bind = "&system_router.initiator_socket";
                priority = 20;
            };
            init_mem = true;
            log_level = 0;
        }
    end

    function block.define(ctx, platform)
        assert(
            platform.si_cl1_sram == nil,
            "duplicate object: platform.si_cl1_sram")
        -- Direct Zephyr boot has no RSE or host address space.
        if platform.host_si_cl1_sram then
            platform.si_cl1_sram = {
                -- The RSE writes this same LLRAM through the host aperture.
                -- gs_memory accepts offsets. Limit local DMI to the SI window.
                moduletype = "addrtr";
                mapped_base_addr = 0;
                initiator_socket = {bind = "&host_si_cl1_sram.target_socket"};
                target_socket = {
                    relative_addresses = false;
                    address = SI_CL1_SRAM_BASE;
                    size = SI_CL1_SRAM_SIZE;
                    bind = "&si_cl1_router.initiator_socket";
                };
                log_level = 0;
            }
        else
            platform.si_cl1_sram = {
                moduletype = "gs_memory";
                target_socket = {
                    address = SI_CL1_SRAM_BASE;
                    size = SI_CL1_SRAM_SIZE;
                    bind = "&si_cl1_router.initiator_socket";
                };
                log_level = 0;
            }
        end

        assert(
            platform.si_cl1_scmi_shmem == nil,
            "duplicate object: platform.si_cl1_scmi_shmem")
        platform.si_cl1_scmi_shmem = {
            moduletype = "gs_memory";
            target_socket = {
                address = SI_CL1_SCMI_SHMEM_BASE;
                size = SI_CL1_SCMI_SHMEM_SIZE;
                bind = "&si_cl1_router.initiator_socket";
            };
            init_mem = true;
            log_level = 0;
        }
    end

    return block
end

return module
