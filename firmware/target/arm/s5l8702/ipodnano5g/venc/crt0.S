/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 by Viktor Krapivin
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

@ Vectors, reset, command wait and fault stubs.  ARM state, ARM7TDMI.

        .section .vectors, "ax"
        .arm
        .global _start
_start:
        b       reset
        b       fault_und
        b       fault_swi
        b       fault_pab
        b       fault_dab
        b       .
        b       fault_irq
        b       fault_fiq

        .text
        .arm
@ Every exception reports 0xfa0000NN in host a04 (NN = vector number) and stops.
fault_und: mov r0, #1
           b   fault
fault_swi: mov r0, #2
           b   fault
fault_pab: mov r0, #3
           b   fault
fault_dab: mov r0, #4
           b   fault
fault_irq: mov r0, #6
           b   fault
fault_fiq: mov r0, #7
fault:     orr r0, r0, #0xfa000000
           ldr r1, =0x00500a04
           str r0, [r1]
           b   halt

reset:
        ldr     sp, =__stack_top
        ldr     r0, =__bss_start
        ldr     r1, =__bss_end
        mov     r2, #0
1:      cmp     r0, r1
        strcc   r2, [r0], #4
        bcc     1b
        bl      main
        b       halt

        .global halt
halt:   b       halt

@ uint32_t command_wait(void): (stream << 8) | command.  Each pass reads the doorbell 114 (and with it c0c,
@ once for the stream byte and once for the command byte) and then the stop request 10c, which gives
@ command 4, stream 0; the wait ends when the stream is at most 8 and the command at most 5.
        .global command_wait
command_wait:
        ldr     r2, =0x00500000
        mov     r1, #0x10000            @ no command yet
        mov     r0, #0
.Lpoll:
        ldr     r3, [r2, #0x114]        @ doorbell
        cmp     r3, #0
        beq     1f
        ldr     r3, [r2, #0xc0c]
        and     r1, r3, #0xff00
        mov     r1, r1, lsr #8          @ stream
        ldr     r3, [r2, #0xc0c]
        and     r0, r3, #0xff           @ command
1:      ldr     r3, [r2, #0x10c]        @ stop request
        cmp     r3, #0
        movne   r1, #0
        movne   r0, #4
        cmp     r1, #8
        bgt     .Lpoll
        cmp     r0, #5
        bgt     .Lpoll
        orr     r0, r0, r1, lsl #8
        bx      lr
        .ltorg
