#include "serbackup.h"

typedef union {
    uint32_t words[1U + SERBACKUP_MAX_DATA_WORDS + 1U];
    uint8_t  bytes[(1U + SERBACKUP_MAX_DATA_WORDS + 1U) * 4U];
    struct {
        serbackup_Header header;
        uint32_t         payload[SERBACKUP_MAX_DATA_WORDS + 1U]; /* phan tu [payload_words] la CRC */
    } rec;
} serbackup_Record;

static serbackup_Record serbackup_cache[SERBACKUP_MAX_INDEX_TABLE];
static uint8_t          serbackup_cache_count = 0U;
static osMutexId_t      serbackup_Mutex = NULL;

static inline uint32_t serbackup_BytesToWords(uint16_t size_bytes)
{
    return ((uint32_t)size_bytes + 3U) >> 2;
}

static inline uint32_t serbackup_RecordBytes(uint16_t size_bytes)
{
    return 4U + serbackup_BytesToWords(size_bytes) * 4U + 4U;
}

static int8_t serbackup_FindCacheIndex(uint8_t id_data)
{
    for (uint8_t i = 0U; i < serbackup_cache_count; i++)
    {
        if (serbackup_cache[i].rec.header.id_data == id_data)
        {
            return (int8_t)i;
        }
    }
    return -1;
}

static uint8_t serbackup_IsRegionErased(uint32_t start_addr, uint32_t end_addr)
{
    for (uint32_t p = start_addr; p < end_addr; p += 4U)
    {
        if (*(const uint32_t *)p != 0xFFFFFFFFU)
        {
            return 0U;
        }
    }
    return 1U;
}

/*
 * Tra ve:
 *   1  : ban ghi hop le tai rec_addr (out_rec_bytes la tong so byte ban ghi)
 *   0  : khong phai ban ghi hop le
 *  -1  : loi drvcrc / timeout
 */
static int8_t serbackup_ValidateRecordAt(uint32_t rec_addr, serbackup_Record *out_rec, uint32_t *out_rec_bytes, uint32_t timeout)
{
    const uint32_t sector_end = SERBACKUP_ADDR_SECTOR + SERBACKUP_SIZE_SECTOR;

    if ((rec_addr & 3U) != 0U || (rec_addr + sizeof(serbackup_Header)) > sector_end)
    {
        return 0;
    }

    if (*(const uint8_t *)rec_addr != SERBACKUP_MAGIC_START)
    {
        return 0;
    }

    serbackup_Header header;
    memcpy(&header, (const void *)rec_addr, sizeof(serbackup_Header));
    if (header.length == 0U || header.length > SERBACKUP_MAX_DATA_LENGTH)
    {
        return 0;
    }

    uint32_t payload_words = serbackup_BytesToWords(header.length);
    uint32_t rec_bytes = serbackup_RecordBytes(header.length);
    if ((rec_addr + rec_bytes) > sector_end)
    {
        return 0;
    }

    serbackup_Record temp_record = {0};
    memcpy(temp_record.bytes, (const void *)rec_addr, rec_bytes);

    uint32_t crc_calc = 0U;
    if (drvcrc_CaculateCRC(temp_record.rec.payload, payload_words, &crc_calc, timeout) != drvcrc_OK)
    {
        return -1;
    }

    if (crc_calc != temp_record.rec.payload[payload_words])
    {
        return 0;
    }

    if (out_rec != NULL)
    {
        memcpy(out_rec, &temp_record, sizeof(serbackup_Record));
    }
    if (out_rec_bytes != NULL)
    {
        *out_rec_bytes = rec_bytes;
    }
    return 1;
}

/*
 * Yeu cau ben goi da khoa serbackup_Mutex (hoac dang trong serbackup_Init)
 * va da goi drvflash_Unlock(SERBACKUP_NAME_SECTOR, ...).
 */
static serbackup_Status serbackup_CompactLocked(uint32_t timeout)
{
    if (drvflash_Erase(SERBACKUP_NAME_SECTOR, timeout) != drvflash_OK)
    {
        return serbackup_BUSY;
    }

    for (uint8_t k = 0U; k < serbackup_cache_count; k++)
    {
        uint32_t rec_bytes = serbackup_RecordBytes(serbackup_cache[k].rec.header.length);
        if (drvflash_Write(SERBACKUP_NAME_SECTOR, serbackup_cache[k].bytes, rec_bytes, timeout) != drvflash_OK)
        {
            return serbackup_ERROR;
        }
    }

    return serbackup_OK;
}

