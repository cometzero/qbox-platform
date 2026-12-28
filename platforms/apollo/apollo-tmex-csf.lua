-- SPDX-License-Identifier: BSD-3-Clause
-- Load the same Cortex-M7 in isolation or on a private Linux GPU bus.
-- The loader follows Panthor am/panthor_fw.c and panthor_fw_common.h.
local board, path, groups = ...
local live = type(board) == "table"
if not live then
    path = assert(os.getenv("TMEX_CSF_FIRMWARE"), "set TMEX_CSF_FIRMWARE")
    platform = {moduletype = "ContainerDeferModulesConstruct", quantum_ns = 10000,
                manager = {moduletype = "QemuInstanceManager"}}
    board = platform
end
local fw = assert(io.open(path, "rb"))
local length = assert(fw:seek("end"))
fw:seek("set")
local magic, major, size = string.unpack("<I4xxxxxBxxxxxxI4", assert(fw:read(20)))
assert(magic == 0xc3f13a6e and major == 0, "invalid AM firmware header")
assert(size >= 20 and size <= length and size % 4 == 0, "invalid AM table size")

board.csf_router = {moduletype = "router"}
board.csf_qemu = {
    moduletype = "QemuInstance",
    args = {live and "&platform.ap_qemu_inst_mgr" or "&platform.manager", "AARCH64"},
    construction_priority = live and -298 or 0,
    managed_start_in_reset_release = live,
}
board.csf_cpu = {
    moduletype = "cpu_arm_cortexM7", args = {"&platform.csf_qemu"},
    mem = {bind = "&csf_router.target_socket"}, pmsav7_dregion = 16,
    start_in_reset = live,
}
board.csf_io = {
    moduletype = "tmex_csf_mcu",
    target_socket = {address = 0x40000000, size = 0x40000, bind = "&csf_router.initiator_socket"},
}
if live then
    assert(board.tmex_am and board.tmex_am.panthor, "TMEx CSF requires native Panthor")
    if groups then
        -- Keep the M7 and its timer IRQs on the SystemC thread. A separate
        -- host vCPU can fall behind successive timer expiries and starve DB0.
        -- One system-timer tick per instruction is a scheduling convention.
        board.csf_qemu.sync_policy = "tlm2"
        board.csf_qemu.tcg_mode = "COROUTINE"
        board.csf_qemu.icount_mips_shift = 3
        board.csf_io.engine = {bind = "&tmex_am.csf_engine"}
        board.csf_io.system_irq = {bind = "&csf_cpu.irq_in_6"}
        board.csf_io.cycle_irq = {bind = "&csf_cpu.irq_in_7"}
        board.tmex_am.csf_window = {address = 0x08000000, size = 0x04000000,
                                     bind = "&csf_router.initiator_socket"}
        board.tmex_am.csf_queue_db = {bind = "&csf_io.queue_doorbell"}
        board.tmex_am.csf_retire_irq = {bind = "&csf_cpu.irq_in_3"}
        for i = 0, 2 do
            board.tmex_am["csf_iter_irq_" .. i] = {bind = "&csf_cpu.irq_in_" .. (12 + 2 * i)}
        end
        for i = 0, 3 do
            board.tmex_am["csf_stream_irq_" .. i] = {bind = "&csf_cpu.irq_in_" .. (18 + i)}
        end
        board.csf_io.group_irq = {bind = "&tmex_am.csf_group_irq"}
    end
    board.csf_io.power = {bind = "&tmex_am.csf_power"}
    board.csf_io.job_irq = {bind = "&tmex_am.csf_job_irq"}
    board.csf_io.doorbell_irq = {bind = "&csf_cpu.irq_in_2"}
    board.csf_io.gpu_irq = {bind = "&csf_cpu.irq_in_0"}
    board.tmex_am.csf_doorbell = {bind = "&csf_io.doorbell"}
    board.tmex_am.csf_reset = {bind = "&csf_resets.reset_in"}
    board.tmex_am.csf_io_reset = {bind = "&csf_io.reset"}
end

