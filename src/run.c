/*
 * run.c
 *
 * The heart of every KVM-based hypervisor: a loop that calls KVM_RUN
 * and dispatches on the exit reason.
 *
 * KVM_RUN returns control to userspace whenever the guest does something
 * that requires our attention — talking to a (non-existent) device, an
 * unexpected fault, halting, or being interrupted by a signal.
 *
 * For this tiny VMM we handle:
 *
 *   KVM_EXIT_HLT     guest executed HLT. We're done.
 *   KVM_EXIT_IO      guest executed IN/OUT. We treat any byte written
 *                    to port 0xE9 as a host-visible debug character
 *                    (the QEMU "debug exit port" convention).
 *   KVM_EXIT_SHUTDOWN triple-fault or similar. Surface as error.
 *   KVM_EXIT_FAIL_ENTRY hardware-side rejection (bad initial state).
 *   anything else    print exit_reason for the curious; abort.
 *
 * Real hypervisors handle dozens more (KVM_EXIT_MMIO, _IRQ_WINDOW,
 * _DEBUG, _INTERNAL_ERROR, _PAPR, _ARM_NISV, ...). This small set
 * covers the educational path end-to-end.
 *
 * The module also tracks a histogram of exit reasons and supports a
 * --trace mode that prints register state on every exit. The histogram
 * is the single most useful diagnostic when investigating "why is my
 * guest slow?" — see the README for the typical patterns.
 */

#include "vm.h"

#include <errno.h>
#include <linux/kvm.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

/* QEMU's "debug exit port". Single-byte writes to this port are the
 * canonical "guest writes to host stdout" channel in tiny VMM demos.
 * Port number is < 0x100 so guests can use the imm8 form `OUT $0xE9,
 * %al` which assembles to two bytes. */
#define DEBUG_PORT 0xE9

/* Symbolic names for the KVM_EXIT_* enum. We use these in --trace
 * output and in the shutdown histogram. The kernel header doesn't
 * provide a name table so we maintain a small one here. */
static const char *exit_reason_name(unsigned reason) {
    switch (reason) {
    case KVM_EXIT_UNKNOWN:           return "UNKNOWN";
    case KVM_EXIT_EXCEPTION:         return "EXCEPTION";
    case KVM_EXIT_IO:                return "IO";
    case KVM_EXIT_HYPERCALL:         return "HYPERCALL";
    case KVM_EXIT_DEBUG:             return "DEBUG";
    case KVM_EXIT_HLT:               return "HLT";
    case KVM_EXIT_MMIO:              return "MMIO";
    case KVM_EXIT_IRQ_WINDOW_OPEN:   return "IRQ_WINDOW_OPEN";
    case KVM_EXIT_SHUTDOWN:          return "SHUTDOWN";
    case KVM_EXIT_FAIL_ENTRY:        return "FAIL_ENTRY";
    case KVM_EXIT_INTR:              return "INTR";
    case KVM_EXIT_SET_TPR:           return "SET_TPR";
    case KVM_EXIT_TPR_ACCESS:        return "TPR_ACCESS";
    case KVM_EXIT_INTERNAL_ERROR:    return "INTERNAL_ERROR";
    case KVM_EXIT_SYSTEM_EVENT:      return "SYSTEM_EVENT";
    default:                         return "OTHER";
    }
}

static void handle_io(struct vm *vm) {
    struct kvm_run *run = vm->run;
    /* run->io.data_offset points to a byte offset inside the same mmap'd
     * kvm_run page. KVM placed the value there for OUT, or expects us
     * to place a value there for IN. */
    uint8_t *data = (uint8_t *)run + run->io.data_offset;

    if (run->io.direction == KVM_EXIT_IO_OUT
        && run->io.port == DEBUG_PORT
        && run->io.size == 1) {
        fwrite(data, 1, run->io.count, stdout);
        fflush(stdout);
        return;
    }

    /* Unhandled I/O is informational, not fatal. A real OS would
     * probably block on this; our guest never gets here. */
    fprintf(stderr,
            "[host] unhandled I/O: %s port=0x%x size=%u count=%u\n",
            run->io.direction == KVM_EXIT_IO_OUT ? "OUT" : "IN",
            run->io.port, run->io.size, run->io.count);
}