serbackup_Status serbackup_Init(void)
{
    serbackup_Status status = serbackup_OK;
    if (drvflash_CheckHealth() != drvflash_OK) return serbackup_ERROR;
    if (drvcrc_CheckHealth() != drvcrc_OK) return serbackup_ERROR;

    memset(serbackup_cache, 0, sizeof(serbackup_cache));
    serbackup_cache_count = 0U;

    serbackup_Mutex = osMutexNew(NULL);
    if (serbackup_Mutex == NULL) return serbackup_ERROR;

    // Tim ban ghi cuoi cung bang tim kiem nhi phan (can bien 4-byte)
    const uint32_t sector_end = SERBACKUP_ADDR_SECTOR + SERBACKUP_SIZE_SECTOR;
    const uint32_t cua_so_quet = (4U + SERBACKUP_MAX_DATA_WORDS * 4U + 4U) + 8U;

    uint32_t addr_left = SERBACKUP_ADDR_SECTOR;
    uint32_t addr_right = sector_end;
    uint8_t  found_anys = 0U;
    uint32_t rec_bytes = 0U;

    for (uint32_t i = 0U; i < SERBACKUP_MAX_STEP; i++)
    {
        if ((addr_right - addr_left) <= cua_so_quet) break;

        uint32_t addr = (addr_left + (addr_right - addr_left) / 2U) & ~3U;
        uint8_t is_find = 0U;

        for (uint32_t j = 0U; j <= cua_so_quet; j += 4U)
        {
            uint32_t probe = addr + j;
            if (probe >= sector_end) break;

            int8_t v = serbackup_ValidateRecordAt(probe, NULL, &rec_bytes, 0U);
            if (v < 0)
            {
                status = serbackup_BUSY;
                goto search_end;
            }
            if (v > 0)
            {
                addr_left = probe;
                is_find = 1U;
                found_anys = 1U;
                break;
            }
        }

        if (!is_find)
        {
            addr_right = addr;
        }
    }

    // Quet tuyen tinh cua so cuoi [addr_left, addr_right)
    {
        uint32_t p = addr_left;
        while (p < addr_right)
        {
            int8_t v = serbackup_ValidateRecordAt(p, NULL, &rec_bytes, 0U);
            if (v < 0)
            {
                status = serbackup_BUSY;
                break;
            }
            if (v > 0)
            {
                addr_left = p;
                found_anys = 1U;
                p += rec_bytes;
            }
            else
            {
                p += 4U;
            }
        }
    }

search_end:
    if (status == serbackup_BUSY)
    {
        if (drvcrc_CheckHealth() != drvcrc_OK)
        {
            serbackup_DeInit();
            return serbackup_ERROR;
        }
    }

    uint8_t  need_erase = 0U;
    uint8_t  need_compact = 0U;
    uint32_t next_write_ptr = SERBACKUP_ADDR_SECTOR;

    if (status == serbackup_OK && found_anys)
    {
        uint32_t last_backup = addr_left;
        uint32_t cur = SERBACKUP_ADDR_SECTOR;

        // Nap toan bo ban ghi hop le moi nhat vao serbackup_cache
        while (cur <= last_backup)
        {
            serbackup_Record temp_rec;
            uint32_t step = 0U;
            int8_t v = serbackup_ValidateRecordAt(cur, &temp_rec, &step, 0U);
            if (v <= 0)
            {
                need_erase = 1U;
                break;
            }

            int8_t idx = serbackup_FindCacheIndex(temp_rec.rec.header.id_data);
            if (idx >= 0)
            {
                memcpy(&serbackup_cache[idx], &temp_rec, sizeof(serbackup_Record));
            }
            else if (serbackup_cache_count < SERBACKUP_MAX_INDEX_TABLE)
            {
                memcpy(&serbackup_cache[serbackup_cache_count], &temp_rec, sizeof(serbackup_Record));
                serbackup_cache_count++;
            }

            cur += step;
        }

        if (!need_erase)
        {
            next_write_ptr = cur;
            if (!serbackup_IsRegionErased(next_write_ptr, sector_end))
            {
                need_compact = 1U;
            }
        }
    }
    else if (status == serbackup_OK)
    {
        if (!serbackup_IsRegionErased(SERBACKUP_ADDR_SECTOR, sector_end))
        {
            need_erase = 1U;
        }
        next_write_ptr = SERBACKUP_ADDR_SECTOR;
    }
    else
    {
        need_erase = 1U;
    }

    if (drvflash_Unlock(SERBACKUP_NAME_SECTOR, 0U) != drvflash_OK)
    {
        status = serbackup_ERROR;
    }
    else
    {
        if (need_erase)
        {
            if (drvflash_Erase(SERBACKUP_NAME_SECTOR, 0U) != drvflash_OK)
            {
                status = serbackup_ERROR;
            }
            else
            {
                memset(serbackup_cache, 0, sizeof(serbackup_cache));
                serbackup_cache_count = 0U;
                status = serbackup_OK;
            }
        }
        else if (need_compact)
        {
            status = serbackup_CompactLocked(0U);
        }
        else
        {
            if (drvflash_SetWritePtr(SERBACKUP_NAME_SECTOR, next_write_ptr) != drvflash_OK)
            {
                status = serbackup_ERROR;
            }
        }
        drvflash_Lock(SERBACKUP_NAME_SECTOR);
    }

    if (serbackup_OK != serbackup_CheckHealth()) status = serbackup_ERROR;
    if (status != serbackup_OK) serbackup_DeInit();

    return status;
}

