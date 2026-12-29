local SI_CL1_CPU_COUNT = 4
local SI_CL1_GIC_REDIST_REGIONS = {1; 1; 1; 1}
local SI_CL1_GIC_NUM_SPI = 960
local SI_CL1_SYSTEM_TIMER_SPI = 33 - 32
local SI_CL1_WATCHDOG_WS0_SPI = 36 - 32

local SI_CL1_GICR_SIZE = 0x00020000
local SI_CL1_GICR_STRIDE = 0x00020000
local SI_CL1_GICR0_BASE = 0x30260000
local SI_CL1_GICD_BASE = 0x30200000
local SI_CL1_GICD_SIZE = 0x00010000

local module = {}

function module.create(ctx, _runtime)

    local block = {}

    function block.define_interrupt_controller(
        ctx,
        platform,
        qemu_instance)
        assert(
            platform.si_cl1_gic == nil,
            "duplicate object: platform.si_cl1_gic")
        platform.si_cl1_gic = {
            moduletype = "arm_gicv3";
            has_multi_view = true;
            gic720ae = true;
            args = {qemu_instance};
            dist_iface = {
                address = 0x60200000;
                size = 0x200000;
                bind = "&si_gic_backend_router.initiator_socket";
            };
            redist_region = SI_CL1_GIC_REDIST_REGIONS;
            num_cpus = SI_CL1_CPU_COUNT;
            num_spi = SI_CL1_GIC_NUM_SPI;
            num_espi = 1024;
            num_eppi = 64;
        }
        for i = 0, SI_CL1_CPU_COUNT - 1 do
            platform.si_cl1_gic["redist_iface_" .. i] = {
                address = 0x61020000 + (i * SI_CL1_GICR_STRIDE);
                size = SI_CL1_GICR_SIZE;
                bind = "&si_gic_backend_router.initiator_socket";
            }
        end
    end

    -- Cfg2 exposes the second SYSCLK frame and watchdog in both SI
    -- address spaces. CL1 accesses the shared peripheral bus via CL0.
    function block.define_timers(ctx, platform)
        local function frame(address)
            return {address = address; size = 0x10000;
                    bind = "&si_cl0_router.initiator_socket"; priority = 0;}
        end
        platform.si_cl1_timer_bridge = {
            moduletype = "addrtr";
            mapped_base_addr = 0x2A6F0000;
            target_socket = {
                address = 0x2A6F0000; size = 0xC0000;
                bind = "&si_cl1_router.initiator_socket";
                relative_addresses = false;
            };
            initiator_socket = {bind = "&si_cl0_router.target_socket"};
        }
        platform.si_cl1_timer_cntbase = {
            moduletype = "host_gtimer";
            args = {"&platform.css_system_counter"};
            counter_base = true;
            target_socket = frame(0x2A7A0000);
            irq = {bind = "&si_gic_multiview.spi_in_" .. SI_CL1_SYSTEM_TIMER_SPI};
        }
        platform.si_cl1_watchdog = {
            moduletype = "zena_watchdog";
            clock_frequency = 125000000;
            control = frame(0x2A780000);
            refresh = frame(0x2A790000);
            ws0 = {bind = "&si_gic_multiview.spi_in_" .. SI_CL1_WATCHDOG_WS0_SPI};
            ws1 = {bind = "&host_reset_ctrl.si_cl1_watchdog_reset"};
        }
    end

    return block
end

return module
