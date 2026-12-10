.syntax unified
.cpu cortex-m4
.thumb

/* Bang mo ta 8 words (32 bytes = 0x20) co dinh tai dau Service */
.section .service_vector, "a"
.global g_serviceVectors
    g_serviceVectors:
        .word _si_service_data    /* Word 0: LMA nguon Flash cua data */
        .word _s_service_data     /* Word 1: VMA dich RAM bat dau data */
        .word _e_service_data     /* Word 2: VMA dich RAM ket thuc data */
        .word _s_service_bss      /* Word 3: RAM bat dau bss */
        .word _e_service_bss      /* Word 4: RAM ket thuc bss */
        .word 0x53455256          /* Word 5: Magic "SERV" */
        .word 0                   /* Word 6: Du phong */
        .word 0                   /* Word 7: Du phong */
