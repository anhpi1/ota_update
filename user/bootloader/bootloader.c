#include "bootloader.h"

_Static_assert(sizeof(BootSlotMeta) == 40U, "BootSlotMeta size mismatch");
_Static_assert(sizeof(BootMetaTable) == 128U, "BootMetaTable size mismatch");

extern uint32_t _flash_start;
extern uint32_t _flash_end;
extern uint32_t _slot1_start;
extern uint32_t _slot1_size;
extern uint32_t _slot2_start;
extern uint32_t _slot2_size;
extern uint32_t _slot3_start;
extern uint32_t _slot3_size;

extern uint32_t _ram_service_start;
extern uint32_t _ram_service_end;
extern uint32_t _ram_app_start;
extern uint32_t _ram_app_end;
extern volatile uint32_t g_serTablePtr;
extern volatile uint32_t g_appTablePtr;

static void get_slot_bounds(uint32_t idx, uint32_t *base, uint32_t *size)
{
    if (idx == 0U) {
        *base = (uint32_t)&_slot1_start;
        *size = (uint32_t)&_slot1_size;
    } else if (idx == 1U) {
        *base = (uint32_t)&_slot2_start;
        *size = (uint32_t)&_slot2_size;
    } else {
        *base = (uint32_t)&_slot3_start;
        *size = (uint32_t)&_slot3_size;
    }
}

static int is_meta_valid(const BootMetaBuffer *buf)
{
    return (buf->meta.magic == BOOT_META_MAGIC) &&
           (buf->meta.seq_num != 0U) &&
           (buf->meta.seq_num != 0xFFFFFFFFU);
}

static const BootMetaBuffer *select_active_meta(void)
{
    const BootMetaBuffer *m1 = (const BootMetaBuffer *)&_meta_slot1_start;
    const BootMetaBuffer *m2 = (const BootMetaBuffer *)&_meta_slot2_start;
    int v1 = is_meta_valid(m1);
    int v2 = is_meta_valid(m2);

    if (v1 && v2) {
        return (m2->meta.seq_num > m1->meta.seq_num) ? m2 : m1;
    }
    if (v1) return m1;
    if (v2) return m2;
    return NULL;
}

static int is_factory_hash(const BYTE *hash)
{
    for (uint32_t i = 0U; i < SHA256_BLOCK_SIZE; i++) {
        if (hash[i] != 0xFFU) {
            return 0;
        }
    }
    return 1;
}

static void mark_slot_bad(const BootSlotMeta *slot)
{
    const BYTE bad_state = (BYTE)STATE_BAD;
    write_flash((uint32_t)&slot->state, &bad_state, 1U);
}

static void handle_iwdg_rollback(const BootMetaBuffer *buf)
{
    if (!(RCC->CSR & RCC_CSR_IWDGRSTF)) {
        return;
    }
    RCC->CSR |= RCC_CSR_RMVF;

    for (uint32_t i = 0U; i < BOOT_SLOT_COUNT; i++) {
        const BootSlotMeta *slot = &buf->meta.slots[i];
        if (slot->state == STATE_TESTING) {
            BYTE new_count = (BYTE)(slot->boot_count << 1U);
            write_flash((uint32_t)&slot->boot_count, &new_count, 1U);
            if (new_count < 0xF8U) {
                mark_slot_bad(slot);
            }
        }
    }
}

static int select_slot_by_type(const BootMetaBuffer *buf, uint8_t target_type, uint32_t *out_idx)
{
    /* Luot 1: Uu tien ban STATE_TESTING */
    for (uint32_t i = 0U; i < BOOT_SLOT_COUNT; i++) {
        const BootSlotMeta *slot = &buf->meta.slots[i];
        if (slot->type == target_type && slot->state == STATE_TESTING) {
            uint32_t base = 0U, max_size = 0U;
            get_slot_bounds(i, &base, &max_size);
            uint32_t check_size = (slot->image_size > 0U && slot->image_size <= max_size)
                                      ? slot->image_size : max_size;
            if (caculate_sha256((const BYTE *)base, check_size, slot->sha256) == 0) {
                *out_idx = i;
                return 0;
            }
            mark_slot_bad(slot);
        }
    }

    /* Luot 2: Fallback sang ban STATE_STABLE */
    for (uint32_t i = 0U; i < BOOT_SLOT_COUNT; i++) {
        const BootSlotMeta *slot = &buf->meta.slots[i];
        if (slot->type == target_type && slot->state == STATE_STABLE) {
            uint32_t base = 0U, max_size = 0U;
            get_slot_bounds(i, &base, &max_size);
            uint32_t check_size = (slot->image_size > 0U && slot->image_size <= max_size)
                                      ? slot->image_size : max_size;

            if (is_factory_hash(slot->sha256)) {
                BYTE calculated_hash[SHA256_BLOCK_SIZE];
                compute_sha256((const BYTE *)base, check_size, calculated_hash);
                if (write_flash((uint32_t)slot->sha256, calculated_hash, SHA256_BLOCK_SIZE) == 0) {
                    *out_idx = i;
                    return 0;
                }
            } else if (caculate_sha256((const BYTE *)base, check_size, slot->sha256) == 0) {
                *out_idx = i;
                return 0;
            } else {
                mark_slot_bad(slot);
            }
        }
    }

    return -1;
}