local ranges, stack, reset = {}
local reset_targets = {}
-- arch15.14 non-protected dynamic sections, translated through the live AS0.
local dynamic = {
    [0x10000000] = {"csf_private", 0x18000000},
    [0x18000000] = {"csf_groups", 0x2c040000},
    [0x30000000] = {"csf_context", 0x38000000},
    [0x50000000] = {"csf_hw", 0x60000000},
}
local function section(data)
    local flags, base, limit, first, last = string.unpack("<I4I4I4I4I4", data)
    assert(flags & 0x0fffffc0 == 0 and limit >= base and (base | limit) & 4095 == 0,
           "invalid AM section")
    assert(first <= last and last <= length and last-first <= limit-base, "invalid AM file range")
    -- PROT needs a protected heap. DYNAMIC requires the live AP allocator.
    if base == limit or flags & 0x20 ~= 0 then return end
    if flags & 0x10000000 ~= 0 then
        if live and groups then
            local spec = dynamic[base]
            assert(spec and limit == spec[2] and flags & 7 == 3 and first == last
                   and not board.tmex_am[spec[1]], "invalid AM dynamic mapping")
            board.tmex_am[spec[1]] = {address = base, size = limit-base,
                                      bind = "&csf_router.initiator_socket"}
        end
        return
    end
    assert(limit <= 0x08000000 and flags & 1 ~= 0, "outside static MCU memory")
    assert(not groups or limit <= 0x04000000 or base == 0x04000000, "overlaps AS0 shared memory")
    assert(base ~= 0x04000000 or flags & 0x40000000 ~= 0, "AM interface must be shared")
    for _, r in ipairs(ranges) do
        assert(limit <= r.base or base >= r.limit, "overlapping AM sections")
    end
    local writable = flags & 2 ~= 0
    local ram = {
        moduletype = "gs_memory", read_only = not writable,
        target_socket = {address = base, size = limit-base, bind = "&csf_router.initiator_socket"},
    }
    if last > first then
        assert(first >= size, "AM payload overlaps table")
        ram.load = {bin_file = path, bin_file_offset = first, bin_file_size = last-first, offset = 0}
    end
    if base == 0 then
        assert(limit == 0x4000, "expected 16 KiB ITCM")
        -- The vector image seeds local ITCM. The MCU copies code here after enabling it.
        ram.read_only = false
        board.csf_qemu.qemu_args = "-d guest_errors -global armv7m_nvic.itcm-size=" .. limit
        assert(last-first >= 8, "missing reset vector")
        local pos = fw:seek()
        fw:seek("set", first)
        stack, reset = string.unpack("<I4I4", assert(fw:read(8)))
        fw:seek("set", pos)
    end
    ranges[#ranges+1] = {base = base, limit = limit, writable = writable,
                         executable = flags & 4 ~= 0, initialized = base + last-first}
    if live and groups and base == 0x00404000 then
        -- Panthor patches trace buffer addresses in this section before boot.
        assert(limit == 0x00408000 and flags & 7 == 1, "invalid AM trace configuration")
        board.tmex_am.csf_config = ram.target_socket
    elseif live and base == 0x04000000 then
        -- Panthor populates the real interface pages in GPU address space 0.
        assert(limit == 0x04010000 and writable, "invalid AM shared mapping")
        board.tmex_am.csf_shared = ram.target_socket
        if groups then board.tmex_am.csf_shared.size = 0x04000000 end
    else
        local name = "csf_ram_" .. #ranges
        board[name] = ram
        if live and not ram.read_only then
            ram.init_mem = true
            reset_targets[#reset_targets+1] = "&" .. name .. ".reset"
        end
    end
end

while fw:seek() < size do
    local kind, n, attr = string.unpack("<BBI2", assert(fw:read(4)))
    assert(n >= 4 and n % 4 == 0 and fw:seek()+n-4 <= size, "invalid AM entry size")
    local data = fw:read(n-4)
    if kind == 0 then
        assert(n >= 24, "truncated AM section")
        section(data)
    elseif kind == 5 or kind > 8 then
        assert(attr & 0x8000 ~= 0, "unknown mandatory AM entry")
    end
end
fw:close()
assert(stack and stack % 4 == 0 and reset & 1 == 1, "invalid Cortex-M reset vector")
local valid_stack, valid_pc = false, false
for _, r in ipairs(ranges) do
    if r.writable and stack > r.base and stack <= r.limit then valid_stack = true end
    if r.executable and reset > r.base and reset < r.initialized then valid_pc = true end
end
assert(valid_stack and valid_pc, "unmapped Cortex-M reset state")
assert(not live or board.tmex_am.csf_shared, "missing AM shared mapping")
if live then
    if groups then
        assert(board.tmex_am.csf_config, "missing AM trace configuration")
        for _, spec in pairs(dynamic) do
            assert(board.tmex_am[spec[1]], "missing AM dynamic mapping")
        end
    end
    -- Restore overwritten ITCM vectors and local data before the next CPU reset.
    reset_targets[#reset_targets+1] = "&csf_cpu.reset"
    -- HALT and SUSPEND can leave IRQ 2 active in the private NVIC.
    reset_targets[#reset_targets+1] = "&csf_qemu.reset"
    board.csf_resets = {moduletype = "reset_fanout",
                        reset_out = {bind = table.concat(reset_targets, ";")}}
end
print("TMEx CSF: " .. #ranges .. " static mappings, Cortex-M7 " ..
      (live and "awaiting MCU_CONTROL" or "isolated reset"))
