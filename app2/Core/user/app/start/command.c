#include "stdlib.h"
#include "string.h"
#include "driver/uart/drvuart.h"
#include "driver/flash/drvflash.h"
#include "service/cli/serCli.h"
#include "service/logging/serLog.h"
#include "service/ota/serota.h"


extern drvuart_Handle uartHandleDebug; // Declare the debug UART handle as external
extern drvuart_Handle uartHandleOTA; // Declare the OTA UART handle as external

sercli_Status cmdHelp(const uint8_t argc, const char * const argv[]);
sercli_Status cmdTest(const uint8_t argc, const char * const argv[]);

sercli_Status cmdFlashErase(const uint8_t argc, const char * const argv[]);
sercli_Status cmdFlashWrite(const uint8_t argc, const char * const argv[]);
sercli_Status cmdFlashGetInfo(const uint8_t argc, const char * const argv[]);
sercli_Status cmdOtaSend(const uint8_t argc, const char * const argv[]);
sercli_Status cmdApp2Test(const uint8_t argc, const char * const argv[]);

const sercli_CommandStruct command_list[] = {
    {"help", cmdHelp, "Display this help message"},
    {"test", cmdTest, "Test command for demonstration"},
    {"flash_erase", cmdFlashErase, "Erase a specific flash sector. Usage: flash_erase <sector_number>"},
    {"flash_write", cmdFlashWrite, "Write data to a specific flash sector. Usage: flash_write <sector_number> <data>"},
    {"flash_get_info", cmdFlashGetInfo, "Get information about a specific flash sector. Usage: flash_get_info <sector_number>"},
    {"ota_send", cmdOtaSend, "Send firmware sector via OTA. Usage: ota_send <sector_5_to_7>"},
    {"app2_test", cmdApp2Test, "Verify APP2 Slot 2 & bridge calls"},
    {NULL, NULL, NULL} // Null-terminated list
};

sercli_Status cmdHelp(const uint8_t argc, const char * const argv[])
{
    printf("Available commands:\n");
    for (const sercli_CommandStruct *cmd = command_list; cmd->command != NULL; cmd++) {
        printf("  %s: %s\n", cmd->command, cmd->help);
    }
    return sercli_OK;
}

sercli_Status cmdTest(const uint8_t argc, const char * const argv[])
{
    if (drvuart_CheckHealth(&uartHandleDebug) == drvuart_OK) printf("OK   : Debug UART.\n");
    else printf("ERROR: Debug UART.\n");
    if (drvuart_CheckHealth(&uartHandleOTA) == drvuart_OK) printf("OK   : OTA UART.\n");
    else printf("ERROR: OTA UART.\n");
    if (serlog_CheckHealth() == serlog_OK) printf("OK   : Logging system.\n");
    else printf("ERROR: Logging system.\n");
    if (sercli_CheckHealth() == sercli_OK) printf("OK   : Command system.\n");
    else printf("ERROR: Command system.\n");
    if (drvflash_CheckHealth() == drvflash_OK) printf("OK   : Flash driver.\n");
    else printf("ERROR: Flash driver.\n");
    return sercli_OK;
}

sercli_Status cmdFlashErase(const uint8_t argc, const char * const argv[])
{
    if (argc != 2) {
        printf("Usage: flash_erase <sector_number>\n");
        return sercli_ERROR;
    }

    uint8_t sector = (uint8_t)atoi(argv[1]);
    drvflash_Status status = drvflash_Unlock(sector, osWaitForever);
    if (status != drvflash_OK) {
        printf("Failed to unlock sector %d. Error code: %d\n", sector, status);
        return sercli_ERROR;
    }
    status = drvflash_Erase(sector,osWaitForever);
    drvflash_Lock(sector); // Lock the sector if unlock failed

    if (status == drvflash_OK) {
        printf("Sector %d erased successfully.\n", sector);
        return sercli_OK;
    } else {
        printf("Failed to erase sector %d. Error code: %d\n", sector, status);
        return sercli_ERROR;
    }
}

sercli_Status cmdFlashWrite(const uint8_t argc, const char * const argv[])
{
    if (argc != 3) {
        printf("Usage: flash_write <sector_number> <data>\n");
        return sercli_ERROR;
    }

    uint8_t sector = (uint8_t)atoi(argv[1]);
    const char *data_str = argv[2];
    uint32_t data_length = strlen(data_str);

    drvflash_Status status = drvflash_Unlock(sector, osWaitForever);
    if (status != drvflash_OK) {
        printf("Failed to unlock sector %d. Error code: %d\n", sector, status);
        return sercli_ERROR;
    }
    
    status = drvflash_Write(sector, (uint8_t *)data_str, data_length, osWaitForever);
    drvflash_Lock(sector); 
    if (status == drvflash_OK) {
        printf("Data written to sector %d successfully.\n", sector);
        return sercli_OK;
    } else {
        printf("Failed to write data to sector %d. Error code: %d\n", sector, status);
        return sercli_ERROR;
    }
}

sercli_Status cmdFlashGetInfo(const uint8_t argc, const char * const argv[])
{
    if (argc != 2) {
        printf("Usage: flash_get_info <sector_number>\n");
        return sercli_ERROR;
    }

    uint8_t sector = (uint8_t)atoi(argv[1]);
    drvflash_SectorInfo info;
    drvflash_Status status = drvflash_GetSectorInfo(sector, &info);
    if (status == drvflash_OK) {
        printf("Sector %d Info:\n", sector);
        printf("  Address: 0x%08X\n", (unsigned int)info.address);
        printf("  Size: %lu bytes\n", (unsigned long)info.size);
        printf("  Current Data Address: 0x%08X\n", (unsigned int)info.write_ptr);
        return sercli_OK;
    } else {
        printf("Failed to get info for sector %d. Error code: %d\n", sector, status);
        return sercli_ERROR;
    }
}

sercli_Status cmdOtaSend(const uint8_t argc, const char * const argv[])
{
    if (argc != 2) {
        printf("Usage: ota_send <sector_5_to_7>\n");
        return sercli_ERROR;
    }

    uint8_t sector = (uint8_t)atoi(argv[1]);
    serota_Status status = serota_MasterUpdate(sector, 3000U);
    if (status == serota_OK) {
        printf("OTA send sector %d OK.\n", sector);
        return sercli_OK;
    } else {
        printf("OTA send sector %d ERROR.\n", sector);
        return sercli_ERROR;
    }
}

static uint32_t s_app2_cnt = 100U;
static uint16_t s_exti_pin = 0U;

void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
    s_exti_pin = GPIO_Pin;
}

sercli_Status cmdApp2Test(const uint8_t argc, const char * const argv[])
{
    (void)argc;
    (void)argv;

    s_app2_cnt++;
    HAL_GPIO_EXTI_Callback(0x1234U);

    char msg[16] = "----APP2_OK!";
    memmove(msg, msg + 4, 9U);

    printf("=== APP2 (Slot 2) ===\n");
    printf("  data/bss : cnt=%lu, exti=0x%04X\n", (unsigned long)s_app2_cnt, (unsigned int)s_exti_pin);
    printf("  HAL ver  : 0x%08lX\n", (unsigned long)HAL_GetHalVersion());
    printf("  RTOS tick: %lu\n", (unsigned long)osKernelGetTickCount());
    printf("  memmove  : %s\n", msg);
    return sercli_OK;
}