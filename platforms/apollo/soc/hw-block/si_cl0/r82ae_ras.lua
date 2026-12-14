-- SPDX-License-Identifier: BSD-3-Clause
-- SI0 sees one CL0 and four CL1 cluster-utility error record pages.
return function(platform)
    assert(not platform.si_r82ae_ras, "duplicate object: platform.si_r82ae_ras")
    local ras = {
        moduletype = "r82ae_ras";
        fault_socket = {bind = "&si_cl0_fmu.device_fault_socket"};
        log_level = 0;
    }
    for index = 0, 4 do
        ras["core_" .. index] = {
            address = index == 0 and 0x28020000 or 0x28820000 + (index - 1) * 0x100000;
            size = 0x1000;
            bind = "&si_cl0_router.initiator_socket";
            priority = 0;
        }
    end
    platform.si_r82ae_ras = ras
end
