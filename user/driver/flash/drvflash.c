#include "driver/flash/drvflash.h"
#include "bootloader/bootloader.h"

extern uint32_t _boot_start;
extern uint32_t _boot_size;
extern uint32_t _meta_slot1_size;
extern uint32_t _meta_slot2_size;
extern uint32_t _checkpoint_start;
extern uint32_t _checkpoint_size;
extern uint32_t _diff_pack_start;
extern uint32_t _diff_pack_size;
extern uint32_t _slot1_start;
extern uint32_t _slot1_size;
extern uint32_t _slot2_start;
extern uint32_t _slot2_size;
extern uint32_t _slot3_start;
extern uint32_t _slot3_size;
extern const uintptr_t *const g_serTablePtr;
extern const uintptr_t *const g_appTablePtr;

static osMutexId_t drvflash_mutex_lock_task = NULL;

static uint8_t drvflash_flag_critical_sector[DRVFLASH_MAX_SECTORS] = {
    1,  // Sector 0: Bootloader (luon khoa cung)
    0,  // Sector 1: Metadata Slot 1
    0,  // Sector 2: Metadata Slot 2
    0,  // Sector 3: Checkpoint
    0,  // Sector 4: Diff Pack
    0,  // Sector 5: Slot 1
    0,  // Sector 6: Slot 2
    0   // Sector 7: Slot 3
};

static osSemaphoreId_t drvflash_Sema[DRVFLASH_MAX_SECTORS] = {NULL};

static drvflash_SectorInfo drvflash_sector_info[DRVFLASH_MAX_SECTORS];

static int drvflash_IsMetaValid(const BootMetaBuffer *buf)
{
    return (buf->meta.magic == BOOT_META_MAGIC) &&
           (buf->meta.seq_num != 0U) &&
           (buf->meta.seq_num != 0xFFFFFFFFU);
}

static void drvflash_LockSlotByAddr(uint32_t addr)
{
    for (uint8_t s = 5U; s < DRVFLASH_MAX_SECTORS; s++) {
        uint32_t base = drvflash_sector_info[s].address;
        uint32_t size = drvflash_sector_info[s].size;
        if (addr >= base && addr < (base + size)) {
            drvflash_flag_critical_sector[s] = 1U;
            break;
        }
    }
}

