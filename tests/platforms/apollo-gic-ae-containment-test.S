/* SPDX-License-Identifier: BSD-3-Clause */

.text
.global _start

_start:
    msr daifset, #0xf
    ldr x10, =0x80000000
    ldr x11, =0x20800000
    ldr x12, =0x20880000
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
    ldr x13, =0x2008002c
    mov w0, #1
    str w0, [x13]
    ldr w0, [x12, #0x14]
    bic w0, w0, #2
    str w0, [x12, #0x14]
    mov x4, #0xffff
wake:
    ldr w0, [x12, #0x14]
    tst w0, #4
    b.eq awake
    subs x4, x4, #1
    b.ne wake
    b failed
awake:
    mov w0, #0x11
    ldr x13, =0x20000000
    str w0, [x13]
    str w0, [x11]
    ldr x13, =0x2000f618
    ldr w0, =0x40000
    str w0, [x13]
    mov w5, #0x200
    str wzr, [x11, #0x8c]
    str wzr, [x11, #0xd0c]
    mov w0, #0x80
    strb w0, [x11, #0x469]
    ldr w0, =0x80000
    str w0, [x11, #0xc18]
    str xzr, [x11, #0x6348]
    str w5, [x11, #0x10c]
    str w5, [x11, #0x20c]
    dsb sy
    isb
    mov x4, #0xffff
first_irq:
    mrs x0, icc_iar0_el1
    cmp x0, #105
    b.eq first_seen
    cmp x0, #1023
    b.ne failed
    subs x4, x4, #1
    b.ne first_irq
    b failed
first_seen:
    str x0, [x10]
    msr icc_eoir0_el1, x0
    dsb sy
    isb

    ldr x13, =0x2000e20c
    str w5, [x13]
    ldr x13, =0x2000e10c
    ldr w0, [x13]
    cmp w0, w5
    b.ne failed
    str w5, [x11, #0x10c]
    dsb sy
    isb
    mov x4, #1024
contained:
    mrs x0, icc_iar0_el1
    cmp x0, #1023
    b.ne failed
    subs x4, x4, #1
    b.ne contained
    str x0, [x10, #8]

    ldr x13, =0x2000f20c
    str w5, [x13]
    ldr x13, =0x2000f618
    ldr w0, =0x40000
    str w0, [x13]
    ldr x13, =0x2000e10c
    str w5, [x13]
    ldr w0, [x13]
    cbnz w0, failed
    ldr w0, [x11, #0x10c]
    tst w0, w5
    b.ne failed
    str wzr, [x11, #0x8c]
    str wzr, [x11, #0xd0c]
    mov w0, #0x80
    strb w0, [x11, #0x469]
    ldr w0, =0x80000
    str w0, [x11, #0xc18]
    str xzr, [x11, #0x6348]
    str w5, [x11, #0x10c]
    str w5, [x11, #0x20c]
    dsb sy
    isb
    mov x4, #0xffff
recovered_irq:
    mrs x0, icc_iar0_el1
    cmp x0, #105
    b.eq recovered
    cmp x0, #1023
    b.ne failed
    subs x4, x4, #1
    b.ne recovered_irq
    b failed
recovered:
    str x0, [x10, #16]
    msr icc_eoir0_el1, x0
    ldr x13, =0x2000f618
    ldr w0, =0x50000
    str w0, [x13]
    mov w0, #0x80
    strb w0, [x11, #0x468]
    mov w0, #0x100
    str w0, [x11, #0x10c]
    ldr x13, =0x2002e800
    mov w0, #104
    str w0, [x13]
    ldr x13, =0x20020088
    mov w0, #8
    str w0, [x13]
    ldr x13, =0x2000ea08
    ldr x0, =0x8000000080018000
    str x0, [x13]
    dsb sy
    mov x4, #0xffff
ras_irq:
    mrs x0, icc_iar0_el1
    cmp x0, #104
    b.eq ras_seen
    cmp x0, #1023
    b.ne failed
    subs x4, x4, #1
    b.ne ras_irq
    b failed
ras_seen:
    str x0, [x10, #40]
    ldr x13, =0x20020090
    mov w1, #-1
    str w1, [x13]
    dsb sy
    msr icc_eoir0_el1, x0
    isb
    mrs x0, icc_iar0_el1
    str x0, [x10, #48]
    cmp x0, #1023
    b.ne failed
    mov x0, #1
    str x0, [x10, #24]
done:
    wfi
    b done
failed:
    str x0, [x10, #32]
    mov x0, #2
    str x0, [x10, #24]
    b done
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