serbackup_Status serbackup_SaveCheckpoint(uint8_t id_data, const uint8_t *data, uint16_t size, uint32_t timeout)
{
    serbackup_Status status = serbackup_OK;
    uint8_t flash_unlocked = 0U;

    if (data == NULL || size == 0U || size > SERBACKUP_MAX_DATA_LENGTH) return serbackup_ERROR;
    if (serbackup_CheckHealth() != serbackup_OK) return serbackup_ERROR;
    if (osMutexAcquire(serbackup_Mutex, timeout) != osOK) return serbackup_BUSY;

    int8_t idx = serbackup_FindCacheIndex(id_data);
    if (idx < 0 && serbackup_cache_count >= SERBACKUP_MAX_INDEX_TABLE)
    {
        status = serbackup_FULL_ID;
        goto end;
    }

    uint32_t payload_words = serbackup_BytesToWords(size);
    uint32_t rec_bytes = serbackup_RecordBytes(size);
    serbackup_Record rec_buf = {0};

    rec_buf.rec.header.magic   = SERBACKUP_MAGIC_START;
    rec_buf.rec.header.id_data = id_data;
    rec_buf.rec.header.length  = size;
    memcpy(rec_buf.rec.payload, data, size);

    uint32_t crc = 0U;
    if (drvcrc_CaculateCRC(rec_buf.rec.payload, payload_words, &crc, timeout) != drvcrc_OK)
    {
        status = serbackup_BUSY;
        goto end;
    }
    rec_buf.rec.payload[payload_words] = crc;

    if (drvflash_Unlock(SERBACKUP_NAME_SECTOR, timeout) != drvflash_OK)
    {
        status = serbackup_BUSY;
        goto end;
    }
    flash_unlocked = 1U;

    drvflash_SectorInfo info;
    if (drvflash_GetSectorInfo(SERBACKUP_NAME_SECTOR, &info) != drvflash_OK)
    {
        status = serbackup_ERROR;
        goto end;
    }

    // Neu Sector 3 day -> xoa va ghi lai toan bo cache hien co truoc khi ghi ban moi
    if ((info.write_ptr - info.address + rec_bytes) > info.size)
    {
        status = serbackup_CompactLocked(timeout);
        if (status != serbackup_OK) goto end;
    }

    if (drvflash_Write(SERBACKUP_NAME_SECTOR, rec_buf.bytes, rec_bytes, timeout) != drvflash_OK)
    {
        status = serbackup_BUSY;
        goto end;
    }

    // Cap nhat cache tren RAM sau khi ghi Flash thanh cong
    if (idx >= 0)
    {
        memcpy(&serbackup_cache[idx], &rec_buf, sizeof(serbackup_Record));
    }
    else
    {
        memcpy(&serbackup_cache[serbackup_cache_count], &rec_buf, sizeof(serbackup_Record));
        serbackup_cache_count++;
    }

end:
    if (flash_unlocked)
    {
        drvflash_Lock(SERBACKUP_NAME_SECTOR);
    }

    osMutexRelease(serbackup_Mutex);
    return status;
}

serbackup_Status serbackup_LoadCheckpoint(uint8_t id_data, uint8_t *data, uint16_t size, uint32_t timeout)
{
    serbackup_Status status = serbackup_OK;
    if (data == NULL || size == 0U || size > SERBACKUP_MAX_DATA_LENGTH) return serbackup_ERROR;
    if (serbackup_CheckHealth() != serbackup_OK) return serbackup_ERROR;
    if (osMutexAcquire(serbackup_Mutex, timeout) != osOK) return serbackup_BUSY;

    int8_t idx = serbackup_FindCacheIndex(id_data);
    if (idx < 0 || serbackup_cache[idx].rec.header.length != size)
    {
        status = serbackup_ERROR;
    }
    else
    {
        memcpy(data, serbackup_cache[idx].rec.payload, size);
    }

    osMutexRelease(serbackup_Mutex);
    return status;
}

serbackup_Status serbackup_DeInit(void)
{
    serbackup_Status status = serbackup_OK;
    if (serbackup_Mutex != NULL)
    {
        if (osMutexDelete(serbackup_Mutex) != osOK) status = serbackup_ERROR;
        serbackup_Mutex = NULL;
    }
    memset(serbackup_cache, 0, sizeof(serbackup_cache));
    serbackup_cache_count = 0U;

    return status;
}

serbackup_Status serbackup_CheckHealth(void)
{
    if (serbackup_Mutex == NULL) return serbackup_ERROR;
    if (drvflash_CheckHealth() != drvflash_OK) return serbackup_ERROR;
    if (drvcrc_CheckHealth() != drvcrc_OK) return serbackup_ERROR;

    return serbackup_OK;
}
