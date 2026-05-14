# How KVM works, by way of building one

This document walks through what KVM actually is and how the ~500 lines
of C in this repo use it to run a guest. The audience is engineers who
have *used* hypervisors (started VMs, written cloud-init configs) but
have never seen the kernel API underneath. If you can read C, you can
follow this.

## What KVM is, in one paragraph

KVM is a Linux kernel module that exposes the CPU's hardware
virtualization features (Intel VT-x or AMD-V on x86, similar on ARM and
s390x) through a small, stable ioctl-based API at `/dev/kvm`. It does
*not* by itself emulate any devices, run any guests, or give you a
command line — it is the thin layer that lets a userspace program
("VMM" or "hypervisor") put a vCPU into "guest mode" and react to the
exits hardware generates when the guest does something privileged. QEMU,
crosvm, Firecracker, cloud-hypervisor, and many production VMMs are all
userspace programs talking to the same `/dev/kvm` API. They differ in
device emulation, security boundaries, and management surface — not in
how they touch KVM.

This repo is a stripped-down version of that same userspace VMM. We do
no device emulation beyond a single byte-write port, and our guest is
one screen of 16-bit assembly. But the KVM API calls are exactly the
ones a production VMM makes.

## The three ioctl namespaces

Every KVM interaction goes through one of three file descriptors. Each
fd accepts a different set of ioctls.

```
┌──────────────────────────┐
│  /dev/kvm  (system fd)   │   "the KVM API itself"
│  KVM_GET_API_VERSION     │   global queries
│  KVM_CREATE_VM           │   ↓ returns vm_fd
│  KVM_GET_VCPU_MMAP_SIZE  │
└──────────────────────────┘
              │
              ▼
┌──────────────────────────┐
│  vm_fd                   │   "this particular guest"
│  KVM_CREATE_VCPU         │   ↓ returns vcpu_fd
│  KVM_SET_USER_MEMORY_REGION │
│  KVM_CREATE_IRQCHIP      │   (we don't use this; for IRQs)
│  KVM_SET_TSS_ADDR        │   (Intel quirk; not needed here)
└──────────────────────────┘
              │
              ▼
┌──────────────────────────┐
│  vcpu_fd                 │   "this guest's CPU #0"
│  KVM_GET_SREGS / SET     │   segment + control registers
│  KVM_GET_REGS  / SET     │   general-purpose registers
│  KVM_RUN                 │   run the vCPU until next exit
└──────────────────────────┘
```

You can spot every operation in this repo and map it to one of these
boxes. `kvm_init.c` lives mostly in the first two, `vcpu.c` and `run.c`
live in the third.

## The five steps to a running guest

This is the path the code follows; the same path every KVM-based VMM
follows in some form.

### 1. Open `/dev/kvm`

```c
vm->kvm_fd = open("/dev/kvm", O_RDWR | O_CLOEXEC);
ioctl(vm->kvm_fd, KVM_GET_API_VERSION, 0);  // sanity: must be 12
```

If the kernel doesn't have CONFIG_KVM enabled, or the module isn't
loaded, or your user isn't in the `kvm` group, this fails here.

### 2. Create the VM

```c
vm->vm_fd = ioctl(vm->kvm_fd, KVM_CREATE_VM, 0);
```

After this the kernel has allocated per-VM bookkeeping but the guest
has no memory and no CPU.

### 3. Give the guest some RAM

This is the most subtle step.

```c
void *mem = mmap(NULL, MEM_SIZE,
                 PROT_READ | PROT_WRITE,
                 MAP_ANONYMOUS | MAP_PRIVATE | MAP_NORESERVE,
                 -1, 0);
struct kvm_userspace_memory_region region = {
    .slot            = 0,
    .guest_phys_addr = 0,
    .memory_size     = MEM_SIZE,
    .userspace_addr  = (uint64_t)mem,
};
ioctl(vm->vm_fd, KVM_SET_USER_MEMORY_REGION, &region);
```

Two things are happening:

1. We allocate memory in *our* address space with `mmap`.
2. We tell KVM "from the guest's perspective, this memory lives at
   physical address 0".

