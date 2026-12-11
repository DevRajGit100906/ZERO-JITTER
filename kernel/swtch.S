# void swtch(struct context *old, struct context *new)
# Only callee-saved registers: the C caller has already saved the rest.
.text
.globl swtch
swtch:
    sd ra, 0(a0)
    sd sp, 8(a0)
    .irp i, 0,1,2,3,4,5,6,7,8,9,10,11
    sd s\i, 16+8*\i(a0)
    .endr
    ld ra, 0(a1)
    ld sp, 8(a1)
    .irp i, 0,1,2,3,4,5,6,7,8,9,10,11
    ld s\i, 16+8*\i(a1)
    .endr
    ret

# void run_on_stack(u64 sp, void (*fn)(void)): leave the boot stack for good.
.globl run_on_stack
run_on_stack:
    mv sp, a0
    li fp, 0
    jalr a1
1:  wfi
    j 1b
