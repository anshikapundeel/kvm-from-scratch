/*
 * guest.S — the entire guest "OS".
 *
 * Runs in 16-bit real mode. KVM places this at guest physical address 0
 * and starts the vCPU at CS=0, IP=0. Our hypervisor populated CS.base=0
 * so logical address 0:0 == physical address 0 — we start executing
 * here from the first byte.
 *
 * We write the message one byte at a time to port 0xE9, the QEMU
 * "debug exit port" convention. The Linux kernel's earlyprintk has a
 * built-in option for this exact port; we reuse it because it's small,
 * universally known, and below 0x100 so the imm8 form of OUT encodes
 * in two bytes (the DX-register form is three).
 *
 * Each OUT instruction triggers a VM exit; the hypervisor (run.c) sees
 * KVM_EXIT_IO, copies the byte to stdout, and resumes us. Then we HLT,
 * which the hypervisor sees as KVM_EXIT_HLT and treats as the end of
 * the run.
 *
 * AT&T syntax: source first, destination second. `out %al, $0xE9` =
 * "send AL to port 0xE9".
 *
 * On the colourful name "ring -1": ring 0 is the kernel; ring 3 is
 * userspace. A hypervisor running below the guest kernel sits at what
 * marketing once called "ring -1" — the VMX root operation mode on
 * Intel, SVM host on AMD. We're saying hello from there.
 */

.code16
.section .text
.global  _start

_start:
        lea     msg, %si             /* SI = address of message */
        cld                          /* clear DF: lodsb increments SI */
1:
        lodsb                        /* AL = [DS:SI], SI++ */
        test    %al, %al
        jz      2f
        out     %al, $0xE9
        jmp     1b

2:
        hlt
        /* If we somehow resume after HLT, spin so we don't run off
         * into uninitialized memory. */
3:      jmp     3b

msg:
        .ascii  "Hello from ring -1\n"
        .byte   0
