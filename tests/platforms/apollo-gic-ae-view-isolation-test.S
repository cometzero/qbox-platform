/* SPDX-License-Identifier: BSD-3-Clause */

.text
.global _start

_start:
    msr daifset, #0xf
    ldr x10, =0x80000000
    adr x0, vectors
    msr vbar_el3, x0
    mov x0, #0xf
    msr icc_sre_el3, x0
    isb
    mov x0, #1
    msr icc_sre_el1, x0
    isb
    mov x0, #0xff
    msr icc_pmr_el1, x0
    mov x0, #1
    msr icc_igrpen0_el1, x0
    mrs x0, mpidr_el1
    and x0, x0, #0xff
    cbnz x0, secondary
    ldr x11, =0x20800000
    ldr x12, =0x21000000
    ldr x13, =0x2008002c
    mov w0, #1
    str w0, [x13]
    ldr x13, =0x200c002c
    mov w0, #2
    str w0, [x13]
    ldr x13, =0x20880014
    str wzr, [x13]
    ldr x13, =0x210c0014
    str wzr, [x13]
    mov w0, #0x11
    ldr x13, =0x20000000
    str w0, [x13]
    str w0, [x11]
    str wzr, [x12]
    ldr x13, =0x2000f618
    ldr w0, =0x240000
    str w0, [x13]
    mov w0, #0x80
    strb w0, [x11, #0x469]
    strb w0, [x12, #0x46a]
    ldr w0, =0x80000
    str w0, [x11, #0xc18]
    ldr w0, =0x200000
    str w0, [x12, #0xc18]
    mov x0, #1
    str x0, [x11, #0x6348]
    ldr x0, =0x80000000
    str x0, [x12, #0x6350]
    mov w0, #0x200
    str w0, [x11, #0x10c]
    str w0, [x11, #0x20c]
    mov w0, #0x400
    str w0, [x12, #0x10c]
    str w0, [x12, #0x20c]
    ldr x13, =0x20890400
    mov w0, #0x80
    strb w0, [x13, #3]
    ldr x13, =0x210d0400
    strb w0, [x13, #3]
    ldr x13, =0x20890100
    mov w0, #8
    str w0, [x13]
    ldr x13, =0x210d0100
    str w0, [x13]
    dsb sy
    mov x20, #1
    bl stage
    mrs x0, icc_iar0_el1
    cmp x0, #1023
    b.ne failed
    str xzr, [x11, #0x6348]
    dsb sy
    mov x4, #0xffff
own_spi:
    mrs x0, icc_iar0_el1
    cmp x0, #105
    b.eq own_seen
    cmp x0, #1023
    b.ne failed
    subs x4, x4, #1
    b.ne own_spi
    b failed
own_seen:
    msr icc_eoir0_el1, x0
    mov w0, #0x11
    str w0, [x12]
    mov w0, #0x400
    str w0, [x12, #0x20c]
    dsb sy
    mov x20, #2
    bl stage
    mov x0, #106
    msr icc_dir_el1, x0
    dsb sy
    ldr w0, [x12, #0x30c]
    tst w0, #0x400
    b.eq failed
    mov x20, #3
    bl stage
    ldr x0, =0x03000002
    msr icc_sgi0r_el1, x0
    dsb sy
    mov x20, #4
    bl stage
    ldr x0, =0x10003000000
    msr icc_sgi0r_el1, x0
    dsb sy
    mov x20, #5
    bl stage
    ldr x0, =0x03000001
    msr icc_sgi0r_el1, x0
    dsb sy
    mov x4, #0xffff
own_sgi:
    mrs x0, icc_iar0_el1
    cmp x0, #3
    b.eq success
    cmp x0, #1023
    b.ne failed
    subs x4, x4, #1
    b.ne own_sgi
    b failed
success:
    msr icc_eoir0_el1, x0
    mov x0, #1
    str x0, [x10, #24]
stop:
    wfi
    b stop
stage:
    str x20, [x10]
    mov x4, #0xffff
wait_ack:
    ldr x0, [x10, #8]
    cmp x0, x20
    b.eq acked
    subs x4, x4, #1
    b.ne wait_ack
    b failed
acked:
    ret
secondary:
    mov x20, #0
secondary_wait:
    ldr x0, [x10]
    cmp x0, x20
    b.eq secondary_wait
    mov x20, x0
    cmp x20, #3
    b.eq deactivate
    cmp x20, #2
    b.eq get_spi
    mov x4, #1024
foreign_absent:
    mrs x0, icc_iar0_el1
    cmp x0, #1023
    b.ne failed
    subs x4, x4, #1
    b.ne foreign_absent
    b secondary_ack
get_spi:
    mov x4, #0xffff
irq_poll:
    mrs x0, icc_iar0_el1
    cmp x0, #106
    b.eq secondary_ack
    cmp x0, #1023
    b.ne failed
    subs x4, x4, #1
    b.ne irq_poll
    b failed
deactivate:
    mov x0, #106
    msr icc_eoir0_el1, x0
secondary_ack:
    str x0, [x10, #16]
    str x20, [x10, #8]
    cmp x20, #5
    b.eq stop
    b secondary_wait
failed:
    str x0, [x10, #32]
    mov x0, #2
    str x0, [x10, #24]
    b stop
.balign 2048
vectors:
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
    b failed
.balign 128