drvflash_Status drvflash_Init(void)
{
    drvflash_Status status = drvflash_OK;

    const uint32_t sector_addrs[DRVFLASH_MAX_SECTORS] = {
        (uint32_t)&_boot_start,
        (uint32_t)&_meta_slot1_start,
        (uint32_t)&_meta_slot2_start,
        (uint32_t)&_checkpoint_start,
        (uint32_t)&_diff_pack_start,
        (uint32_t)&_slot1_start,
        (uint32_t)&_slot2_start,
        (uint32_t)&_slot3_start
    };
    const uint32_t sector_sizes[DRVFLASH_MAX_SECTORS] = {
        (uint32_t)&_boot_size,
        (uint32_t)&_meta_slot1_size,
        (uint32_t)&_meta_slot2_size,
        (uint32_t)&_checkpoint_size,
        (uint32_t)&_diff_pack_size,
        (uint32_t)&_slot1_size,
        (uint32_t)&_slot2_size,
        (uint32_t)&_slot3_size
    };

    drvflash_mutex_lock_task = osMutexNew(NULL);
    for (uint8_t i = 0; i < DRVFLASH_MAX_SECTORS; i++) {
        drvflash_sector_info[i].address   = sector_addrs[i];
        drvflash_sector_info[i].size      = sector_sizes[i];
        drvflash_sector_info[i].write_ptr = sector_addrs[i];
        drvflash_flag_critical_sector[i]  = (i == 0U) ? 1U : 0U;
        drvflash_Sema[i] = osSemaphoreNew(1, 1, NULL);
    }

    /* Doc BootMetaTable dang active de khoa Sector Metadata active va cac Slot STABLE/TESTING */
    const BootMetaBuffer *m1 = (const BootMetaBuffer *)&_meta_slot1_start;
    const BootMetaBuffer *m2 = (const BootMetaBuffer *)&_meta_slot2_start;
    int v1 = drvflash_IsMetaValid(m1);
    int v2 = drvflash_IsMetaValid(m2);
    const BootMetaBuffer *active_meta = NULL;
    uint8_t active_meta_sector = 0U;

    if (v1 && v2) {
        if (m2->meta.seq_num > m1->meta.seq_num) {
            active_meta = m2;
            active_meta_sector = 2U;
        } else {
            active_meta = m1;
            active_meta_sector = 1U;
        }
    } else if (v1) {
        active_meta = m1;
        active_meta_sector = 1U;
    } else if (v2) {
        active_meta = m2;
        active_meta_sector = 2U;
    }

    if (active_meta != NULL) {
        drvflash_flag_critical_sector[active_meta_sector] = 1U;
        for (uint8_t i = 0U; i < BOOT_SLOT_COUNT; i++) {
            uint8_t st = active_meta->meta.slots[i].state;
            if (st == STATE_STABLE || st == STATE_TESTING) {
                drvflash_flag_critical_sector[5U + i] = 1U;
            }
        }
    } else {
        /* Metadata khong hop le -> khoa an toan ca 2 Meta va 3 Slot */
        drvflash_flag_critical_sector[1] = 1U;
        drvflash_flag_critical_sector[2] = 1U;
        drvflash_flag_critical_sector[5] = 1U;
        drvflash_flag_critical_sector[6] = 1U;
        drvflash_flag_critical_sector[7] = 1U;
    }

    /* Lop bao hiem: luon khoa Slot chua Service va App dang thuc thi thuc te */
    drvflash_LockSlotByAddr((uint32_t)(uintptr_t)g_serTablePtr);
    drvflash_LockSlotByAddr((uint32_t)(uintptr_t)g_appTablePtr);

    status = drvflash_CheckHealth();
    if (status != drvflash_OK) drvflash_DeInit(); // Clean up if initialization failed
    return status;
}
drvflash_Status drvflash_DeInit(void)
{
    drvflash_Status status = drvflash_OK;
    if (drvflash_mutex_lock_task != NULL) {
        osStatus_t stat = osMutexDelete(drvflash_mutex_lock_task);
        drvflash_mutex_lock_task = NULL;
        if (stat != osOK) status = drvflash_ERROR;
    }
    for(int8_t i = 0; i < DRVFLASH_MAX_SECTORS; i++) {
        if (drvflash_Sema[i] != NULL) {
            osStatus_t stat = osSemaphoreDelete(drvflash_Sema[i]);
            drvflash_Sema[i] = NULL;
            if (stat != osOK) status = drvflash_ERROR;
        }
    }
    return status;
}
drvflash_Status drvflash_CheckHealth(void)
{
    drvflash_Status status = drvflash_OK;
    if( (drvflash_mutex_lock_task == NULL) ) status = drvflash_ERROR;
     for(uint8_t i = 0; i < DRVFLASH_MAX_SECTORS; i++) {
        if (drvflash_Sema[i] == NULL) {
            status = drvflash_ERROR;
            break;
        }
    }
    return status;
}
drvflash_Status drvflash_Unlock(uint8_t sector, uint32_t timeout){
    
    drvflash_Status status = drvflash_OK;

    if( (drvflash_CheckHealth() != drvflash_OK  ) ||
        (sector >= DRVFLASH_MAX_SECTORS         ) ||
        (drvflash_flag_critical_sector[sector]  ) ) return drvflash_ERROR; // Cannot unlock critical sectors

    if(osSemaphoreAcquire(drvflash_Sema[sector], timeout) != osOK) status = drvflash_BUSY;

    return status;
};

drvflash_Status drvflash_Lock(uint8_t sector){
    drvflash_Status status = drvflash_OK;

    if( (drvflash_CheckHealth() != drvflash_OK    ) ||
        (sector >= DRVFLASH_MAX_SECTORS           ) ||
        (drvflash_flag_critical_sector[sector]    ) ) return drvflash_ERROR;

    osSemaphoreRelease(drvflash_Sema[sector]);

    return status;
}
drvflash_Status drvflash_Erase(uint8_t sector,uint32_t timeout)
{
    if( (drvflash_CheckHealth() != drvflash_OK  ) || 
        (sector >= DRVFLASH_MAX_SECTORS         ) ) return drvflash_ERROR; // Sector đang bị khóa
    if(drvflash_flag_critical_sector[sector]) return drvflash_ERROR; // Không được xóa các sector quan trọng
    if (osSemaphoreGetCount(drvflash_Sema[sector]) != 0) return drvflash_ERROR; // Sector đang bị khóa
    if(osMutexAcquire(drvflash_mutex_lock_task, timeout) != osOK) return drvflash_BUSY;

    drvflash_SectorInfo *info = &drvflash_sector_info[sector];
  
    FLASH_EraseInitTypeDef eraseInitStruct;
    eraseInitStruct.TypeErase    = FLASH_TYPEERASE_SECTORS;
    eraseInitStruct.Sector       = sector;
    eraseInitStruct.NbSectors    = 1;
    eraseInitStruct.VoltageRange = FLASH_VOLTAGE_RANGE_3;

    uint32_t SectorError = 0;
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP   | 
                           FLASH_FLAG_OPERR | 
                           FLASH_FLAG_WRPERR|        
                           FLASH_FLAG_PGAERR| 
                           FLASH_FLAG_PGPERR| 
                           FLASH_FLAG_PGSERR);

    drvflash_Status status = drvflash_OK;

    if (HAL_FLASH_Unlock() == HAL_OK) {
        if (HAL_FLASHEx_Erase(&eraseInitStruct, &SectorError) != HAL_OK) {
            status = drvflash_ERROR;
        }
        HAL_FLASH_Lock();
        
        __HAL_FLASH_DATA_CACHE_DISABLE();
        __HAL_FLASH_DATA_CACHE_RESET();
        __HAL_FLASH_DATA_CACHE_ENABLE();
    } else status = drvflash_ERROR;
    if (status == drvflash_OK) info->write_ptr = info->address; // Reset the current address after erase
    osMutexRelease(drvflash_mutex_lock_task);
    return status;
}

