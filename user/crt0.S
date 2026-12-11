# The first user instructions: sp, argc (a0) and argv (a1) are set by exec.
.section .text.start, "ax"
.globl _start
_start:
    li   fp, 0
    call __user_main
1:  j 1b

# long __syscall(a0..a5, num in a6): shuffle the number into a7 and trap.
.text
.globl __syscall
__syscall:
    mv   a7, a6
    ecall
    ret
