-- SPDX-License-Identifier: BSD-3-Clause
local pack = string.pack
local function section(flags, va, first, last, size)
    return pack("<BBI2I4I4I4I4I4", 0, 24, 0, flags, va, va+(size or 4096), first, last)
end

local function check(bytes, valid, board, groups)
    local file = assert(io.tmpfile())
    file:write(bytes)
    local open, getenv = io.open, os.getenv
    os.getenv = function(key) assert(key == "TMEX_CSF_FIRMWARE"); return "fixture.bin" end
    io.open = function(path, mode) assert(path == "fixture.bin" and mode == "rb"); return file end
    local ok, err = pcall(assert(loadfile(apollo_dir.."apollo-tmex-csf.lua")), board, "fixture.bin", groups)
    os.getenv, io.open = getenv, open
    if io.type(file) == "file" then file:close() end
    assert(ok == valid, err or "malformed image accepted")
end

local header = pack("<I4I4I4I4I4", 0xc3f13a6e, 0, 4, 0, 116)
local vectors = section(1, 0, 116, 124, 16384)
local code = section(5, 0x800000, 124, 128)
local stack = section(0x80000003, 0x2000000, 0, 0)
local dynamic = section(0x10000003, 0x10000000, 0, 0)
local payload = pack("<I4I4I4", 0x2001000, 0x800001, 0)
local image = header..vectors..code..stack..dynamic..payload
check(image, true)
assert(platform.csf_cpu.moduletype == "cpu_arm_cortexM7")
assert((platform.manager.construction_priority or 0) <= platform.csf_qemu.construction_priority)
assert(platform.csf_ram_2.read_only and platform.csf_ram_2.load.bin_file_offset == 124)
assert(platform.csf_ram_2.load.bin_file_size == 4 and not platform.csf_ram_3.read_only)
assert(not platform.csf_ram_3.load and not platform.csf_ram_4)
check(image:sub(1, -2), false)
check(header..string.rep("\0", 96), false)
check(header..vectors..section(1, 0x800000, 124, 128)..stack..dynamic..payload, false)
check(header..vectors..code..stack..code..payload, false)
check(header..vectors..code..stack..dynamic..pack("<I4I4I4", 0x2001000, 0x800000, 0), false)

assert(platform.csf_cpu.start_in_reset == false)
local live = {tmex_am = {panthor = true}}
check(image, false, live)
local shared = section(0x40000003, 0x04000000, 0, 0, 65536)
check(header..vectors..code..stack..shared..payload, true, live)
assert(live.csf_cpu.start_in_reset and not live.csf_ram_1.read_only)
assert(live.csf_qemu.qemu_args:match("itcm%-size=16384"))
assert(live.tmex_am.csf_shared.address == 0x04000000 and not live.csf_ram_4)
assert(live.csf_io.job_irq.bind == "&tmex_am.csf_job_irq")
assert(live.tmex_am.csf_doorbell.bind == "&csf_io.doorbell")
assert(live.csf_io.doorbell_irq.bind == "&csf_cpu.irq_in_2")
assert(live.csf_io.gpu_irq.bind == "&csf_cpu.irq_in_0")
assert(live.csf_ram_1.init_mem and live.csf_ram_3.init_mem)
assert(live.csf_qemu.managed_start_in_reset_release)
assert(live.csf_resets.reset_out.bind ==
       "&csf_ram_1.reset;&csf_ram_3.reset;&csf_cpu.reset;&csf_qemu.reset")
check(header..section(1, 0, 116, 124)..code..stack..shared..payload, false, live)

assert(not live.tmex_am.csf_groups and not live.csf_io.engine)
local function group_image(flags, config)
    local offset = 20 + 9 * 24
    return pack("<I4I4I4I4I4", 0xc3f13a6e, 0, 4, 0, offset) ..
           section(1, 0, offset, offset+8, 16384) ..
           section(5, 0x800000, offset+8, offset+12) .. stack .. shared ..
           section(config or 0x20000009, 0x00404000, 0, 0, 16384) ..
           section(flags, 0x10000000, 0, 0, 0x08000000) ..
           section(0x5000001b, 0x18000000, 0, 0, 0x14040000) ..
           section(0xb000000b, 0x30000000, 0, 0, 0x08000000) ..
           section(0x9000000b, 0x50000000, 0, 0, 0x10000000) .. payload
end
local gpu = {tmex_am = {panthor = true}}
check(group_image(0xb000002b), false, {tmex_am = {panthor = true}}, true)
check(group_image(0xb000000b, 0x2000000b), false, {tmex_am = {panthor = true}}, true)
check(group_image(0xb000000b, 0x20000029), false, {tmex_am = {panthor = true}}, true)
check(group_image(0xb000000b), true, gpu, true)
assert(not platform.csf_qemu.icount_mips_shift and not live.csf_qemu.icount_mips_shift)
assert(gpu.csf_qemu.tcg_mode == "COROUTINE" and gpu.csf_qemu.sync_policy == "tlm2")
assert(gpu.csf_qemu.icount_mips_shift == 3)
assert(live.tmex_am.csf_shared.size == 65536 and not live.tmex_am.csf_config)
assert(gpu.tmex_am.csf_config.address == 0x00404000 and gpu.tmex_am.csf_config.size == 16384)
assert(gpu.tmex_am.csf_shared.size == 0x04000000)
assert(gpu.tmex_am.csf_groups.address == 0x18000000)
assert(gpu.tmex_am.csf_window.size == 0x04000000)
assert(gpu.csf_io.group_irq.bind == "&tmex_am.csf_group_irq")
for i, irq in ipairs({18, 19, 20, 21}) do
    assert(gpu.tmex_am["csf_stream_irq_" .. (i - 1)].bind == "&csf_cpu.irq_in_" .. irq)
end
for i, irq in ipairs({12, 14, 16}) do
    assert(gpu.tmex_am["csf_iter_irq_" .. (i - 1)].bind == "&csf_cpu.irq_in_" .. irq)
end
assert(not live.tmex_am.csf_stream_irq_0 and not live.tmex_am.csf_iter_irq_0)
assert(gpu.tmex_am.csf_queue_db.bind == "&csf_io.queue_doorbell")
assert(gpu.tmex_am.csf_retire_irq.bind == "&csf_cpu.irq_in_3")
assert(gpu.csf_io.system_irq.bind == "&csf_cpu.irq_in_6")
assert(gpu.csf_io.cycle_irq.bind == "&csf_cpu.irq_in_7")
assert(not live.csf_io.system_irq and not live.csf_io.cycle_irq)
