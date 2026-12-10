#ifndef BRIDGE_SER_H
#define BRIDGE_SER_H

#include <stdint.h>
#include "system_stm32f4xx.h"
#include "FreeRTOSConfig.h"

/* ========================================================================== */
/* 1. BIẾN TOÀN CỤC EXTERN (Service truy cập biến nằm trên RAM App)           */
/* ========================================================================== */
extern const uintptr_t *const g_appTablePtr;

#define AHBPrescTable   ((const uint8_t *)(g_appTablePtr[127U]))
#define APBPrescTable   ((const uint8_t *)(g_appTablePtr[128U]))
#define SystemCoreClock (*((uint32_t *)(g_appTablePtr[129U])))

#endif /* BRIDGE_SER_H */
