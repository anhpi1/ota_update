#ifndef SEROTA_H
#define SEROTA_H

#include <stdint.h>

/* ========================================================================== */
/* KIỂU DỮ LIỆU & CALLBACK PUBLIC                                             */
/* ========================================================================== */

typedef enum {
    serota_OK=0,
    serota_ERROR
} serota_Status;


/* Con trỏ hàm truyền/nhận dữ liệu tầng vật lý (UART / LoRa) */
typedef serota_Status (*serota_WriteFn)(const uint8_t *data, uint16_t length, uint32_t timeout);
typedef serota_Status (*serota_ReadFn)(uint8_t *data, uint16_t *length, uint32_t timeout);

/* ========================================================================== */
/* API PUBLIC                                                                 */
/* ========================================================================== */

serota_Status serota_Init(serota_WriteFn write_fn, serota_ReadFn read_fn);
serota_Status serota_DeInit(void);
serota_Status serota_CheckHealth(void);
serota_Status serota_ProcessingMsg(uint32_t timeout);
serota_Status serota_MasterUpdate(uint8_t sector, uint32_t timeout);
serota_Status serota_MasterAbort(uint32_t timeout);

#endif /* SEROTA_H */