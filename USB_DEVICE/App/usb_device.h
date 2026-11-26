#ifndef __USB_DEVICE__H__
#define __USB_DEVICE__H__

#ifdef __cplusplus
extern "C" {
#endif

#include "stm32f4xx.h"
#include "stm32f4xx_hal.h"
#include "usbd_def.h"

extern USBD_HandleTypeDef hUsbDeviceFS;

void MX_USB_DEVICE_Init(void);
void USB_MSC_Attach(void);
void USB_MSC_Detach(void);
uint8_t USB_MSC_IsAttached(void);
uint8_t USB_MSC_IsHostConnected(void);
void USB_MSC_NotifySOF(void);

#ifdef __cplusplus
}
#endif

#endif /* __USB_DEVICE__H__ */