KVM does not copy the memory. It builds shadow page tables (or
configures the CPU's Extended Page Tables, EPT, on Intel) so that when
the guest issues a load from guest-physical address `0x1000`, the CPU
walks to the host page that backs `mem + 0x1000`. The guest sees flat
physical RAM; we keep ordinary access to the same pages from the host
side. No copies, no synchronization needed.

A real VMM uses *multiple* memory slots to model holes in RAM (the
infamous 640K-1MB hole, MMIO ranges, framebuffers). We use exactly one.

### 4. Create the vCPU

```c
vm->vcpu_fd = ioctl(vm->vm_fd, KVM_CREATE_VCPU, 0);  // vCPU id 0
int run_size = ioctl(vm->kvm_fd, KVM_GET_VCPU_MMAP_SIZE, 0);
vm->run = mmap(NULL, run_size, PROT_READ | PROT_WRITE,
               MAP_SHARED, vm->vcpu_fd, 0);
```

The mmap step is the channel by which the kernel will report exit
information. After every `KVM_RUN`, the kernel writes `vm->run->exit_reason`
and related fields into that page. We read from the same page; no
ioctl round-trip needed for the common exit-decode path.

### 5. Set initial CPU state, then `KVM_RUN`

```c
struct kvm_sregs sregs;
ioctl(vm->vcpu_fd, KVM_GET_SREGS, &sregs);
// configure segments for real mode...
ioctl(vm->vcpu_fd, KVM_SET_SREGS, &sregs);

struct kvm_regs regs = { .rip = 0, .rflags = 0x2 };
ioctl(vm->vcpu_fd, KVM_SET_REGS, &regs);

for (;;) {
    ioctl(vm->vcpu_fd, KVM_RUN, 0);
    switch (vm->run->exit_reason) { ... }
}
```

`KVM_RUN` does not return until the guest does something that requires
host attention. That can mean: the guest executed a privileged
instruction that hardware traps (CPUID, MSR access, port I/O, MMIO,
HLT); the guest faulted in a way the kernel can't handle alone; or the
host got a signal (we just retry on EINTR).

## What the guest does

`guest/guest.S` is a few dozen bytes. It walks an ASCII string with
`lodsb` and writes each byte to port `0xE9` with `out %al, $0xE9`. When
the string is done it halts.

Why port `0xE9`? It's the QEMU "debug exit port" convention — a port
nobody uses for real hardware, so a guest can write to it without
worrying about colliding with an emulated device. Linux even has an
earlyprintk option for it. Two practical benefits: the port number
fits in 8 bits, so the imm8 form of OUT assembles to two bytes
(smaller code); and the host side is trivial because there's no UART
state machine to model.

Real mode is the simplest CPU mode that exists on x86 — 16-bit
segmented addressing, no protection, no paging. We use it precisely
because it lets us skip the GDT, IDT, page tables, control register
dance that 32-bit and 64-bit modes require. The cost is that our guest
can address at most 1 MiB and runs without any safety net. For
educational purposes this is the right trade.

## What happens during one OUT

Tracing one byte from guest to host stdout, in detail:

1. Guest CPU executes `out %al, $0xE9`. This is a privileged operation
   in virtualization context.
2. The CPU's hardware virtualization logic catches it. On Intel that
   means a VM exit with exit reason `EXIT_REASON_IO_INSTRUCTION` is
   stored in the VMCS; on AMD it's a similar SVM exit.
3. The kernel's KVM module handles the VMEXIT. It looks at the exit
   reason, decides that this is one userspace cares about (port I/O is
   not something KVM emulates), populates `vm->run->io.{port, direction,
   size, count, data_offset}` and `vm->run->exit_reason = KVM_EXIT_IO`,
   and returns from `KVM_RUN` in userspace.
4. Our `vcpu_run_loop` in `run.c` returns from `ioctl(KVM_RUN)`. It
   reads `exit_reason`, sees `KVM_EXIT_IO`, dispatches to `handle_io`.
5. `handle_io` finds the byte at `(uint8_t *)run + run->io.data_offset`,
   confirms the port is 0xE9, and `fwrite`s it to stdout.
6. We call `ioctl(KVM_RUN)` again. The kernel re-enters guest mode
   right after the `out` instruction (KVM has already advanced RIP for
   us). The guest continues to the next instruction.

A single byte of guest output costs one VMEXIT round-trip. On a modern
CPU that's ~1-2 μs of overhead, dominated by the VMCS save/restore and
the kernel<->userspace boundary crossing.

## The exit histogram

After the guest halts, we print a small table:

```
[host] exit-reason histogram (total=20):
  reason                  count   share
  ------                  -----   -----
  IO                         19    95.0%
  HLT                         1     5.0%
```

This is the most useful single diagnostic for VMM performance work.
Every byte of guest output costs one IO exit; every poll for an
interrupt costs one IRQ_WINDOW_OPEN; an unexpected MMIO is a hint that
the guest is touching a device the VMM forgot to emulate. The shape of
this histogram tells you where guest time is going.

For a noisier breakdown, `--trace` dumps one line per exit with the
guest's `RIP/RAX/RBX/RCX/RDX` at the moment of the exit. It uses
`KVM_GET_REGS` so it's safe to leave on while debugging; on a busy
production guest the volume becomes unwieldy.

## Where production VMMs differ

This repo's lineage is the *minimal* one. A production VMM adds:

- **Many memory slots and a memory layout.** Reserved regions, ACPI
  tables, BIOS/UEFI firmware, framebuffer mappings.
- **Long mode setup.** 64-bit guests need a GDT, page tables identity-
  mapping low memory, EFER.LME, CR0.PG, and a long-mode `ljmp`.
- **A virtual interrupt controller** via `KVM_CREATE_IRQCHIP`. KVM can
  emulate the PIC and IOAPIC in kernel for performance.
- **MMIO emulation.** Devices like virtio-net trap into `KVM_EXIT_MMIO`
  and the VMM emulates the device on the userspace side.
- **virtio.** A semi-paravirtual device model that's standard for
  modern VMs (`virtio-net`, `virtio-blk`, `vsock`, ...). Crucially,
  virtio devices use guest memory directly via shared ring buffers, so
  the VMM only takes one exit per descriptor batch — not per byte.
- **CPUID filtering.** The host may want to hide certain CPU features
  from the guest (or expose extra ones via `KVM_SET_CPUID2`).
- **SMP.** N vCPU file descriptors, one thread per vCPU calling
  `KVM_RUN` in a loop.
- **Migration.** Capturing all guest state (registers, MSRs, devices,
  memory dirty bitmap) and sending it elsewhere.

But the core loop — open `/dev/kvm`, create VM, attach memory, create
vCPU, set state, `KVM_RUN`, dispatch on exit reason — is identical.
That core loop is what this repo demonstrates.

## Further reading

- `Documentation/virt/kvm/api.rst` in the Linux source. The definitive
  reference for every ioctl, exit reason, and capability.
- The KVM unit tests (`tools/testing/selftests/kvm/`). Real working
  examples of more advanced setup (long mode, page tables, MSRs).
- *Linux Kernel Development*, Robert Love, Chapter 17 — high-level
  KVM architecture without ioctl detail.
- Brendan Gregg's blog posts on KVM tracing and exit profiling.