int bootloader(void)
{
    __disable_irq();

    const BootMetaBuffer *buf = select_active_meta();
    if (buf == NULL) {
        while (1);
    }

    handle_iwdg_rollback(buf);

    uint32_t app_addr = 0U;
    int ready = 0;

    /* Toi da 2 luot de tu dong fallback sang STABLE neu ban TESTING loi cau truc/ABI */
    for (uint32_t attempt = 0U; attempt < 2U; attempt++) {
        uint32_t ser_idx = 0U, app_idx = 0U;
        if (select_slot_by_type(buf, SLOT_TYPE_SERVICE, &ser_idx) != 0) {
            break;
        }
        if (select_slot_by_type(buf, SLOT_TYPE_APP, &app_idx) != 0) {
            break;
        }

        uint32_t ser_base = 0U, ser_max = 0U;
        uint32_t app_base = 0U, app_max = 0U;
        get_slot_bounds(ser_idx, &ser_base, &ser_max);
        get_slot_bounds(app_idx, &app_base, &app_max);

        uint32_t ser_size = (buf->meta.slots[ser_idx].image_size > 0U &&
                             buf->meta.slots[ser_idx].image_size <= ser_max)
                                ? buf->meta.slots[ser_idx].image_size : ser_max;
        uint32_t app_size = (buf->meta.slots[app_idx].image_size > 0U &&
                             buf->meta.slots[app_idx].image_size <= app_max)
                                ? buf->meta.slots[app_idx].image_size : app_max;

        if (prepare_ram_environment(app_base, app_size, ser_base, ser_size) == 0) {
            app_addr = app_base;
            ready = 1;
            break;
        }

        if (buf->meta.slots[ser_idx].state == STATE_TESTING) {
            mark_slot_bad(&buf->meta.slots[ser_idx]);
        } else if (buf->meta.slots[app_idx].state == STATE_TESTING) {
            mark_slot_bad(&buf->meta.slots[app_idx]);
        } else {
            break;
        }
    }

    if (!ready) {
        while (1);
    }

    /* Tro thang bang ngat VTOR ve dau Slot App tren Flash */
    SCB->VTOR = app_addr;
    __DSB();
    __ISB();

    /* Nap MSP va nhay thang sang Reset_Handler cua App */
    uint32_t app_msp = *(volatile uint32_t *)app_addr;
    uint32_t app_reset_handler_addr = *(volatile uint32_t *)(app_addr + 4U);
    __set_MSP(app_msp);
    void (*app_reset_handler)(void) = (void (*)(void))app_reset_handler_addr;
    app_reset_handler();

    while (1);
}

void compute_sha256(const BYTE *data, uint32_t len, BYTE *hash_out)
{
    SHA256_CTX ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, data, len);
    sha256_final(&ctx, hash_out);
}

int caculate_sha256(const BYTE *data, uint32_t len, const BYTE *hash_target)
{
    BYTE hash[SHA256_BLOCK_SIZE];
    compute_sha256(data, len, hash);

    for (uint32_t i = 0U; i < SHA256_BLOCK_SIZE; i++) {
        if (hash[i] != hash_target[i]) {
            return -1;
        }
    }
    return 0;
}

int write_flash(uint32_t address, const BYTE *data, uint32_t len)
{
    if (address < (uint32_t)&_flash_start || (address + len) > (uint32_t)&_flash_end || data == NULL || len == 0U) {
        return -1;
    }

    if (boot_FlashUnlock() != 0) {
        return -2;
    }

    FLASH->SR = (FLASH_SR_EOP   | FLASH_SR_OPERR |
                 FLASH_SR_WRPERR| FLASH_SR_PGAERR|
                 FLASH_SR_PGPERR| FLASH_SR_PGSERR);

    for (size_t i = 0U; i < len; i++) {
        if (boot_FlashWriteByte(address + i, data[i]) != 0) {
            boot_FlashLock();
            return -3;
        }
    }

    boot_FlashLock();
    return 0;
}

