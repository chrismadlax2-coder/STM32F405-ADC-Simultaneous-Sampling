#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

#include "stm32f4xx_hal.h"

/* WeActStudio STM32F4 64Pin CoreBoard (STM32F405RGT6) Pin Definitions */
#define LED_GPIO_PORT           GPIOB
#define LED_PIN                 GPIO_PIN_2
#define LED_GPIO_CLK_ENABLE()   __HAL_RCC_GPIOB_CLK_ENABLE()

#define KEY_GPIO_PORT           GPIOC
#define KEY_PIN                 GPIO_PIN_13
#define KEY_GPIO_CLK_ENABLE()   __HAL_RCC_GPIOC_CLK_ENABLE()

#define SD_DETECT_GPIO_PORT     GPIOA
#define SD_DETECT_PIN           GPIO_PIN_8
#define SD_DETECT_CLK_ENABLE()  __HAL_RCC_GPIOA_CLK_ENABLE()

extern UART_HandleTypeDef huart1;

void Error_Handler(void);

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
