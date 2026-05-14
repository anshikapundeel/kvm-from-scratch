# kvm-from-scratch — toy hypervisor in ~500 lines of C plus a one-page guest.
#
# Targets:
#   make            build the hypervisor + the guest binary
#   make run        run the hypervisor against the default guest
#   make trace      run with --trace (per-exit register dump)
#   make clean      remove build artifacts

CC       ?= cc
CFLAGS   ?= -std=c11 -O2 -Wall -Wextra -Wpedantic -fno-omit-frame-pointer
LDFLAGS  ?=

SRC      := $(wildcard src/*.c)
OBJ      := $(SRC:.c=.o)
BIN      := kvm-host

GUEST    := guest/guest.bin

.PHONY: all run trace clean check-tools

all: $(BIN) $(GUEST)

# Host hypervisor
$(BIN): $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^

src/%.o: src/%.c src/vm.h
	$(CC) $(CFLAGS) -c -o $@ $<

# Guest: assemble as 32-bit ELF with .code16 directive, link with
# custom script that places _start at offset 0, then strip to raw bytes.
$(GUEST): guest/guest.S guest/guest.ld
	$(CC) -m32 -nostdlib -Wl,--build-id=none -Wl,-Tguest/guest.ld \
		-o guest/guest.elf guest/guest.S
	objcopy -O binary guest/guest.elf $@

run: all
	./$(BIN) $(GUEST)

trace: all
	./$(BIN) --trace $(GUEST)

clean:
	rm -f $(OBJ) $(BIN) guest/guest.elf $(GUEST)

# Surface common missing-dependency messages with a friendlier hint.
check-tools:
	@command -v $(CC)      >/dev/null || { echo "Missing C compiler"; exit 1; }
	@command -v objcopy    >/dev/null || { echo "Missing objcopy (binutils)"; exit 1; }
	@test -e /usr/include/linux/kvm.h || { echo "Missing linux/kvm.h — install linux-libc-dev or build on Linux"; exit 1; }
	@echo "tools OK"
