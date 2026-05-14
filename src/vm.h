/*
 * vm.h
 *
 * Shared types and module entry points for kvm-from-scratch.
 *
 * The hypervisor owns three handles. We bundle them in `struct vm` so
 * that any module can find the others.
 *
 *   kvm_fd    : "the KVM API itself" — talking to /dev/kvm.
 *   vm_fd     : "this particular guest" — created via KVM_CREATE_VM.
 *   vcpu_fd   : "this guest's only CPU" — created via KVM_CREATE_VCPU.
 *
 * Each handle is an ioctl namespace. KVM_GET_API_VERSION goes to kvm_fd.
 * KVM_SET_USER_MEMORY_REGION goes to vm_fd. KVM_RUN goes to vcpu_fd. The
 * Linux kvm.h header is just a wrapper around these three ioctl spaces.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct kvm_run;  /* forward decl from <linux/kvm.h> */

/* Sized to comfortably cover every KVM_EXIT_* the kernel defines today.
 * The largest value as of Linux 6.x is well under 64. */
#define VM_EXIT_COUNTERS 64

struct vm {
    int                kvm_fd;
    int                vm_fd;
    int                vcpu_fd;

    /* Guest memory backing.
     *
     * `mem` is mmap'd with MAP_ANONYMOUS|MAP_PRIVATE, then handed to KVM
     * via KVM_SET_USER_MEMORY_REGION. The kernel maps it into the EPT/NPT
     * shadow page tables; reads/writes from the guest hit the same pages
     * we see here. mem_size is in bytes. */
    void              *mem;
    size_t             mem_size;

    /* Shared kvm_run page.
     *
     * KVM exposes its per-vCPU state via a single mmap'd page. We read
     * exit_reason and other fields from here after every KVM_RUN. The
     * size is reported by KVM_GET_VCPU_MMAP_SIZE. */
    struct kvm_run    *run;
    size_t             run_size;

    /* Diagnostics. */
    bool               trace;                       /* dump regs per exit */
    unsigned long      exits[VM_EXIT_COUNTERS];     /* histogram, by reason */
    unsigned long      exits_unknown;               /* reason >= COUNTERS */
};

/* kvm_init.c */
int  vm_open_kvm(struct vm *vm);
int  vm_create(struct vm *vm, size_t mem_size);
int  vm_load_guest(struct vm *vm, const char *path);

/* vcpu.c */
int  vcpu_create(struct vm *vm);
int  vcpu_set_real_mode(struct vm *vm, uint64_t entry_ip);

/* run.c */
int  vcpu_run_loop(struct vm *vm);
void vm_print_exit_histogram(const struct vm *vm);

/* cleanup helper used by main.c on shutdown. */
void vm_destroy(struct vm *vm);
