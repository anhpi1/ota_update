#include "appstart.h"
#include "service/ota/serota.h"
#include <string.h>

drvuart_Handle uartHandleDebug;
drvuart_Handle uartHandleOTA;


//////////////////////////////////////////////////////////////////
// khởi tạo task rtos
//////////////////////////////////////////////////////////////////

static osThreadId_t appstart_OtaTaskHandle = NULL;

static const osThreadAttr_t appstart_OtaTask_attributes = {
    .name = "otaTask",
    .stack_size = 512 * 4, // 2 KB
    .priority = (osPriority_t)osPriorityNormal,
};

static void appstart_OtaLoop(void *argument);

static appstart_Status appstart_StartTasks(void)
{
    appstart_Status status = appstart_OK;
    // Task OTA đã được khởi tạo trong appstart_Init
    if (appstart_OtaTaskHandle == NULL)
    {
        appstart_OtaTaskHandle = osThreadNew(appstart_OtaLoop, NULL, &appstart_OtaTask_attributes);
        if (appstart_OtaTaskHandle == NULL) status = appstart_ERROR;
    }

    return status;
}

static void appstart_OtaLoop(void *argument)
{
    (void)argument;

    for (;;)
    {
        (void)serota_ProcessingMsg(15000U);
    }
}

static serota_Status appstart_OtaWrite(const uint8_t *data, uint16_t length, uint32_t timeout)
{
    if (drvuart_Transmit(&uartHandleOTA, data, length, timeout) != drvuart_OK) {
        return serota_ERROR;
    }
    return serota_OK;
}

static serota_Status appstart_OtaRead(uint8_t *data, uint16_t *length, uint32_t timeout)
{
    if (drvuart_Receive(&uartHandleOTA, data, length, timeout) != drvuart_OK) {
        return serota_ERROR;
    }
    return serota_OK;
}
//////////////////////////////////////////////////////////////////
// khởi tạo dịch vụ
//////////////////////////////////////////////////////////////////


static uint32_t buff_crc[APPSTART_MAX_CRC_BUFF] = {0};


appstart_Status appstart_Init(UART_HandleTypeDef *huart1, UART_HandleTypeDef *huart2, CRC_HandleTypeDef *hcrc, sercli_CommandStruct *cmd_list)
{
    appstart_Status status = appstart_OK;
    if (drvuart_Init(&uartHandleDebug, huart1) != drvuart_OK) status = appstart_ERROR;
    if (drvuart_Init(&uartHandleOTA, huart2) != drvuart_OK) status = appstart_ERROR;
    if (drvflash_Init() != drvflash_OK) status = appstart_ERROR;
    if (drvcrc_Init(hcrc,buff_crc,APPSTART_MAX_CRC_BUFF) != drvcrc_OK) status = appstart_ERROR;
    if (serlog_Init(&uartHandleDebug) != serlog_OK) status = appstart_ERROR;
    if (sercli_Init(&uartHandleDebug, cmd_list) != sercli_OK) status = appstart_ERROR;
    if (serbackup_Init() != serbackup_OK) status = appstart_ERROR;
    if (serota_Init(appstart_OtaWrite, appstart_OtaRead) != serota_OK) status = appstart_ERROR;

    /* APP2 mặc định chạy vai trò Master — không bật Task lắng nghe Slave để tránh tranh RX Mutex với ota_send */
    // appstart_StartTasks();
    
    if (status != appstart_OK && appstart_CheckHealth() != appstart_OK) {
        appstart_DeInit(); // Clean up if initialization failed
    }
    return status;
}

appstart_Status appstart_DeInit(void){
    // không tắt dịch vụ log và cli để còn xem lỗi
    appstart_Status status = appstart_OK;
    if (serota_DeInit() != serota_OK) status = appstart_ERROR;
    if (serbackup_DeInit() != serbackup_OK) status = appstart_ERROR;
    // if (sercli_DeInit() != sercli_OK) status = appstart_ERROR;
    // if (serlog_DeInit() != serlog_OK) status = appstart_ERROR; 
    if (drvcrc_DeInit() != drvcrc_OK) status = appstart_ERROR;
    if (drvflash_DeInit() != drvflash_OK) status = appstart_ERROR;
    if (drvuart_DeInit(&uartHandleOTA) != drvuart_OK) status = appstart_ERROR;
    // if (drvuart_DeInit(&uartHandleDebug) != drvuart_OK) status = appstart_ERROR;
    return status;
}
appstart_Status appstart_CheckHealth(void){
    if (drvuart_CheckHealth(&uartHandleDebug) != drvuart_OK) return appstart_ERROR;
    if (drvuart_CheckHealth(&uartHandleOTA) != drvuart_OK) return appstart_ERROR;
    if (drvflash_CheckHealth() != drvflash_OK) return appstart_ERROR;
    if (drvcrc_CheckHealth() != drvcrc_OK) return appstart_ERROR;
    if (serlog_CheckHealth() != serlog_OK) return appstart_ERROR;
    if (sercli_CheckHealth() != sercli_OK) return appstart_ERROR;
    if (serbackup_CheckHealth() != serbackup_OK) return appstart_ERROR;
    if (serota_CheckHealth() != serota_OK) return appstart_ERROR;
    return appstart_OK;
}

