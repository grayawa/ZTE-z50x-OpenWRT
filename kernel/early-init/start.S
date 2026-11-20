/* SPDX-License-Identifier: MIT */
.syntax unified
.arm
.global _start
.type _start,%function
_start:
 ldr r0,[sp]
 add r1,sp,#4
 add r2,r1,r0,lsl #2
 add r2,r2,#4
 bl z5_main
 mov r7,#1
 svc 0
1: b 1b
.size _start,.-_start
.section .note.GNU-stack,"",%progbits
