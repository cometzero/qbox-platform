/* SPDX-License-Identifier: BSD-3-Clause */

ENTRY(_start)

SECTIONS
{
    . = 0;
    .text : { *(.text) }
    .data : { *(.data) }
}
