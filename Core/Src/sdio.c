#include "sdio.h"

SD_HandleTypeDef hsd;
DMA_HandleTypeDef hdma_sdio_rx;
DMA_HandleTypeDef hdma_sdio_tx;

uint8_t SDIO_SD_DetectState(void)
{
    return (HAL_GPIO_ReadPin(SD_DETECT_GPIO_PORT, SD_DETECT_PIN) == GPIO_PIN_SET) ? 1U : 0U;
}

HAL_StatusTypeDef SDIO_SD_Init(void)
{
    HAL_SD_DeInit(&hsd);
    HAL_Delay(20);

    hsd.Instance                 = SDIO;
    hsd.Init.ClockEdge           = SDIO_CLOCK_EDGE_RISING;
    hsd.Init.ClockBypass         = SDIO_CLOCK_BYPASS_DISABLE;
    hsd.Init.ClockPowerSave      = SDIO_CLOCK_POWER_SAVE_DISABLE;
    hsd.Init.BusWide             = SDIO_BUS_WIDE_1B;
    /* Hardware flow control disabled per STM32F4 ES0182 errata when using SDIO DMA */
    hsd.Init.HardwareFlowControl = SDIO_HARDWARE_FLOW_CONTROL_DISABLE;
    /* 48 MHz / (0 + 2) = 24 MHz SDIO 4-bit clock (up to 12 MB/s bus bandwidth) */
    hsd.Init.ClockDiv            = 0;

    HAL_StatusTypeDef st = HAL_SD_Init(&hsd);
    if (st != HAL_OK)
    {
        /* Fallback to conservative 12 MHz clock if card rejects 24 MHz */
        hsd.Init.ClockDiv = 2;
        st = HAL_SD_Init(&hsd);
        if (st != HAL_OK)
        {
            return st;
        }
    }

    if (HAL_SD_ConfigWideBusOperation(&hsd, SDIO_BUS_WIDE_4B) != HAL_OK)
    {
        HAL_SD_ConfigWideBusOperation(&hsd, SDIO_BUS_WIDE_1B);
    }

    return SDIO_SD_WaitCardReady(1000U);
}

__attribute__((weak)) void SDIO_WaitIdleHook(void)
{
}

HAL_StatusTypeDef SDIO_SD_WaitCardReady(uint32_t timeout_ms)
{
    uint32_t start = HAL_GetTick();
    while ((HAL_GetTick() - start) < timeout_ms)
    {
        SDIO_WaitIdleHook();
        if (HAL_SD_GetCardState(&hsd) == HAL_SD_CARD_TRANSFER)
        {
            return HAL_OK;
        }
    }
    return HAL_TIMEOUT;
}

