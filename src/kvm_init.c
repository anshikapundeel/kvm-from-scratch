/*
 * kvm_init.c
 *
 * Implements the first half of bringing up a guest:
 *
 *   vm_open_kvm()   open /dev/kvm and sanity-check the API version
 *   vm_create()     create the VM, allocate guest memory, register it
 *   vm_load_guest() copy a raw binary into guest address 0
 *   vm_destroy()    close fds and unmap memory (used by main on exit)
 *
 * The order is non-negotiable. KVM_CREATE_VM needs an open /dev/kvm fd.
 * KVM_SET_USER_MEMORY_REGION needs a VM fd. KVM_CREATE_VCPU (in vcpu.c)
 * needs the memory region in place, otherwise the vCPU has no memory to
 * fetch instructions from when KVM_RUN finally starts it.
 */

#define _GNU_SOURCE
#include "vm.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* KVM_API_VERSION is the only KVM version constant that ever matters.
 * It has been 12 since the very first stable KVM release (2007). The
 * check is here because the kernel header you build against could in
 * principle be ahead of the kernel you run on. */
#define EXPECTED_KVM_API_VERSION 12

int vm_open_kvm(struct vm *vm) {
    vm->kvm_fd = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (vm->kvm_fd < 0) {
        fprintf(stderr,
                "open /dev/kvm: %s\n"
                "(Common causes: not running on Linux, KVM module not loaded, "
                "user lacks access — add yourself to the 'kvm' group.)\n",
                strerror(errno));
        return -1;
    }

    int version = ioctl(vm->kvm_fd, KVM_GET_API_VERSION, 0);
    if (version < 0) {
        fprintf(stderr, "KVM_GET_API_VERSION: %s\n", strerror(errno));
        return -1;
    }
    if (version != EXPECTED_KVM_API_VERSION) {
        fprintf(stderr,
                "KVM API version mismatch: got %d, expected %d\n",
                version, EXPECTED_KVM_API_VERSION);
        return -1;
    }
    return 0;
}

int vm_create(struct vm *vm, size_t mem_size) {
    /* KVM_CREATE_VM is the moment the kernel allocates the per-VM
     * structures (kvm struct, mmu state, irq chip placeholder, etc.).
     * The argument is the machine type — 0 means "default for this
     * architecture", which on x86 means a regular guest. */
    vm->vm_fd = ioctl(vm->kvm_fd, KVM_CREATE_VM, 0UL);
    if (vm->vm_fd < 0) {
        fprintf(stderr, "KVM_CREATE_VM: %s\n", strerror(errno));
        return -1;
    }

    /* Allocate guest physical memory.
     *
     * MAP_ANONYMOUS|MAP_PRIVATE gives us zeroed RAM. We deliberately do
     * NOT use MAP_SHARED — the guest owns this memory and the host
     * doesn't need it visible elsewhere.
     *
     * Alignment: KVM requires the userspace_addr to be page-aligned,
     * which mmap guarantees. The size must be a multiple of the host
     * page size too; we round up to be safe. */
    long page = sysconf(_SC_PAGESIZE);
    if (mem_size % (size_t)page != 0) {
        mem_size = ((mem_size / (size_t)page) + 1) * (size_t)page;
    }

    vm->mem = mmap(NULL, mem_size,
                   PROT_READ | PROT_WRITE,
                   MAP_ANONYMOUS | MAP_PRIVATE | MAP_NORESERVE,
                   -1, 0);
    if (vm->mem == MAP_FAILED) {
        vm->mem = NULL;
        fprintf(stderr, "mmap guest memory: %s\n", strerror(errno));
        return -1;
    }
    vm->mem_size = mem_size;

    /* Hand the memory to KVM.
     *
     * A "memory region" tells KVM: at guest physical address `guest_phys_addr`,
     * for `memory_size` bytes, the backing pages live at host virtual
     * address `userspace_addr`. KVM uses this to build the shadow / EPT
     * page tables that the guest's CPU will walk.
     *
     * slot==0 is the only region we use. KVM supports many slots; a
     * realistic VMM uses them to model RAM, MMIO holes, framebuffers,
     * etc. separately. */
    struct kvm_userspace_memory_region region = {
        .slot            = 0,
        .flags           = 0,
        .guest_phys_addr = 0,
        .memory_size     = (uint64_t)vm->mem_size,
        .userspace_addr  = (uint64_t)(uintptr_t)vm->mem,
    };
    if (ioctl(vm->vm_fd, KVM_SET_USER_MEMORY_REGION, &region) < 0) {
        fprintf(stderr, "KVM_SET_USER_MEMORY_REGION: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

int vm_load_guest(struct vm *vm, const char *path) {
    /* Read the raw guest binary into guest physical 0. The binary is
     * produced by `objcopy -O binary` so it has no ELF header — it's
     * just the .text section bytes. */
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "open %s: %s\n", path, strerror(errno));
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) < 0) {
        fprintf(stderr, "fstat %s: %s\n", path, strerror(errno));
        close(fd);
        return -1;
    }
    if ((size_t)st.st_size > vm->mem_size) {
        fprintf(stderr,
                "guest binary (%lld bytes) larger than guest memory (%zu bytes)\n",
                (long long)st.st_size, vm->mem_size);
        close(fd);
        return -1;
    }
    ssize_t n = read(fd, vm->mem, (size_t)st.st_size);
    close(fd);
    if (n != st.st_size) {
        fprintf(stderr, "short read on %s: %s\n", path, strerror(errno));
        return -1;
    }
    fprintf(stderr, "[host] loaded %lld bytes of guest into address 0\n",
            (long long)n);
    return 0;
}

void vm_destroy(struct vm *vm) {
    if (vm->run && vm->run_size) {
        munmap(vm->run, vm->run_size);
        vm->run = NULL;
    }
    if (vm->mem && vm->mem_size) {
        munmap(vm->mem, vm->mem_size);
        vm->mem = NULL;
    }
    if (vm->vcpu_fd > 0) { close(vm->vcpu_fd); vm->vcpu_fd = 0; }
    if (vm->vm_fd   > 0) { close(vm->vm_fd);   vm->vm_fd   = 0; }
    if (vm->kvm_fd  > 0) { close(vm->kvm_fd);  vm->kvm_fd  = 0; }
}
