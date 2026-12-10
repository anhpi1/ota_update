#include "drvcrc.h"
#include <string.h>


static CRC_HandleTypeDef *drvcrc_crc = NULL;

static osMutexId_t drvcrc_Mutex = NULL;

static uint32_t *buff = NULL;

static uint32_t buff_length = 0;

drvcrc_Status drvcrc_Init(CRC_HandleTypeDef *crc, uint32_t *buffer, uint32_t buffer_length)
{
    drvcrc_Status status = drvcrc_OK;
    if(crc == NULL) return drvcrc_ERROR;
    if(buffer == NULL) return drvcrc_ERROR;
    if(buffer_length == 0) return drvcrc_ERROR;
    if (HAL_CRC_GetState(crc) != HAL_CRC_STATE_READY) return drvcrc_ERROR;

    drvcrc_crc = crc;
    drvcrc_Mutex = osMutexNew(NULL);
    buff = buffer;
    buff_length = buffer_length;

    if (drvcrc_CheckHealth() != drvcrc_OK) status = drvcrc_ERROR;
    if(status != drvcrc_OK) drvcrc_DeInit();

    return status;
}
drvcrc_Status drvcrc_DeInit(void)
{
    drvcrc_Status status = drvcrc_OK;

    if(drvcrc_crc != NULL) drvcrc_crc = NULL;

    if (drvcrc_Mutex != NULL) {
        osStatus_t stat = osMutexDelete(drvcrc_Mutex);
        drvcrc_Mutex = NULL;
        if (stat != osOK) status = drvcrc_ERROR;
    }

    if(buff != NULL) buff = NULL;
    if(buff_length != 0) buff_length = 0;
    return status;
}

drvcrc_Status drvcrc_CheckHealth(void)
{
    drvcrc_Status status = drvcrc_OK;
    if( (drvcrc_crc == NULL)    ||
        (drvcrc_Mutex == NULL)  ) status = drvcrc_ERROR;
    if (HAL_CRC_GetState(drvcrc_crc) == HAL_CRC_STATE_RESET) return drvcrc_ERROR;

    if (buff == NULL) return drvcrc_ERROR;
    if (buff_length == 0) return drvcrc_ERROR;

    
    return status;
}

drvcrc_Status drvcrc_CaculateCRC(const uint32_t *data, uint32_t length,uint32_t *result, uint32_t timeout)
{
    drvcrc_Status status = drvcrc_OK;
    if(drvcrc_CheckHealth() != drvcrc_OK) return drvcrc_ERROR;
    if( (data == NULL || result == NULL)    ||
        (length == 0)                       ||
        (length >= buff_length)              ) return drvcrc_ERROR;

    if(osMutexAcquire(drvcrc_Mutex, timeout) != osOK) return drvcrc_BUSY;
    
    memcpy(buff, data, length * sizeof(uint32_t));

    *result = HAL_CRC_Calculate(drvcrc_crc, buff, length);
    osMutexRelease(drvcrc_Mutex);

    return status;
}