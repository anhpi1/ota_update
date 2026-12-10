.syntax unified
.cpu cortex-m4
.thumb

.section .boot_vector, "a"

.global g_bootVectors
    g_bootVectors:
        .word _estack
        .word Boot_Reset_Handler

.section .text
.global Boot_Reset_Handler

.type Boot_Reset_Handler, %function
    Boot_Reset_Handler:
        bl bootloader
        b  .