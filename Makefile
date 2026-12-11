# make            build the kernel, the user programs and a disk image
# make qemu       boot to a shell          (ARGS="isolate=1-3 sched=stride" to change)
# make qemu-gdb   boot halted; then: gdb-multiarch build/kernel.elf -ex 'target remote :1234'
# make test       every test, headless; fails if anything fails
# make crashtest  kill it RUNS times and check what survived
# make clean
CROSS   ?= riscv64-unknown-elf-
CLANGXX ?= $(shell command -v clang++ || command -v clang++-18 || echo clang++)
QEMU    ?= qemu-system-riscv64
PYTHON  ?= python3
DEBUG   ?= 1
CPUS    ?= 4
MEM     ?= 512M
LOG_MB  ?= 32
ARGS    ?= isolate=1-3
RUNS    ?= 100
B       ?= build

CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
WARN    := -Wall -Wextra -Wno-unused-parameter
COMMON  := -mcmodel=medany -ffreestanding -fno-builtin -fno-common -fno-pic -fno-stack-protector \
           -fno-omit-frame-pointer -fno-tree-loop-distribute-patterns -O2 -g -std=gnu11 $(WARN) -Iinclude -MMD -MP
# The kernel is built without F and D so that it cannot touch a thread's FP registers.
KFLAGS  := $(COMMON) -march=rv64imac_zicsr_zifencei -mabi=lp64 -Ikernel $(if $(filter 1,$(DEBUG)),-DDEBUG)
UFLAGS  := $(COMMON) -march=rv64gc -mabi=lp64d -Iuser
XXFLAGS := --target=riscv64-unknown-elf -march=rv64gc -mabi=lp64d -mcmodel=medany -std=c++20 -ffreestanding \
           -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-omit-frame-pointer -O2 -g $(WARN) -Iinclude -Iuser -Iengine -MMD -MP

KSRC := $(wildcard kernel/*.c kernel/sched/*.c)
KASM := $(wildcard kernel/*.S)
KOBJ := $(KSRC:%.c=$B/%.o) $(KASM:%.S=$B/%.S.o) $B/initfs.o

# One C file per program; util answers to several names.
CPROGS  := sh util usertests workload stride faultbench lockbench litmus noise logbench crashload isotest switchbench
CXXPROGS:= engine
ALIASES := ls cat echo ps stat mkdir rm
PROGS   := $(CPROGS) $(CXXPROGS)
vpath %.c user user/tests
vpath %.cpp user

all: $B/kernel.elf $B/kernel.bin $B/disk.img

$B/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(KFLAGS) -c $< -o $@
$B/%.S.o: %.S
	@mkdir -p $(@D)
	$(CC) $(KFLAGS) -c $< -o $@
$B/user/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(UFLAGS) -c $< -o $@
$B/user/%.o: user/%.S
	@mkdir -p $(@D)
	$(CC) $(UFLAGS) -c $< -o $@
$B/user/%.o: %.cpp
	@mkdir -p $(@D)
	$(CLANGXX) $(XXFLAGS) -c $< -o $@

ULIB := $B/user/crt0.o $B/user/ulib.o
ULINK = $(CC) -march=rv64gc -mabi=lp64d -nostdlib -static -Wl,--build-id=none -Wl,-T,user/user.ld -o $@.dbg $^ -lgcc && $(OBJCOPY) -S $@.dbg $@
$(CPROGS:%=$B/user/%): $B/user/%: $B/user/%.o $(ULIB)
	$(ULINK)
$(CXXPROGS:%=$B/user/%): $B/user/%: $B/user/%.o $B/user/cxxrt.o $(ULIB)
	$(ULINK)

# The table of programs inside the kernel image, for booting with no disk.
$B/initfs.S: Makefile
	@mkdir -p $(@D)
	@{ echo '.section .rodata'; echo '.balign 8'; \
	for p in $(PROGS); do echo ".balign 8"; echo "b_$$p: .incbin \"$B/user/$$p\""; echo "e_$$p:"; done; \
	for p in $(PROGS) $(ALIASES); do echo "n_$$p: .asciz \"$$p\""; done; \
	echo '.balign 8'; echo '.globl initfs'; echo 'initfs:'; \
	for p in $(PROGS); do echo ".dword n_$$p, b_$$p, e_$$p"; done; \
	for p in $(ALIASES); do echo ".dword n_$$p, b_util, e_util"; done; \
	echo '.dword 0, 0, 0'; } > $@
$B/initfs.o: $B/initfs.S $(PROGS:%=$B/user/%)
	$(CC) -march=rv64imac -mabi=lp64 -c $< -o $@

$B/linker.ld: linker.ld kernel/layout.h
	@mkdir -p $(@D)
	$(CC) -E -P -x c $(LDDEFS) -I. $< -o $@
$B/kernel.elf: $(KOBJ) $B/linker.ld
	$(CC) -march=rv64imac -mabi=lp64 -nostdlib -static -Wl,--build-id=none -Wl,--no-warn-rwx-segments -Wl,-T,$B/linker.ld -o $@ $(KOBJ) -lgcc
# The flat image U-Boot's booti loads on a board; see docs/BOARD.md.
$B/kernel.bin: $B/kernel.elf
	$(OBJCOPY) -O binary $< $@

$B/motd: ; @mkdir -p $(@D); echo "Welcome to Zero-Jitter." > $@
# fresh.img is never booted, so tests always start from a clean disk. disk.img is yours:
# what you write to it stays until something is rebuilt.
$B/disk.img: $B/fresh.img
	cp $< $@
$B/fresh.img: tools/mkdisk.py $B/motd $(PROGS:%=$B/user/%)
	$(PYTHON) tools/mkdisk.py $@ --log-mb $(LOG_MB) /etc/motd=$B/motd \
	  $(foreach p,$(PROGS),/bin/$p=$B/user/$p) $(foreach p,$(ALIASES),/bin/$p=$B/user/util)

QFLAGS = -machine virt -smp $(CPUS) -m $(MEM) -nographic -bios default -kernel $B/kernel.elf \
         -global virtio-mmio.force-legacy=false -drive file=$B/disk.img,if=none,format=raw,id=d0 \
         -device virtio-blk-device,drive=d0,bus=virtio-mmio-bus.0 -append "$(ARGS)"
qemu: all
	$(QEMU) $(QFLAGS)
qemu-gdb: all
	$(QEMU) $(QFLAGS) -s -S
dtb:
	@mkdir -p $B
	$(QEMU) -machine virt,dumpdtb=$B/virt.dtb -smp $(CPUS) -m $(MEM)
	dtc -I dtb -O dts $B/virt.dtb

linux-engine:
	$(MAKE) -C bench/linux B=$(if $(filter /%,$B),$B,../../$B)/linux
test: all linux-engine
	$(PYTHON) tools/runtests.py --build $B $(if $(filter 1,$(DEBUG)),,--release)
crashtest: all
	$(PYTHON) tools/crashtest.py --build $B --runs $(RUNS)
clean:
	rm -rf $B

.PHONY: all qemu qemu-gdb dtb test crashtest linux-engine clean
.SECONDARY:
-include $(KOBJ:.o=.d) $(wildcard $B/user/*.d)