int boot_FlashUnlock(void)
{
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = BOOT_FLASH_KEY1;
        FLASH->KEYR = BOOT_FLASH_KEY2;

        if (FLASH->CR & FLASH_CR_LOCK) {
            return -1;
        }
    }

    return 0;
}

void boot_FlashLock(void)
{
    FLASH->CR |= FLASH_CR_LOCK;
}

int boot_FlashWriteByte(uint32_t address, uint8_t data)
{
    while (FLASH->SR & FLASH_SR_BSY);

    FLASH->CR &= ~FLASH_CR_PSIZE;
    FLASH->CR |= FLASH_CR_PG;

    *(volatile uint8_t *)address = data;
    __DSB();

    while (FLASH->SR & FLASH_SR_BSY);

    FLASH->CR &= ~FLASH_CR_PG;

    if (FLASH->SR & (FLASH_SR_WRPERR | FLASH_SR_PGAERR | FLASH_SR_PGPERR | FLASH_SR_PGSERR)) {
        FLASH->SR = (FLASH_SR_WRPERR | FLASH_SR_PGAERR | FLASH_SR_PGPERR | FLASH_SR_PGSERR);
        return -1;
    }

    return 0;
}

int prepare_ram_environment(uint32_t app_addr, uint32_t app_size, uint32_t ser_addr, uint32_t ser_size)
{
    const BootServiceDesc *serv_desc = (const BootServiceDesc *)ser_addr;
    const uint32_t ram_ser_start = (uint32_t)&_ram_service_start;
    const uint32_t ram_ser_end   = (uint32_t)&_ram_service_end;
    const uint32_t ram_app_start = (uint32_t)&_ram_app_start;
    const uint32_t ram_app_end   = (uint32_t)&_ram_app_end;

    /* 1. Kiem tra magic "SERV" cua Service */
    if (serv_desc->magic != BOOT_SERV_MAGIC) {
        return -1;
    }

    /* 2. Kiem tra bien .service_data va .service_bss */
    uint32_t src_data = serv_desc->src_data;
    uint32_t dst_data = serv_desc->dst_data;
    uint32_t end_data = serv_desc->end_data;
    uint32_t dst_bss  = serv_desc->dst_bss;
    uint32_t end_bss  = serv_desc->end_bss;

    if (dst_data > end_data || dst_bss > end_bss) {
        return -2;
    }
    uint32_t data_bytes = end_data - dst_data;
    if (src_data < ser_addr || (src_data + data_bytes) > (ser_addr + ser_size)) {
        return -3;
    }
    if (dst_data < ram_ser_start || end_data > ram_ser_end ||
        dst_bss  < ram_ser_start || end_bss  > ram_ser_end) {
        return -4;
    }

    /* 3. Kiem tra bang API "SAPI" / "AAPI" va doi chieu abi_version */
    const uint32_t *sapi = (const uint32_t *)(ser_addr + BOOT_SAPI_OFFSET);
    const uint32_t *aapi = (const uint32_t *)(app_addr + BOOT_AAPI_OFFSET);
    if (sapi[0] != BOOT_SAPI_MAGIC || aapi[0] != BOOT_AAPI_MAGIC) {
        return -5;
    }
    if (sapi[1] != aapi[1]) {
        return -6;
    }

    /* 4. Kiem tra MSP (RAM_APP) va Reset_Handler (Thumb, nam trong Slot App) */
    uint32_t app_msp = *(volatile uint32_t *)app_addr;
    uint32_t app_reset = *(volatile uint32_t *)(app_addr + 4U);
    if (app_msp < ram_app_start || app_msp > ram_app_end) {
        return -7;
    }
    if ((app_reset & 1U) == 0U ||
        (app_reset & ~1U) < app_addr ||
        (app_reset & ~1U) >= (app_addr + app_size)) {
        return -8;
    }

    /* 5. Nap .service_data va xoa 0 .service_bss tren RAM_SERVICE */
    const uint32_t *p_src = (const uint32_t *)src_data;
    uint32_t *p_dst = (uint32_t *)dst_data;
    uint32_t *p_end = (uint32_t *)end_data;
    while (p_dst < p_end) {
        *p_dst++ = *p_src++;
    }

    uint32_t *p_bss = (uint32_t *)dst_bss;
    uint32_t *p_bss_end = (uint32_t *)end_bss;
    while (p_bss < p_bss_end) {
        *p_bss++ = 0U;
    }

    /* 6. Ghi 2 con tro bang API vao RAM_BRIDGE */
    g_serTablePtr = ser_addr + BOOT_SAPI_OFFSET;
    g_appTablePtr = app_addr + BOOT_AAPI_OFFSET;

    return 0;
}