void HAL_SD_MspInit(SD_HandleTypeDef *sdHandle)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};
    if (sdHandle->Instance == SDIO)
    {
        __HAL_RCC_SDIO_CLK_ENABLE();
        __HAL_RCC_GPIOC_CLK_ENABLE();
        __HAL_RCC_GPIOD_CLK_ENABLE();
        __HAL_RCC_DMA2_CLK_ENABLE();

        /**
         * WeActStudio STM32F4 64Pin CoreBoard SDIO Pinout:
         *   PC8  -> SDIO_D0
         *   PC9  -> SDIO_D1
         *   PC10 -> SDIO_D2
         *   PC11 -> SDIO_D3
         *   PC12 -> SDIO_CK
         *   PD2  -> SDIO_CMD
         */
        GPIO_InitStruct.Pin       = GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11;
        GPIO_InitStruct.Mode      = GPIO_MODE_AF_PP;
        GPIO_InitStruct.Pull      = GPIO_PULLUP;
        GPIO_InitStruct.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
        GPIO_InitStruct.Alternate = GPIO_AF12_SDIO;
        HAL_GPIO_Init(GPIOC, &GPIO_InitStruct);

        GPIO_InitStruct.Pin       = GPIO_PIN_12;
        GPIO_InitStruct.Mode      = GPIO_MODE_AF_PP;
        GPIO_InitStruct.Pull      = GPIO_NOPULL;
        GPIO_InitStruct.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
        GPIO_InitStruct.Alternate = GPIO_AF12_SDIO;
        HAL_GPIO_Init(GPIOC, &GPIO_InitStruct);

        GPIO_InitStruct.Pin       = GPIO_PIN_2;
        GPIO_InitStruct.Mode      = GPIO_MODE_AF_PP;
        GPIO_InitStruct.Pull      = GPIO_PULLUP;
        GPIO_InitStruct.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
        GPIO_InitStruct.Alternate = GPIO_AF12_SDIO;
        HAL_GPIO_Init(GPIOD, &GPIO_InitStruct);

        /* SDIO RX DMA: DMA2 Stream 3 Channel 4 */
        hdma_sdio_rx.Instance                 = DMA2_Stream3;
        hdma_sdio_rx.Init.Channel             = DMA_CHANNEL_4;
        hdma_sdio_rx.Init.Direction           = DMA_PERIPH_TO_MEMORY;
        hdma_sdio_rx.Init.PeriphInc           = DMA_PINC_DISABLE;
        hdma_sdio_rx.Init.MemInc              = DMA_MINC_ENABLE;
        hdma_sdio_rx.Init.PeriphDataAlignment = DMA_PDATAALIGN_WORD;
        hdma_sdio_rx.Init.MemDataAlignment    = DMA_MDATAALIGN_WORD;
        hdma_sdio_rx.Init.Mode                = DMA_PFCTRL;
        hdma_sdio_rx.Init.Priority            = DMA_PRIORITY_HIGH;
        hdma_sdio_rx.Init.FIFOMode            = DMA_FIFOMODE_ENABLE;
        hdma_sdio_rx.Init.FIFOThreshold       = DMA_FIFO_THRESHOLD_FULL;
        hdma_sdio_rx.Init.MemBurst            = DMA_MBURST_INC4;
        hdma_sdio_rx.Init.PeriphBurst         = DMA_PBURST_INC4;
        HAL_DMA_Init(&hdma_sdio_rx);
        __HAL_LINKDMA(sdHandle, hdmarx, hdma_sdio_rx);

        /* SDIO TX DMA: DMA2 Stream 6 Channel 4 */
        hdma_sdio_tx.Instance                 = DMA2_Stream6;
        hdma_sdio_tx.Init.Channel             = DMA_CHANNEL_4;
        hdma_sdio_tx.Init.Direction           = DMA_MEMORY_TO_PERIPH;
        hdma_sdio_tx.Init.PeriphInc           = DMA_PINC_DISABLE;
        hdma_sdio_tx.Init.MemInc              = DMA_MINC_ENABLE;
        hdma_sdio_tx.Init.PeriphDataAlignment = DMA_PDATAALIGN_WORD;
        hdma_sdio_tx.Init.MemDataAlignment    = DMA_MDATAALIGN_WORD;
        hdma_sdio_tx.Init.Mode                = DMA_PFCTRL;
        hdma_sdio_tx.Init.Priority            = DMA_PRIORITY_HIGH;
        hdma_sdio_tx.Init.FIFOMode            = DMA_FIFOMODE_ENABLE;
        hdma_sdio_tx.Init.FIFOThreshold       = DMA_FIFO_THRESHOLD_FULL;
        hdma_sdio_tx.Init.MemBurst            = DMA_MBURST_INC4;
        hdma_sdio_tx.Init.PeriphBurst         = DMA_PBURST_INC4;
        HAL_DMA_Init(&hdma_sdio_tx);
        __HAL_LINKDMA(sdHandle, hdmatx, hdma_sdio_tx);

        /* SDIO IRQ priority MUST be higher (lower number) than DMA IRQs for STM32F4 HAL */
        HAL_NVIC_SetPriority(SDIO_IRQn, 2, 0);
        HAL_NVIC_EnableIRQ(SDIO_IRQn);

        HAL_NVIC_SetPriority(DMA2_Stream3_IRQn, 3, 0);
        HAL_NVIC_EnableIRQ(DMA2_Stream3_IRQn);

        HAL_NVIC_SetPriority(DMA2_Stream6_IRQn, 3, 0);
        HAL_NVIC_EnableIRQ(DMA2_Stream6_IRQn);
    }
}

void HAL_SD_MspDeInit(SD_HandleTypeDef *sdHandle)
{
    if (sdHandle->Instance == SDIO)
    {
        __HAL_RCC_SDIO_CLK_DISABLE();
        HAL_GPIO_DeInit(GPIOC, GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12);
        HAL_GPIO_DeInit(GPIOD, GPIO_PIN_2);
        HAL_DMA_DeInit(sdHandle->hdmarx);
        HAL_DMA_DeInit(sdHandle->hdmatx);
        HAL_NVIC_DisableIRQ(SDIO_IRQn);
        HAL_NVIC_DisableIRQ(DMA2_Stream3_IRQn);
        HAL_NVIC_DisableIRQ(DMA2_Stream6_IRQn);
    }
}