drvflash_Status drvflash_Write(uint8_t sector, const uint8_t *data, uint32_t size,uint32_t timeout)
{
    drvflash_Status status = drvflash_OK;

    if( (drvflash_CheckHealth() != drvflash_OK                          ) ||
        (sector >= DRVFLASH_MAX_SECTORS || data == NULL || size == 0 ) ) return drvflash_ERROR; // Sector is locked
    if(drvflash_flag_critical_sector[sector]) return drvflash_ERROR;
    drvflash_SectorInfo *info = &drvflash_sector_info[sector];
    if (info->write_ptr - info->address + size > info->size) return drvflash_DATA_OVERFLOW; // 
    if (osSemaphoreGetCount(drvflash_Sema[sector]) != 0) return drvflash_ERROR;
    if(osMutexAcquire(drvflash_mutex_lock_task, timeout) != osOK) return drvflash_ERROR;

    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP   | 
                           FLASH_FLAG_OPERR | 
                           FLASH_FLAG_WRPERR|        
                           FLASH_FLAG_PGAERR| 
                           FLASH_FLAG_PGPERR| 
                           FLASH_FLAG_PGSERR);
    
    
    if (HAL_FLASH_Unlock() == HAL_OK) 
    {
        for (uint32_t i = 0; i < size; ) {
            if ((size - i) >= 4) {
                uint32_t temp = (uint32_t)data[i] | 
                               ((uint32_t)data[i + 1] << 8) | 
                               ((uint32_t)data[i + 2] << 16) | 
                               ((uint32_t)data[i + 3] << 24);

                if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, info->write_ptr + i, (uint64_t)temp) != HAL_OK) {
                    status = drvflash_ERROR;
                    break;
                }
                i += 4;
            } else {
                if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_BYTE, info->write_ptr + i, (uint64_t)data[i]) != HAL_OK) {
                    status = drvflash_ERROR;
                    break;
                }
                i++;
            }
        }
        HAL_FLASH_Lock();
        
   
        __HAL_FLASH_DATA_CACHE_DISABLE();
        __HAL_FLASH_DATA_CACHE_RESET();
        __HAL_FLASH_DATA_CACHE_ENABLE();
    } 
    else status = drvflash_ERROR;

    if (status == drvflash_OK) info ->write_ptr += size;
    osMutexRelease(drvflash_mutex_lock_task);

    return status;
}

drvflash_Status drvflash_GetSectorInfo(uint8_t sector, drvflash_SectorInfo *info)
{
     if( (drvflash_CheckHealth() != drvflash_OK ) || 
        (sector >= DRVFLASH_MAX_SECTORS         ) ||
        (info == NULL                           ) ) return drvflash_ERROR;
    *info = drvflash_sector_info[sector];
    return drvflash_OK;
}

drvflash_Status drvflash_SetWritePtr(uint8_t sector, uint32_t address){
    
    drvflash_Status status = drvflash_OK;
    
    if( (drvflash_CheckHealth() != drvflash_OK ) || 
        (sector >= DRVFLASH_MAX_SECTORS         ) ||
        (address < drvflash_sector_info[sector].address) ||
        (address > drvflash_sector_info[sector].address + drvflash_sector_info[sector].size) ) return drvflash_ERROR;
    if (osSemaphoreGetCount(drvflash_Sema[sector]) != 0) return drvflash_ERROR;
    if (address > drvflash_sector_info[sector].address + drvflash_sector_info[sector].size) return drvflash_ERROR;
    drvflash_sector_info[sector].write_ptr = address;
    return status;
}