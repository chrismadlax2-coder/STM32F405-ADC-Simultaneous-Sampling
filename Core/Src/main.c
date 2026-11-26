#include "main.h"
#include "logger_sd.h"
#include <stdio.h>

UART_HandleTypeDef huart1;

/* Optional SWD test command registers for automated J-Link verification */
volatile uint32_t g_swd_button_cmd  __attribute__((used)) = 0U;
volatile uint32_t g_swd_set_rate_hz __attribute__((used)) = 0U;

static void SystemClock_Config(void);
static void GPIO_Init(void);
static void USART1_Init(void);
static uint8_t Poll_UserButton_Pressed(void);
static void Update_Status_LED(void);

int main(void)
{
    HAL_Init();
    SystemClock_Config();
    GPIO_Init();
    USART1_Init();

    printf("\r\n========================================================\r\n");
    printf("WeActStudio STM32F405RGT6 - 3-Ch Simultaneous ADC Logger\r\n");
    printf("Pins: CH1=PA0, CH2=PA1, CH3=PA2 | KEY=PC13 | LED=PB2\r\n");
    printf("LED Solid ON = Stopped | LED Slow Blink = Sampling\r\n");
    printf("========================================================\r\n");

    (void)Logger_InitOnBoot();
    Update_Status_LED();

    while (1)
    {
        /* 0. Optional SWD config update for automated rate testing */
        if (g_swd_set_rate_hz != 0U)
        {
            uint32_t target_rate = g_swd_set_rate_hz;
            g_swd_set_rate_hz = 0U;
            (void)Logger_SetConfigRate(target_rate);
        }

        /* 1. Process active sampling (DMA -> Float32 Volts -> SD card binary file) */
        Logger_ProcessSampling();

        /* 2. Check User Button (PC13) or SWD remote trigger */
        if (Poll_UserButton_Pressed())
        {
            if (g_logger_status.state == LOGGER_STATE_SAMPLING)
            {
                (void)Logger_StopSampling();
            }
            else
            {
                HAL_StatusTypeDef st = Logger_StartSampling();
                if (st == HAL_BUSY)
                {
                    /* Foolproof visual feedback: 2 quick LED off-blinks to signal USB-PC lock */
                    for (int i = 0; i < 2; i++)
                    {
                        HAL_GPIO_WritePin(LED_GPIO_PORT, LED_PIN, GPIO_PIN_RESET);
                        HAL_Delay(100);
                        HAL_GPIO_WritePin(LED_GPIO_PORT, LED_PIN, GPIO_PIN_SET);
                        HAL_Delay(100);
                    }
                }
            }
        }

        /* 3. Update LED indicator */
        Update_Status_LED();
    }
}

static uint8_t Poll_UserButton_Pressed(void)
{
    static uint8_t  prev_pressed   = 0U;
    static uint32_t last_change_ms = 0U;

    /* Allow SWD verification script to simulate a button click */
    if (g_swd_button_cmd == 1U)
    {
        g_swd_button_cmd = 0U;
        return 1U;
    }

    uint8_t cur_pressed = (HAL_GPIO_ReadPin(KEY_GPIO_PORT, KEY_PIN) == GPIO_PIN_SET) ? 1U : 0U;
    uint32_t now = HAL_GetTick();

    if (cur_pressed != prev_pressed && (now - last_change_ms) >= 50U)
    {
        prev_pressed   = cur_pressed;
        last_change_ms = now;
        if (cur_pressed == 1U)
        {
            return 1U; /* Rising edge: button pressed */
        }
    }

    return 0U;
}

static void Update_Status_LED(void)
{
    static uint32_t last_blink_ms = 0U;
    uint32_t now = HAL_GetTick();

    if (g_logger_status.state == LOGGER_STATE_SAMPLING)
    {
        /* Slow blink (600 ms ON / 600 ms OFF) while sampling */
        if ((now - last_blink_ms) >= 600U)
        {
            last_blink_ms = now;
            HAL_GPIO_TogglePin(LED_GPIO_PORT, LED_PIN);
        }
    }
    else if (g_logger_status.state == LOGGER_STATE_STOPPED)
    {
        /* Solid ON (長亮) when stopped / ready */
        HAL_GPIO_WritePin(LED_GPIO_PORT, LED_PIN, GPIO_PIN_SET);
    }
    else
    {
        /* Rapid blink (100 ms) on SD card / config error */
        if ((now - last_blink_ms) >= 100U)
        {
            last_blink_ms = now;
            HAL_GPIO_TogglePin(LED_GPIO_PORT, LED_PIN);
        }
    }
}