/* Pull GP registers from the vCPU and pretty-print one trace line. We
 * deliberately keep this terse — one screen of trace per exit is the
 * sweet spot between "not enough" and "noise". */
static void trace_exit(const struct vm *vm) {
    struct kvm_regs regs = {0};
    /* GET_REGS is cheap (per-vCPU ioctl, no scheduling). It's safe to
     * call in the trace path even when trace is off, but we gate it on
     * vm->trace to avoid the syscall in the common case. */
    if (ioctl(vm->vcpu_fd, KVM_GET_REGS, &regs) < 0) {
        fprintf(stderr, "[trace] KVM_GET_REGS: %s\n", strerror(errno));
        return;
    }
    fprintf(stderr,
            "[trace] exit=%-10s rip=0x%04llx rax=0x%016llx rbx=0x%016llx "
            "rcx=0x%016llx rdx=0x%016llx\n",
            exit_reason_name(vm->run->exit_reason),
            (unsigned long long)regs.rip,
            (unsigned long long)regs.rax,
            (unsigned long long)regs.rbx,
            (unsigned long long)regs.rcx,
            (unsigned long long)regs.rdx);
}

static void bump_histogram(struct vm *vm, unsigned reason) {
    if (reason < VM_EXIT_COUNTERS) {
        vm->exits[reason]++;
    } else {
        vm->exits_unknown++;
    }
}

int vcpu_run_loop(struct vm *vm) {
    for (;;) {
        if (ioctl(vm->vcpu_fd, KVM_RUN, 0UL) < 0) {
            if (errno == EINTR) continue;   /* signal — just retry */
            fprintf(stderr, "KVM_RUN: %s\n", strerror(errno));
            return -1;
        }

        bump_histogram(vm, vm->run->exit_reason);
        if (vm->trace) trace_exit(vm);

        switch (vm->run->exit_reason) {

        case KVM_EXIT_HLT:
            fprintf(stderr, "[host] guest halted\n");
            return 0;

        case KVM_EXIT_IO:
            handle_io(vm);
            break;

        case KVM_EXIT_SHUTDOWN:
            fprintf(stderr,
                    "[host] guest triple-faulted (KVM_EXIT_SHUTDOWN)\n");
            return -1;

        case KVM_EXIT_FAIL_ENTRY:
            fprintf(stderr,
                    "[host] vCPU rejected by hardware "
                    "(hw_entry_failure_reason=0x%llx)\n",
                    (unsigned long long)
                        vm->run->fail_entry.hardware_entry_failure_reason);
            return -1;

        case KVM_EXIT_INTERNAL_ERROR:
            fprintf(stderr,
                    "[host] KVM internal error (suberror=%u)\n",
                    vm->run->internal.suberror);
            return -1;

        default:
            fprintf(stderr,
                    "[host] unhandled exit reason: %u (%s) — aborting.\n",
                    vm->run->exit_reason,
                    exit_reason_name(vm->run->exit_reason));
            return -1;
        }
    }
}

void vm_print_exit_histogram(const struct vm *vm) {
    unsigned long total = vm->exits_unknown;
    for (size_t i = 0; i < VM_EXIT_COUNTERS; i++) {
        total += vm->exits[i];
    }

    fprintf(stderr, "\n[host] exit-reason histogram (total=%lu):\n", total);
    fprintf(stderr, "  %-18s %10s   %s\n", "reason", "count", "share");
    fprintf(stderr, "  %-18s %10s   %s\n", "------", "-----", "-----");

    for (size_t i = 0; i < VM_EXIT_COUNTERS; i++) {
        if (vm->exits[i] == 0) continue;
        double share = total ? (100.0 * vm->exits[i] / total) : 0.0;
        fprintf(stderr, "  %-18s %10lu   %5.1f%%\n",
                exit_reason_name((unsigned)i), vm->exits[i], share);
    }
    if (vm->exits_unknown) {
        double share = total ? (100.0 * vm->exits_unknown / total) : 0.0;
        fprintf(stderr, "  %-18s %10lu   %5.1f%%\n",
                "(reason>=64)", vm->exits_unknown, share);
    }
}
