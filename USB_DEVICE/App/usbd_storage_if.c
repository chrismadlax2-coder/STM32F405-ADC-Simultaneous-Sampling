#include "usbd_storage_if.h"
#include "usb_device.h"
#include "sdio.h"
#include "diskio.h"

#define STORAGE_LUN_NBR 1

const int8_t STORAGE_Inquirydata_FS[] = {
    /* LUN 0 */
    0x00,
    0x80,
    0x02,
    0x02,
    (STANDARD_INQUIRY_DATA_LEN - 5),
    0x00,
    0x00,
    0x00,
    'W', 'e', 'A', 'c', 't', ' ', ' ', ' ', /* Manufacturer : 8 bytes */
    'F', '4', '0', '5', ' ', 'A', 'D', 'C', /* Product      : 16 bytes */
    ' ', 'S', 'D', ' ', 'D', 'i', 's', 'k',
    '1', '.', '0', '0'                      /* Version      : 4 bytes */
};

extern USBD_HandleTypeDef hUsbDeviceFS;

static int8_t STORAGE_Init_FS(uint8_t lun);
static int8_t STORAGE_GetCapacity_FS(uint8_t lun, uint32_t *block_num, uint16_t *block_size);
static int8_t STORAGE_IsReady_FS(uint8_t lun);
static int8_t STORAGE_IsWriteProtected_FS(uint8_t lun);
static int8_t STORAGE_Read_FS(uint8_t lun, uint8_t *buf, uint32_t blk_addr, uint16_t blk_len);
static int8_t STORAGE_Write_FS(uint8_t lun, uint8_t *buf, uint32_t blk_addr, uint16_t blk_len);
static int8_t STORAGE_GetMaxLun_FS(void);

USBD_StorageTypeDef USBD_Storage_Interface_fops_FS =
{
    STORAGE_Init_FS,
    STORAGE_GetCapacity_FS,
    STORAGE_IsReady_FS,
    STORAGE_IsWriteProtected_FS,
    STORAGE_Read_FS,
    STORAGE_Write_FS,
    STORAGE_GetMaxLun_FS,
    (int8_t *)STORAGE_Inquirydata_FS
};

static int8_t STORAGE_Init_FS(uint8_t lun)
{
    UNUSED(lun);
    if (!USB_MSC_IsAttached())
    {
        return USBD_FAIL;
    }
    return ((disk_status(0U) & STA_NOINIT) == 0U) ? USBD_OK : USBD_FAIL;
}

static int8_t STORAGE_GetCapacity_FS(uint8_t lun, uint32_t *block_num, uint16_t *block_size)
{
    UNUSED(lun);
    if (!USB_MSC_IsAttached() || (disk_status(0U) & STA_NOINIT) != 0U)
    {
        return USBD_FAIL;
    }
    HAL_SD_CardInfoTypeDef CardInfo = {0};
    HAL_SD_GetCardInfo(&hsd, &CardInfo);
    if (CardInfo.LogBlockNbr == 0U || CardInfo.LogBlockSize == 0U)
    {
        return USBD_FAIL;
    }
    *block_num  = CardInfo.LogBlockNbr;
    *block_size = (uint16_t)CardInfo.LogBlockSize;
    return USBD_OK;
}

static int8_t STORAGE_IsReady_FS(uint8_t lun)
{
    UNUSED(lun);
    if (!USB_MSC_IsAttached())
    {
        return USBD_FAIL;
    }
    if ((disk_status(0U) & STA_NOINIT) != 0U)
    {
        return USBD_FAIL;
    }
    return USBD_OK;
}

static int8_t STORAGE_IsWriteProtected_FS(uint8_t lun)
{
    UNUSED(lun);
    return USBD_OK;
}

static int8_t STORAGE_Read_FS(uint8_t lun, uint8_t *buf, uint32_t blk_addr, uint16_t blk_len)
{
    UNUSED(lun);
    if (!USB_MSC_IsAttached())
    {
        return USBD_FAIL;
    }
    return (disk_read(0U, buf, (LBA_t)blk_addr, (UINT)blk_len) == RES_OK) ? USBD_OK : USBD_FAIL;
}

static int8_t STORAGE_Write_FS(uint8_t lun, uint8_t *buf, uint32_t blk_addr, uint16_t blk_len)
{
    UNUSED(lun);
    if (!USB_MSC_IsAttached())
    {
        return USBD_FAIL;
    }
    return (disk_write(0U, buf, (LBA_t)blk_addr, (UINT)blk_len) == RES_OK) ? USBD_OK : USBD_FAIL;
}

static int8_t STORAGE_GetMaxLun_FS(void)
{
    return (STORAGE_LUN_NBR - 1);
}
