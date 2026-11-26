#ifndef __SDIO_H__
#define __SDIO_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

extern SD_HandleTypeDef hsd;
extern DMA_HandleTypeDef hdma_sdio_rx;
extern DMA_HandleTypeDef hdma_sdio_tx;

HAL_StatusTypeDef SDIO_SD_Init(void);
HAL_StatusTypeDef SDIO_SD_WaitCardReady(uint32_t timeout_ms);
uint8_t SDIO_SD_DetectState(void);
void SDIO_WaitIdleHook(void);

#ifdef __cplusplus
}
#endif

#endif /* __SDIO_H__ */
