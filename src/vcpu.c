/*
 * vcpu.c
 *
 * Bring up a single vCPU and put it in a known starting state.
 *
 * x86 hardware boots in *16-bit real mode*. This is the historical mode
 * the first 8086 booted in, with 20-bit segmented addresses and no
 * memory protection. Every modern bootloader runs a few hundred
 * instructions of real mode before transitioning to 32-bit protected
 * mode and then to 64-bit long mode.
 *
 * We deliberately stay in real mode here, because it lets us skip
 * setting up a GDT, IDT, page tables, control registers, and all the
 * other state required for higher modes. The guest is one screen of
 * assembly; we don't need protection.
 *
 * After this module finishes, the vCPU is ready for KVM_RUN at CS=0,
 * IP=entry_ip.
 */

#include "vm.h"

#include <errno.h>
#include <linux/kvm.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

int vcpu_create(struct vm *vm) {
    /* The vCPU id argument can address up to KVM_MAX_VCPUS. We only
     * ever create one vCPU here, so id 0 is fine. */
    vm->vcpu_fd = ioctl(vm->vm_fd, KVM_CREATE_VCPU, 0UL);
    if (vm->vcpu_fd < 0) {
        fprintf(stderr, "KVM_CREATE_VCPU: %s\n", strerror(errno));
        return -1;
    }

    /* Every vCPU has a small shared state page that the kernel uses to
     * communicate exit info back to userspace. Size is per-architecture
     * and per-kernel; ask KVM. */
    int run_size = ioctl(vm->kvm_fd, KVM_GET_VCPU_MMAP_SIZE, 0);
    if (run_size < 0) {
        fprintf(stderr, "KVM_GET_VCPU_MMAP_SIZE: %s\n", strerror(errno));
        return -1;
    }
    vm->run_size = (size_t)run_size;

    /* mmap that page over the vcpu fd. After this, vm->run->exit_reason
     * is meaningful after every KVM_RUN. */
    vm->run = mmap(NULL, vm->run_size,
                   PROT_READ | PROT_WRITE,
                   MAP_SHARED, vm->vcpu_fd, 0);
    if (vm->run == MAP_FAILED) {
        vm->run = NULL;
        fprintf(stderr, "mmap kvm_run: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

int vcpu_set_real_mode(struct vm *vm, uint64_t entry_ip) {
    /* === Special registers (segment descriptors, control regs).
     *
     * For real mode we want flat segments all anchored at base 0. This
     * way logical address (segment, offset) collapses to physical
     * address (offset), and our guest can use the entire low memory
     * region without segment arithmetic.
     *
     * Even though we start in real mode, KVM still wants us to populate
     * the hidden parts of the segment registers (base, limit, type).
     * Real CPUs synthesize these from the segment selector for us; KVM
     * needs them explicit because the kernel is going to use them to
     * program VMCS / VMCB fields directly. */
    struct kvm_sregs sregs;
    if (ioctl(vm->vcpu_fd, KVM_GET_SREGS, &sregs) < 0) {
        fprintf(stderr, "KVM_GET_SREGS: %s\n", strerror(errno));
        return -1;
    }

    struct kvm_segment seg = {
        .base     = 0,
        .limit    = 0xffff,    /* 16-bit limit; classic real mode */
        .selector = 0,
        .type     = 11,        /* execute/read, accessed (code seg) */
        .present  = 1,
        .dpl      = 0,
        .db       = 0,         /* 16-bit operand/address default */
        .s        = 1,         /* code/data, not a system segment */
        .l        = 0,         /* not 64-bit */
        .g        = 0,         /* limit is in bytes, not pages */
    };
    sregs.cs = seg;

    /* Data segments share the same shape, just with a data type.
     * type=3 means: read/write data, accessed. */
    seg.type = 3;
    sregs.ds = seg;
    sregs.es = seg;
    sregs.fs = seg;
    sregs.gs = seg;
    sregs.ss = seg;

    /* CR0 in real mode: clear the PE (protection enable) bit so we
     * stay in real mode. The other bits we leave at the post-reset
     * defaults that KVM gave us in KVM_GET_SREGS. */
    sregs.cr0 &= ~1UL;

    if (ioctl(vm->vcpu_fd, KVM_SET_SREGS, &sregs) < 0) {
        fprintf(stderr, "KVM_SET_SREGS: %s\n", strerror(errno));
        return -1;
    }

    /* === General-purpose registers.
     *
     * RIP is the only one we strictly have to set — that's the address
     * of the first instruction the guest will execute. RFLAGS bit 1 is
     * reserved and must be 1; the others we leave clear.
     *
     * On x86, after CPU reset the architectural values are CS:IP =
     * F000:FFF0 (the famous reset vector at 0xFFFFFFF0). We override IP
     * because our guest lives at 0x0, not at the reset vector. */
    struct kvm_regs regs = {
        .rip    = entry_ip,
        .rflags = 0x2,
    };
    if (ioctl(vm->vcpu_fd, KVM_SET_REGS, &regs) < 0) {
        fprintf(stderr, "KVM_SET_REGS: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}
