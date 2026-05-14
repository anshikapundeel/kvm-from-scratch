# kvm-from-scratch

A minimal KVM-based VMM in **~500 lines of C** plus one screen of x86
assembly. Educational: shows how `/dev/kvm` turns a Linux process into
a hypervisor.

The point isn't the hypervisor. The point is the walkthrough: every
step a real VMM takes to bring up a guest, in code small enough to
read in one sitting, with comments that explain *why* each ioctl is
where it is.

## What it does

A userspace program that opens `/dev/kvm`, creates a VM, allocates
guest memory, sets up a vCPU with real-mode registers, loads a tiny
16-bit guest payload, runs it via `KVM_RUN`, and prints every VM exit
with its reason decoded (HLT, IO, MMIO, etc.). The guest is hand-
written x86 assembly that prints "Hello from ring -1" by writing one
byte at a time to port `0xE9` (the QEMU debug-port convention).

## Expected output

```
$ make run
[host] loaded 31 bytes of guest into address 0
[host] guest output begins below
---
Hello from ring -1
---
[host] guest halted
[host] guest exited, rc=0

[host] exit-reason histogram (total=20):
  reason                  count   share
  ------                  -----   -----
  IO                         19    95.0%
  HLT                         1     5.0%
```

19 IO exits — one per character of "Hello from ring -1\n". 1 HLT — the
guest's clean shutdown. That's it.

With `--trace`, every exit gets a register dump:

```
$ make trace
...
[trace] exit=IO         rip=0x000c rax=0x0000000000000048 rbx=0x...  # 'H'
[trace] exit=IO         rip=0x000c rax=0x0000000000000065 rbx=0x...  # 'e'
[trace] exit=IO         rip=0x000c rax=0x000000000000006c rbx=0x...  # 'l'
...
[trace] exit=HLT        rip=0x000f rax=0x000000000000000a ...
```

## Architecture

![architecture](docs/architecture.svg)

The full walkthrough — what KVM is, the three ioctl namespaces, the
five steps to a running guest, and exactly what happens during one
`OUT` instruction — is in [docs/how-kvm-works.md](docs/how-kvm-works.md).
That doc is the main artifact of this repo; the C code exists to give
it something concrete to point at.

## Requirements

- A Linux host with KVM enabled (`/dev/kvm` exists and is readable).
  Check with `ls -l /dev/kvm`. If it's missing, your kernel doesn't
  have KVM, you're inside a VM that lacks nested-virt, or you're on
  macOS/Windows.
- `gcc`, `binutils` (for `objcopy`), and `linux-libc-dev` (for
  `<linux/kvm.h>`).
- Permission to open `/dev/kvm`. Usually that means being in the
  `kvm` group: `sudo usermod -aG kvm $USER` then re-log.

On macOS, develop inside a Linux VM (Lima, multipass, UTM, Docker
Desktop with a Linux container, or any cloud Linux box). KVM is a
Linux-only kernel API.

## Build and run

```sh
make           # builds kvm-host and guest/guest.bin
make run       # builds (if needed) and runs ./kvm-host guest/guest.bin
make trace     # like 'make run' but with per-exit register tracing
make clean
```

The `Makefile` builds the host as 64-bit and the guest with `-m32` plus
a custom linker script that lays out `.text` at offset 0, then strips
to a raw binary with `objcopy -O binary`.

## What's in here

```
src/main.c       parses args, drives the bring-up sequence
src/kvm_init.c   /dev/kvm → KVM_CREATE_VM → KVM_SET_USER_MEMORY_REGION
src/vcpu.c       KVM_CREATE_VCPU and initial real-mode CPU state
src/run.c        the KVM_RUN loop, exit dispatch, histogram, tracing
src/vm.h         shared struct vm + module entry points
guest/guest.S    the entire "guest OS": one OUT loop + HLT
guest/guest.ld   linker script — _start at offset 0, ELF stripped later
docs/how-kvm-works.md   ~10 minute read; the substantive walkthrough
docs/architecture.svg   one-glance overview of the data flow
```

## What this is not

This is a teaching repo, not a hypervisor you'd run anything real on:

- One vCPU, one memory region, one I/O port emulated.
- 16-bit real-mode guest, no GDT, no IDT, no paging.
- No virtio, no MMIO, no SMP, no migration, no IRQs.
- No security boundary worth the name — the guest is trusted.

For a *small* production-style VMM, look at
[crosvm](https://github.com/google/crosvm) or
[Firecracker](https://github.com/firecracker-microvm/firecracker). For
the kitchen sink, QEMU. The point of this repo is to make those code
bases comprehensible by showing the minimum viable bring-up first.

## How to read the code

Roughly in this order:

1. **`docs/how-kvm-works.md`** first — sets up the mental model.
2. **`src/main.c`** — five function calls, one error path. The
   skeleton.
3. **`src/kvm_init.c`** — open, create VM, allocate memory, register
   memory. The `KVM_SET_USER_MEMORY_REGION` block is worth re-reading.
4. **`src/vcpu.c`** — the SREGS dance is the densest part of the
   project; comments walk through each segment field.
5. **`src/run.c`** — the loop, exit dispatch, histogram, and `--trace`.
6. **`guest/guest.S`** — by now you'll be able to predict each
   exit it triggers before reading.

## CI

Build verification runs on every push. Runtime tests are gated on
`/dev/kvm` being available on the runner; GitHub-hosted Ubuntu runners
sometimes have it, sometimes don't, so absence is informational, not
fatal.

## License

MIT.

## Acknowledgements

Walks the same path as the classic "KVM in a few hundred lines" posts
by Serge Zaitsev, David Wheeler, and others. The structure here favors
readability over brevity — the goal is for the *comments* to be the
thing you take away, not the code itself.
