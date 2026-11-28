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

/* For some reason GAS doesn't know about it, even with .cpu cortex-a57 */
#define cpuactlr_el1 s3_1_c15_c2_0
#define cpuectlr_el1 s3_1_c15_c2_1

#define LOAD_IMMEDIATE_32(reg, val)                \
    mov  reg, #(((val) >> 0x00) & 0xFFFF);         \
    movk reg, #(((val) >> 0x10) & 0xFFFF), lsl#16

.section    .crt0.text.start, "ax", %progbits
.global     _start
_start:
    b _main
__metadata_begin:
    .ascii "MLD0"                     /* Magic */
__metadata_target_firmware:
    .word  0xCCCCCCCC                 /* Target Firmware. */
__metadata_reserved:
    .word  0xCCCCCCCC                 /* Reserved. */
_main:
    /* === DIAG STRIPE 5: Cyan = KernelLdr _main entered === */
    /* Y=300, 30 rows tall */
    ldr x5, =(0x9C000000 + 1080 * 300 * 4)
    ldr x6, =0xFF00FFFF              /* Cyan */
    ldr x7, =32400                   /* 1080 * 30 pixels */
diag5_ldr:
    str w6, [x5], #4
    subs x7, x7, #1
    b.ne diag5_ldr

    /* KernelLdr_Main(uintptr_t kernel_base_address, KernelMap *kernel_map, uintptr_t ini1_base_address); */
    adr x18, _start
    adr x16, __external_references
    ldr x17, [x16, #0x8] /* bss end */
    ldr x16, [x16, #0x0] /* bss start */
    add x16, x16, x18
    add x17, x17, x18
    clear_bss:
        cmp x16, x17
        b.cs clear_bss_done
        str xzr, [x16],#0x8
        b clear_bss
    clear_bss_done:
    adr x17, __external_references
    ldr x17, [x17, #0x10] /* stack top */
    add sp, x17, x18

    /* Stack is now set up, so save important state. */
    sub sp, sp, #0x30
    stp x0, x1, [sp, #0x00]
    stp x2, x30, [sp, #0x10]
    stp xzr, xzr, [sp, #0x20]

#ifdef ATMOSPHERE_BOARD_NINTENDO_NX
    /* Get the target firmware. */
    /* On Qualcomm SM8250 (S20), there is no Exosphere secure monitor,     */
    /* so we skip the SMC call and hardcode target firmware to 17.0.0.      */
    /* Original NX code would do: smc #1 with 0xC3000004 to query Exosphere */
    LOAD_IMMEDIATE_32(w1, 0x11000000)  /* TargetFirmware_17_0_0 */

    /* Store the target firmware. */
    adr x0, __metadata_target_firmware
    str w1, [x0]
#endif

    /* Apply relocations and call init array for KernelLdr. */
    adr x0, _start
    adr x1, __external_references
    ldr x1, [x1, #0x18] /* .dynamic. */
    add x1, x0, x1

    /* branch to ams::kern::init::Elf::ApplyRelocations(uintptr_t, const ams::kern::init::Elf::Elf64::Dyn *); */
    bl _ZN3ams4kern4init3Elf16ApplyRelocationsEmPKNS2_5Elf643DynE

    /* branch to ams::kern::init::Elf::CallInitArrayFuncs(uintptr_t, uintptr_t) */
    adr x2, _start
    adr x1, __external_references
    ldr x0, [x1, #0x20] /* init_array_start */
    ldr x1, [x1, #0x28] /* init_array_end */
    add x0, x0, x2
    add x1, x1, x2
    bl _ZN3ams4kern4init3Elf18CallInitArrayFuncsEmm

    /* Setup system registers, for detection of errors during init later. */
    msr tpidr_el1, xzr
    msr cntv_cval_el0, xzr
    adr x0, __external_references
    adr x1, _start
    ldr x0, [x0,  #0x30]
    add x0, x1, x0
    msr vbar_el1, x0
    isb

    ldr x0,     [sp, #0x00]
    ldr x1,     [sp, #0x08]
    ldr x2,     [sp, #0x10]

    bl _ZN3ams4kern4init6loader4MainEmPNS1_12KernelLayoutEm
    str x0, [sp, #0x00]

    /* Get ams::kern::init::loader::AllocateKernelInitStack(). */
    bl _ZN3ams4kern4init6loader23AllocateKernelInitStackEv
    str x0, [sp, #0x20]


    /* Call ams::kern::init::loader::GetFinalState() */
    bl _ZN3ams4kern4init6loader13GetFinalStateEv

    /* X0 is now the saved state. */
    /* We will return this to the kernel. */

    /* Get return parameters for the kernel. */
    ldr x3, [sp, #0x18] /* x3 = Physical return address in kernel */
    ldr x1, [sp, #0x00] /* x1 = Relocated kernel base address diff (virt - phys) */

    /* Setup stack, and return to the kernel. */
    ldr x2, [sp, #0x20]
    mov sp, x2

    /* === DIAGNOSTIC Y=580: Cyan immediately before br x3 in kernel_ldr === */
    stp x0, x1, [sp, #-16]!
    stp x2, x3, [sp, #-16]!
    LOAD_IMMEDIATE_32(x8, (0x9C000000 + 1080 * 580 * 4))
    LOAD_IMMEDIATE_32(w9, 0xFF00FFFF)   /* Cyan (Y=580) */
    mov x10, #(1080 * 10)
1:  str w9, [x8], #4
    subs x10, x10, #1
    b.ne 1b
    ldp x2, x3, [sp], #16
    ldp x0, x1, [sp], #16

    br  x3

#ifdef ATMOSPHERE_BOARD_NINTENDO_NX
.global     _ZN3ams4kern17GetTargetFirmwareEv
.type       _ZN3ams4kern17GetTargetFirmwareEv, %function
_ZN3ams4kern17GetTargetFirmwareEv:
    adr x0, __metadata_target_firmware
    ldr w0, [x0]
    ret
#endif

.balign 8
__external_references:
    .quad __bss_start__ - _start
    .quad __bss_end__   - _start
    .quad __stack_end - _start
    .quad _DYNAMIC - _start
    .quad __init_array_start - _start
    .quad __init_array_end   - _start
    .quad __vectors_start__  - _start