#include "usb_device.h"
#include "usbd_core.h"
#include "usbd_desc.h"
#include "usbd_msc.h"
#include "usbd_storage_if.h"
#include "diskio.h"

USBD_HandleTypeDef hUsbDeviceFS;

static uint8_t g_usb_initialized = 0U;
static volatile uint8_t  g_usb_attached  = 0U;
static volatile uint8_t  g_usb_sof_seen  = 0U;
static volatile uint32_t g_last_usb_sof_ms = 0U;

void MX_USB_DEVICE_Init(void)
{
    if (g_usb_initialized)
    {
        return;
    }

    if (USBD_Init(&hUsbDeviceFS, &FS_Desc, DEVICE_FS) != USBD_OK)
    {
        Error_Handler();
    }
    if (USBD_RegisterClass(&hUsbDeviceFS, &USBD_MSC) != USBD_OK)
    {
        Error_Handler();
    }
    if (USBD_MSC_RegisterStorage(&hUsbDeviceFS, &USBD_Storage_Interface_fops_FS) != USBD_OK)
    {
        Error_Handler();
    }

    g_usb_initialized = 1U;
}

void USB_MSC_NotifySOF(void)
{
    g_last_usb_sof_ms = HAL_GetTick();
    g_usb_sof_seen    = 1U;
}

void USB_MSC_Attach(void)
{
    if (!g_usb_initialized)
    {
        MX_USB_DEVICE_Init();
    }

    if (g_usb_attached)
    {
        return;
    }

    if (disk_initialize(0U) != 0U)
    {
        return;
    }

    g_usb_sof_seen = 0U;
    g_usb_attached = 1U;
    (void)USBD_Start(&hUsbDeviceFS);
}

void USB_MSC_Detach(void)
{
    if (!g_usb_initialized || !g_usb_attached)
    {
        return;
    }

    g_usb_attached = 0U;
    g_usb_sof_seen = 0U;
    (void)USBD_Stop(&hUsbDeviceFS);
    HAL_Delay(150);
}

uint8_t USB_MSC_IsAttached(void)
{
    return g_usb_attached;
}

uint8_t USB_MSC_IsHostConnected(void)
{
    if (!g_usb_attached)
    {
        return 0U;
    }
    if (hUsbDeviceFS.dev_state == USBD_STATE_CONFIGURED)
    {
        return 1U;
    }
    if (g_usb_sof_seen && ((HAL_GetTick() - g_last_usb_sof_ms) < 50U))
    {
        return 1U;
    }
    return 0U;
}