/**
 * @brief  Configure System Clock to 168 MHz using 8 MHz external HSE crystal
 *         AHB  = 168 MHz
 *         APB1 = 42 MHz (TIM2 timer clock = 84 MHz)
 *         APB2 = 84 MHz (ADC clock = 84 / 4 = 21 MHz)
 *         PLL48CLK = 48 MHz (SDIO clock = 48 / 2 = 24 MHz)
 */
static void SystemClock_Config(void)
{
    RCC_OscInitTypeDef RCC_OscInitStruct = {0};
    RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

    RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    RCC_OscInitStruct.HSEState       = RCC_HSE_ON;
    RCC_OscInitStruct.PLL.PLLState   = RCC_PLL_ON;
    RCC_OscInitStruct.PLL.PLLSource  = RCC_PLLSOURCE_HSE;
    RCC_OscInitStruct.PLL.PLLM       = 4;
    RCC_OscInitStruct.PLL.PLLN       = 168;
    RCC_OscInitStruct.PLL.PLLP       = RCC_PLLP_DIV2;
    RCC_OscInitStruct.PLL.PLLQ       = 7;

    if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
    {
        Error_Handler();
    }

    RCC_ClkInitStruct.ClockType      = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                                       RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    RCC_ClkInitStruct.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
    RCC_ClkInitStruct.AHBCLKDivider  = RCC_SYSCLK_DIV1;
    RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
    RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

    if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK)
    {
        Error_Handler();
    }
}

static void GPIO_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    LED_GPIO_CLK_ENABLE();
    KEY_GPIO_CLK_ENABLE();
    SD_DETECT_CLK_ENABLE();
    __HAL_RCC_GPIOH_CLK_ENABLE();

    /* PB2: User LED (Push-Pull Output, Active HIGH) */
    HAL_GPIO_WritePin(LED_GPIO_PORT, LED_PIN, GPIO_PIN_SET);
    GPIO_InitStruct.Pin   = LED_PIN;
    GPIO_InitStruct.Mode  = GPIO_MODE_OUTPUT_PP;
    GPIO_InitStruct.Pull  = GPIO_NOPULL;
    GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(LED_GPIO_PORT, &GPIO_InitStruct);

    /* PC13: User KEY button (Input with Pull-Down, Active HIGH) */
    GPIO_InitStruct.Pin  = KEY_PIN;
    GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
    GPIO_InitStruct.Pull = GPIO_PULLDOWN;
    HAL_GPIO_Init(KEY_GPIO_PORT, &GPIO_InitStruct);

    /* PA8: SD Card Detect (Input with Pull-Up) */
    GPIO_InitStruct.Pin  = SD_DETECT_PIN;
    GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
    GPIO_InitStruct.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(SD_DETECT_GPIO_PORT, &GPIO_InitStruct);
}

static void USART1_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    __HAL_RCC_USART1_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();

    /* PA9 -> USART1_TX, PA10 -> USART1_RX */
    GPIO_InitStruct.Pin       = GPIO_PIN_9 | GPIO_PIN_10;
    GPIO_InitStruct.Mode      = GPIO_MODE_AF_PP;
    GPIO_InitStruct.Pull      = GPIO_NOPULL;
    GPIO_InitStruct.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    GPIO_InitStruct.Alternate = GPIO_AF7_USART1;
    HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

    huart1.Instance          = USART1;
    huart1.Init.BaudRate     = 115200;
    huart1.Init.WordLength   = UART_WORDLENGTH_8B;
    huart1.Init.StopBits     = UART_STOPBITS_1;
    huart1.Init.Parity       = UART_PARITY_NONE;
    huart1.Init.Mode         = UART_MODE_TX_RX;
    huart1.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
    huart1.Init.OverSampling = UART_OVERSAMPLING_16;

    if (HAL_UART_Init(&huart1) != HAL_OK)
    {
        Error_Handler();
    }
}

void Error_Handler(void)
{
    __disable_irq();
    while (1)
    {
    }
}
