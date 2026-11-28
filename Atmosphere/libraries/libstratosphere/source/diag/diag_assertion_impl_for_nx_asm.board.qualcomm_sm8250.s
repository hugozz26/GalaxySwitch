/*
 * Copyright (c) Atmosphère-NX
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/* ams::diag::impl::FatalErrorByResultForNx(Result value) */
.section    .text._ZN3ams4diag4impl23FatalErrorByResultForNxENS_6ResultE, "ax", %progbits
.global     _ZN3ams4diag4impl23FatalErrorByResultForNxENS_6ResultE
.type       _ZN3ams4diag4impl23FatalErrorByResultForNxENS_6ResultE, %function
.balign 0x10
_ZN3ams4diag4impl23FatalErrorByResultForNxENS_6ResultE:
    /* Save registers */
    stp     x27, x28, [sp, #-0x20]!
    stp     x29, x30, [sp, #0x10]
    mov     x29, sp

    /* Save Result value */
    mov     w28, w0

    /* Allocate buffer on stack for message */
    sub     sp, sp, #48

    /* Build string: "[FATAL] Result: 0x00000000\n" (27 bytes) */
    adr     x0, .Lstr_fatal_prefix
    mov     x1, sp
    ldp     x2, x3, [x0]
    stp     x2, x3, [x1]
    ldr     w2, [x0, #16]
    str     w2, [x1, #16]

    /* Convert w28 (Result) to 8 hex chars at offset 18..25 */
    mov     w4, w28
    add     x1, sp, #25
    mov     w5, #8
.Lhex_loop:
    and     w6, w4, #0xF
    cmp     w6, #10
    blt     1f
    add     w6, w6, #('A' - 10)
    b       2f
1:  add     w6, w6, #'0'
2:  strb    w6, [x1], #-1
    lsr     w4, w4, #4
    subs    w5, w5, #1
    b.ne    .Lhex_loop

    /* Add newline and null terminator at offset 26, 27 */
    mov     w6, #'\n'
    strb    w6, [sp, #26]
    mov     w6, #0
    strb    w6, [sp, #27]

    /* Call svcOutputDebugString (svc #0x27) */
    mov     x0, sp
    mov     x1, #27
    svc     #0x27

    /* Restore stack buffer */
    add     sp, sp, #48

    /* Inline ams::diag::impl::PrepareAbort() */
    mrs     x27, tpidrro_el0
    cbz     x27, 3f
    strh    wzr, [x27, #0x100]
    ldrh    w27, [x27, #0x102]
    cbz     w27, 3f
    svc     #0x36

3:  /* Put magic std::abort values into x27/x28. */
    mov     x28, #0xcafe
    movk    x28, #0xdead, lsl#16
    movk    x28, #0xf00d, lsl#32
    movk    x28, #0xa55a, lsl#48
    mov     x27, #8

    /* Abort */
4:
    str     x28, [x27]
    nop
    b       4b

.section .rodata
.Lstr_fatal_prefix:
    .ascii "[FATAL] Result: 0x\0\0"
