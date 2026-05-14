/*
 * main.c
 *
 * Orchestrates a single run of the toy hypervisor:
 *
 *   1. Open /dev/kvm.
 *   2. Create a VM with 4 MiB of guest physical memory.
 *   3. Load guest.bin (the assembled 16-bit guest) into guest address 0.
 *   4. Create a vCPU, point it at address 0 in 16-bit real mode.
 *   5. Run the vCPU loop until the guest halts.
 *   6. Print an exit-reason histogram on shutdown.
 *
 * Why 4 MiB?  Real-mode addressable range is 1 MiB (20-bit segmented
 * addresses), and our guest needs ~32 bytes. 4 MiB is a comfortable
 * round number that also gives us some headroom if we extend the guest
 * later. KVM's minimum useful unit is one page (4 KiB).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vm.h"

#define MEM_SIZE          (4 * 1024 * 1024)
#define GUEST_ENTRY_IP    0x0000
#define DEFAULT_GUEST_BIN "guest/guest.bin"

static void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s [--trace] [guest.bin]\n"
            "  --trace      log every VM exit with register state\n"
            "  guest.bin    raw 16-bit code loaded at guest physical 0\n"
            "               (default: %s)\n",
            prog, DEFAULT_GUEST_BIN);
}

int main(int argc, char **argv) {
    const char *guest_path = DEFAULT_GUEST_BIN;
    bool trace = false;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage(argv[0]);
            return 0;
        }
        if (strcmp(a, "--trace") == 0) {
            trace = true;
            continue;
        }
        if (a[0] == '-') {
            fprintf(stderr, "unknown flag: %s\n", a);
            usage(argv[0]);
            return 2;
        }
        guest_path = a;
    }

    struct vm vm = {0};
    vm.trace = trace;

    if (vm_open_kvm(&vm) < 0)              goto fail;
    if (vm_create(&vm, MEM_SIZE) < 0)      goto fail;
    if (vm_load_guest(&vm, guest_path) < 0) goto fail;
    if (vcpu_create(&vm) < 0)              goto fail;
    if (vcpu_set_real_mode(&vm, GUEST_ENTRY_IP) < 0) goto fail;

    fprintf(stderr, "[host] guest output begins below\n");
    fprintf(stderr, "---\n");
    int rc = vcpu_run_loop(&vm);
    fprintf(stderr, "---\n");
    fprintf(stderr, "[host] guest exited, rc=%d\n", rc);

    vm_print_exit_histogram(&vm);

    vm_destroy(&vm);
    return rc == 0 ? 0 : 1;

fail:
    vm_destroy(&vm);
    return 1;
}
