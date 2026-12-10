#ifndef BOOTLOADER_H
#define BOOTLOADER_H

#include <stdint.h>
#include <stddef.h>
#include "stm32f4xx.h"
#include "sha/sha256.h"

#define BOOT_FLASH_KEY1     0x45670123U
#define BOOT_FLASH_KEY2     0xCDEF89ABU

/* Legacy: tam giu cho serota.c chua nang cap sang BootMetaTable */
extern uint8_t _meta_slot1_start[];
extern uint8_t _meta_slot2_start[];
#define ADDR_APP1_INFO      ((uint32_t)_meta_slot1_start)
#define ADDR_APP2_INFO      ((uint32_t)_meta_slot2_start)

#define BOOT_SLOT_COUNT     3U
#define BOOT_META_MAGIC     0x4D455441U  /* "META" */
#define BOOT_SERV_MAGIC     0x53455256U  /* "SERV" */
#define BOOT_SAPI_MAGIC     0x53415049U  /* "SAPI" */
#define BOOT_AAPI_MAGIC     0x41415049U  /* "AAPI" */
#define BOOT_SAPI_OFFSET    0x20U        /* Ngay sau g_serviceVectors (8 words) */
#define BOOT_AAPI_OFFSET    0x200U       /* Ngay sau .isr_vector (128 words) */

#define STATE_ERASED        0xFFU
#define STATE_TESTING       0xFDU        /* 0b11111101: Anh moi nap, dang thu nghiem */
#define STATE_STABLE        0xFCU        /* 0b11111100: Anh da xac nhan on dinh */
#define STATE_BAD           0x00U        /* 0b00000000: Anh hong / cu, cam khoi dong */

#define SLOT_TYPE_EMPTY     0xFFU
#define SLOT_TYPE_APP       0x01U
#define SLOT_TYPE_SERVICE   0x02U

typedef struct {
    uint8_t  sha256[SHA256_BLOCK_SIZE];
    uint8_t  boot_count;
    uint8_t  state;
    uint8_t  type;
    uint8_t  reserved;
    uint32_t image_size;
} BootSlotMeta;

typedef struct {
    uint32_t     magic;
    uint32_t     seq_num;
    BootSlotMeta slots[BOOT_SLOT_COUNT];
} BootMetaTable;

typedef union {
    BootMetaTable meta;
    uint8_t       bytes[sizeof(BootMetaTable)];
} BootMetaBuffer;

typedef struct {
    uint32_t src_data;
    uint32_t dst_data;
    uint32_t end_data;
    uint32_t dst_bss;
    uint32_t end_bss;
    uint32_t magic;
} BootServiceDesc;


int bootloader(void);
int caculate_sha256(const BYTE *data, uint32_t len, const BYTE *hash_target);
void compute_sha256(const BYTE *data, uint32_t len, BYTE *hash_out);
int write_flash(uint32_t address, const BYTE *data, uint32_t len);
int prepare_ram_environment(uint32_t app_addr, uint32_t app_size, uint32_t ser_addr, uint32_t ser_size);
int boot_FlashUnlock(void);
void boot_FlashLock(void);
int boot_FlashWriteByte(uint32_t address, uint8_t data);

#endif