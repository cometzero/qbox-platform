-- SPI constants are socket indices; PPI constants are architectural INTIDs.
local SI_CL1_UART_SPI = 39 - 32

local SI_CL1_UART_BASE = 0x2A410000
local SI_CL1_UART_SIZE = 0x00010000

local module = {}

function module.create(ctx, _runtime)


    local block = {}

    function block.define(ctx, platform)
        -- The standalone Zephyr profile has a single, unbanked GIC.
        local spi_input = platform.si_gic_multiview and
            "&si_gic_multiview.spi_in_" or "&si_cl1_gic.spi_in_"
        assert(
            platform.si_cl1_uart == nil,
            "duplicate object: platform.si_cl1_uart")
        platform.si_cl1_uart = {
            moduletype = "Pl011";
            dylib_path = "uart-pl011";
            target_socket = {
                address = SI_CL1_UART_BASE;
                size = SI_CL1_UART_SIZE;
                bind = "&si_cl1_router.initiator_socket";
            };
            irq = {bind = spi_input .. SI_CL1_UART_SPI};
        }
    end

    return block
end

return module
