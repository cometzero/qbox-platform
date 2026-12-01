/* SPDX-License-Identifier: BSD-3-Clause */

.text
.global _start

// Register offsets and values written to each CPU's test result slot.
.equ RECORD_STAGE,  0x00
.equ RECORD_MPIDR,  0x08
.equ RECORD_COUNT,  0x10
.equ RECORD_CVAL,   0x18
.equ RECORD_CTL,    0x20
.equ RECORD_IAR,    0x28
.equ RECORD_EOI,    0x30
.equ RECORD_RESUME, 0x38

.equ STAGE_BOOT,             1
.equ STAGE_GIC_READY,        2
.equ STAGE_TIMER_PROGRAMMED, 3
.equ STAGE_WFI_ENTRY,        4
.equ STAGE_ISR,              5
.equ STAGE_EOI,              6
.equ STAGE_RESUME,           7
.equ STAGE_UNEXPECTED,       8

.equ PHYS_TIMER_INTID, 30
.equ TIMER_INTID,      81

_start:
    msr daifset, #0xf
    mrs x0, mpidr_el1
    ubfx x20, x0, #8, #8
    cmp x20, #3
    b.hi unexpected_early

    ldr x21, mmio_addr
    lsl x1, x20, #6
    add x21, x21, x1
    str x0, [x21, #RECORD_MPIDR]
    mov x0, #STAGE_BOOT
    str x0, [x21, #RECORD_STAGE]

    ldr x11, gicd_base
    ldr x14, gicr_base
    ldr x0, gicr_stride
    mul x0, x20, x0
    add x14, x14, x0
    add x12, x14, #0x10000
    ldr x13, timer_frame0

    ldr w0, [x14, #0x14]
    bic w0, w0, #2
    str w0, [x14, #0x14]
wait_children_awake_el3:
    ldr w0, [x14, #0x14]
    tst w0, #4
    b.ne wait_children_awake_el3

    ldr x0, =0x40000000
    str w0, [x12, #0x80]
    str w0, [x12, #0x100]

    cbnz x20, distributor_done_el3
    mov x0, #0x32
    str w0, [x11]
    ldr x0, =0x00020000
    str w0, [x11, #0x88]
    str w0, [x11, #0x108]
distributor_done_el3:
    mov x0, #1
    msr icc_sre_el3, x0
    isb

    ldr x0, =el1_entry
    msr elr_el3, x0
    ldr x0, =0x3c5
    msr spsr_el3, x0
    ldr x0, =0x501
    msr scr_el3, x0
    isb
    eret

el1_entry:
    msr spsel, #1
    adr x0, vectors
    msr vbar_el1, x0
    isb

    mov x0, #1
    msr icc_sre_el1, x0
    isb
    mov x0, #0xff
    msr icc_pmr_el1, x0
    mov x0, #1
    msr icc_igrpen1_el1, x0
    isb

    mov x0, #STAGE_GIC_READY
    str x0, [x21, #RECORD_STAGE]

    ldr x15, =0x20000
    lsl x0, x20, #3
    add x0, x15, x0
    mov x1, #1
    str x1, [x0]
    dmb sy
    cbnz x20, wait_release
wait_all_ready:
    ldr x0, [x15, #0]
    ldr x1, [x15, #8]
    ldr x2, [x15, #16]
    ldr x3, [x15, #24]
    and x0, x0, x1
    and x0, x0, x2
    and x0, x0, x3
    cbz x0, wait_all_ready
    mov x0, #1
    str x0, [x15, #0x100]
    dmb sy
    b released
wait_release:
    ldr x0, [x15, #0x100]
    cbz x0, wait_release
released:

    ldr x22, mmio_phase_flag
    cbnz x22, mmio_phase
    mrs x0, cntpct_el0
    ldr x1, timer_ticks
    add x1, x0, x1
    msr cntp_cval_el0, x1
    mov x2, #1
    msr cntp_ctl_el0, x2
    isb
    mrs x0, cntpct_el0
    str x0, [x21, #RECORD_COUNT]
    mrs x0, cntp_cval_el0
    str x0, [x21, #RECORD_CVAL]
    mrs x0, cntp_ctl_el0
    str x0, [x21, #RECORD_CTL]
    mov x0, #STAGE_TIMER_PROGRAMMED
    str x0, [x21, #RECORD_STAGE]
mmio_phase:
    mov x0, #STAGE_WFI_ENTRY
    str x0, [x21, #RECORD_STAGE]
    msr daifclr, #2
    isb
idle:
    wfi
    mov x0, #STAGE_RESUME
    str x0, [x21, #RECORD_STAGE]
    mov x0, #1
    str x0, [x21, #RECORD_RESUME]
    b idle

.balign 2048
vectors:
    b unexpected
.balign 128
    b unexpected
.balign 128
    b unexpected
.balign 128
    b unexpected
.balign 128
    b unexpected
.balign 128
    b irq_handler
.balign 128
    b unexpected
.balign 128
    b unexpected
.balign 128
    b unexpected
.balign 128
    b unexpected
.balign 128
    b unexpected
.balign 128
    b unexpected
.balign 128
    b unexpected
.balign 128
    b unexpected
.balign 128
    b unexpected
.balign 128
    b unexpected

irq_handler:
    mrs x0, icc_iar1_el1
    str x0, [x21, #RECORD_IAR]
    mov x1, #STAGE_ISR
    str x1, [x21, #RECORD_STAGE]
    cbnz x22, expect_spi
    cmp x0, #PHYS_TIMER_INTID
    b.ne unexpected
    msr cntp_ctl_el0, xzr
    b complete_irq
expect_spi:
    cmp x0, #TIMER_INTID
    b.ne unexpected
    str wzr, [x13, #0x2c]
complete_irq:
    msr icc_eoir1_el1, x0
    mov x1, #STAGE_EOI
    str x1, [x21, #RECORD_STAGE]
    mov x1, #1
    str x1, [x21, #RECORD_EOI]
    eret

unexpected:
    mov x0, #STAGE_UNEXPECTED
    str x0, [x21, #RECORD_STAGE]
unexpected_loop:
    wfi
    b unexpected_loop

unexpected_early:
    wfi
    b unexpected_early

// Patched in this order by load_firmware_binary before any CPU starts.
.data
.balign 8
mmio_addr:       .quad 0
gicd_base:       .quad 0
gicr_base:       .quad 0
gicr_stride:     .quad 0
timer_frame0:    .quad 0
mmio_phase_flag: .quad 0
timer_ticks:     .quad 0
