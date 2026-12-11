# int __ucopy(void *dst, const void *src, u64 n): 0, or -1 if a page could not be
# faulted in. The only code in the kernel that runs with sstatus.SUM set, so any
# other touch of user memory is a fault instead of working by luck.
#
# trap.c knows this address range: an unresolvable fault inside it resumes at
# __ucopy_fail rather than panicking.
#include "riscv.h"
.text
.globl __ucopy, __ucopy_begin, __ucopy_end, __ucopy_fail
__ucopy:
    li   t6, SR_SUM
    csrs sstatus, t6
__ucopy_begin:
    or   t0, a0, a1
    andi t0, t0, 7
    bnez t0, 2f
    li   t1, 8
1:  bltu a2, t1, 2f
    ld   t2, 0(a1)
    sd   t2, 0(a0)
    addi a0, a0, 8
    addi a1, a1, 8
    addi a2, a2, -8
    j    1b
2:  beqz a2, 3f
    lb   t2, 0(a1)
    sb   t2, 0(a0)
    addi a0, a0, 1
    addi a1, a1, 1
    addi a2, a2, -1
    j    2b
__ucopy_end:
3:  csrc sstatus, t6
    li   a0, 0
    ret
__ucopy_fail:
    li   t6, SR_SUM
    csrc sstatus, t6
    li   a0, -1
    ret

# void fp_save(u64 *f), void fp_restore(u64 *f): f0..f31 then fcsr. The kernel is
# built without F and D, so this is the only place it touches them.
.option arch, +d
.globl fp_save, fp_restore
fp_save:
    li   t0, SR_FS
    csrs sstatus, t0
    .irp i, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    fsd  f\i, 8*\i(a0)
    .endr
    frcsr t0
    sd   t0, 256(a0)
    ret
fp_restore:
    li   t0, SR_FS
    csrs sstatus, t0
    .irp i, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    fld  f\i, 8*\i(a0)
    .endr
    ld   t0, 256(a0)
    fscsr t0
    ret
