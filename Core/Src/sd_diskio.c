#include "diskio.h"
#include "sdio.h"
#include <string.h>

#define SD_BLOCK_SIZE      512U
#define SD_IO_TIMEOUT_MS   5000U

static volatile DSTATUS g_sd_stat = STA_NOINIT;
static volatile uint8_t g_sd_rx_done = 0U;
static volatile uint8_t g_sd_tx_done = 0U;
static volatile uint8_t g_sd_dma_err = 0U;

static uint32_t g_aligned_sector[SD_BLOCK_SIZE / 4U] __attribute__((aligned(4)));

void HAL_SD_RxCpltCallback(SD_HandleTypeDef *hsd_ptr)
{
    (void)hsd_ptr;
    g_sd_rx_done = 1U;
}

void HAL_SD_TxCpltCallback(SD_HandleTypeDef *hsd_ptr)
{
    (void)hsd_ptr;
    g_sd_tx_done = 1U;
}

void HAL_SD_ErrorCallback(SD_HandleTypeDef *hsd_ptr)
{
    (void)hsd_ptr;
    g_sd_dma_err = 1U;
}

static DRESULT wait_dma_flag(volatile uint8_t *flag, uint32_t timeout_ms)
{
    uint32_t start = HAL_GetTick();
    while (!(*flag) && !g_sd_dma_err)
    {
        SDIO_WaitIdleHook();
        if ((HAL_GetTick() - start) >= timeout_ms)
        {
            return RES_ERROR;
        }
    }
    if (g_sd_dma_err)
    {
        return RES_ERROR;
    }
    return (SDIO_SD_WaitCardReady(timeout_ms) == HAL_OK) ? RES_OK : RES_ERROR;
}

DSTATUS disk_status(BYTE pdrv)
{
    if (pdrv != 0U)
    {
        return STA_NOINIT;
    }
    return g_sd_stat;
}

DSTATUS disk_initialize(BYTE pdrv)
{
    if (pdrv != 0U)
    {
        return STA_NOINIT;
    }

    if (SDIO_SD_Init() == HAL_OK)
    {
        g_sd_stat &= (DSTATUS)(~STA_NOINIT);
    }
    else
    {
        g_sd_stat = STA_NOINIT;
    }

    return g_sd_stat;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv != 0U || count == 0U)
    {
        return RES_PARERR;
    }
    if (g_sd_stat & STA_NOINIT)
    {
        return RES_NOTRDY;
    }

    if (SDIO_SD_WaitCardReady(SD_IO_TIMEOUT_MS) != HAL_OK)
    {
        return RES_ERROR;
    }

    if ((((uintptr_t)buff) & 3U) == 0U)
    {
        g_sd_rx_done = 0U;
        g_sd_dma_err = 0U;
        if (HAL_SD_ReadBlocks_DMA(&hsd, buff, (uint32_t)sector, (uint32_t)count) != HAL_OK)
        {
            return RES_ERROR;
        }
        return wait_dma_flag(&g_sd_rx_done, SD_IO_TIMEOUT_MS);
    }
    else
    {
        for (UINT i = 0; i < count; i++)
        {
            g_sd_rx_done = 0U;
            g_sd_dma_err = 0U;
            if (HAL_SD_ReadBlocks_DMA(&hsd, (uint8_t *)g_aligned_sector, (uint32_t)(sector + i), 1U) != HAL_OK)
            {
                return RES_ERROR;
            }
            if (wait_dma_flag(&g_sd_rx_done, SD_IO_TIMEOUT_MS) != RES_OK)
            {
                return RES_ERROR;
            }
            memcpy(buff + (i * SD_BLOCK_SIZE), g_aligned_sector, SD_BLOCK_SIZE);
        }
        return RES_OK;
    }
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv != 0U || count == 0U)
    {
        return RES_PARERR;
    }
    if (g_sd_stat & STA_NOINIT)
    {
        return RES_NOTRDY;
    }

    if (SDIO_SD_WaitCardReady(SD_IO_TIMEOUT_MS) != HAL_OK)
    {
        return RES_ERROR;
    }

    if ((((uintptr_t)buff) & 3U) == 0U)
    {
        g_sd_tx_done = 0U;
        g_sd_dma_err = 0U;
        if (HAL_SD_WriteBlocks_DMA(&hsd, (uint8_t *)buff, (uint32_t)sector, (uint32_t)count) != HAL_OK)
        {
            return RES_ERROR;
        }
        return wait_dma_flag(&g_sd_tx_done, SD_IO_TIMEOUT_MS);
    }
    else
    {
        for (UINT i = 0; i < count; i++)
        {
            memcpy(g_aligned_sector, buff + (i * SD_BLOCK_SIZE), SD_BLOCK_SIZE);
            g_sd_tx_done = 0U;
            g_sd_dma_err = 0U;
            if (HAL_SD_WriteBlocks_DMA(&hsd, (uint8_t *)g_aligned_sector, (uint32_t)(sector + i), 1U) != HAL_OK)
            {
                return RES_ERROR;
            }
            if (wait_dma_flag(&g_sd_tx_done, SD_IO_TIMEOUT_MS) != RES_OK)
            {
                return RES_ERROR;
            }
        }
        return RES_OK;
    }
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    if (pdrv != 0U)
    {
        return RES_PARERR;
    }
    if (g_sd_stat & STA_NOINIT)
    {
        return RES_NOTRDY;
    }

    HAL_SD_CardInfoTypeDef card_info;

    switch (cmd)
    {
        case CTRL_SYNC:
            return (SDIO_SD_WaitCardReady(SD_IO_TIMEOUT_MS) == HAL_OK) ? RES_OK : RES_ERROR;

        case GET_SECTOR_COUNT:
            HAL_SD_GetCardInfo(&hsd, &card_info);
            *(LBA_t *)buff = (LBA_t)card_info.LogBlockNbr;
            return RES_OK;

        case GET_SECTOR_SIZE:
            HAL_SD_GetCardInfo(&hsd, &card_info);
            *(WORD *)buff = (WORD)card_info.LogBlockSize;
            return RES_OK;

        case GET_BLOCK_SIZE:
            HAL_SD_GetCardInfo(&hsd, &card_info);
            *(DWORD *)buff = (DWORD)(card_info.LogBlockSize / SD_BLOCK_SIZE);
            return RES_OK;

        default:
            return RES_PARERR;
    }
}
