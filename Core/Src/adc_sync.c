#include "adc_sync.h"
#include <string.h>

ADC_HandleTypeDef hadc1;
ADC_HandleTypeDef hadc2;
ADC_HandleTypeDef hadc3;
DMA_HandleTypeDef hdma_adc1;
TIM_HandleTypeDef htim2;

/* 48 KB circular DMA buffer in main SRAM (accessible by DMA2) */
static uint16_t g_adc_raw_ring[ADC_RAW_RING_HALFWORDS] __attribute__((aligned(4)));

/* Ring buffer tracking in units of 3-channel frames (64-bit monotonic indices) */
static volatile uint32_t g_dma_tc_wraps = 0U;
static volatile uint32_t g_dma_ht_seen  = 0U;
static uint64_t g_consumed_frames       = 0ULL;
static uint64_t g_last_produced_frames  = 0ULL;
static uint8_t  g_running               = 0U;

static uint32_t select_sample_time(uint32_t sample_rate_hz)
{
    /* f_ADC = 21 MHz (APB2 84 MHz / 4), 12-bit = SMP + 12 cycles */
    if (sample_rate_hz >= 1000000U)
    {
        return ADC_SAMPLETIME_3CYCLES;   /* 15 cycles = 0.714 us (< 1.0 us) */
    }
    if (sample_rate_hz >= 500000U)
    {
        return ADC_SAMPLETIME_15CYCLES;  /* 27 cycles = 1.286 us (< 2.0 us) */
    }
    if (sample_rate_hz >= 100000U)
    {
        return ADC_SAMPLETIME_84CYCLES;  /* 96 cycles = 4.571 us (< 10 us) */
    }
    if (sample_rate_hz >= 50000U)
    {
        return ADC_SAMPLETIME_144CYCLES; /* 156 cycles = 7.429 us (< 20 us) */
    }
    return ADC_SAMPLETIME_480CYCLES;     /* 492 cycles = 23.43 us (ideal for <= 10 kHz) */
}

static uint64_t get_produced_frames_snapshot(void)
{
    if (!g_running)
    {
        return g_last_produced_frames;
    }

    uint32_t wraps1, wraps2, ndtr;
    do
    {
        wraps1 = g_dma_tc_wraps;
        ndtr   = __HAL_DMA_GET_COUNTER(&hdma_adc1);
        wraps2 = g_dma_tc_wraps;
    } while (wraps1 != wraps2);

    uint32_t hw_transferred = ADC_RAW_RING_HALFWORDS - ndtr;
    uint32_t frames_in_wrap = hw_transferred / ADC_SYNC_CHANNELS;
    uint64_t total = ((uint64_t)wraps1 * (uint64_t)ADC_RAW_RING_FRAMES) + (uint64_t)frames_in_wrap;

    /* Guard against momentary race right at wrap boundary */
    if (total < g_last_produced_frames)
    {
        total += ADC_RAW_RING_FRAMES;
    }
    g_last_produced_frames = total;
    return total;
}

void HAL_ADC_ConvHalfCpltCallback(ADC_HandleTypeDef *hadc)
{
    if (hadc->Instance == ADC1)
    {
        g_dma_ht_seen++;
    }
}

void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc)
{
    if (hadc->Instance == ADC1)
    {
        g_dma_tc_wraps++;
    }
}

static HAL_StatusTypeDef init_tim2(uint32_t sample_rate_hz)
{
    /* TIM2 on APB1: APB1 = 42 MHz, APB1 Timer Clock = 84 MHz (exact divider for all 7 rates) */
    const uint32_t tim2_clk_hz = 84000000U;
    uint32_t period_ticks = tim2_clk_hz / sample_rate_hz;
    if (period_ticks < 2U)
    {
        period_ticks = 2U;
    }

    __HAL_RCC_TIM2_CLK_ENABLE();
    HAL_TIM_Base_DeInit(&htim2);

    htim2.Instance               = TIM2;
    htim2.Init.Prescaler         = 0U;
    htim2.Init.CounterMode       = TIM_COUNTERMODE_UP;
    htim2.Init.Period            = period_ticks - 1U;
    htim2.Init.ClockDivision     = TIM_CLOCKDIVISION_DIV1;
    htim2.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;

    if (HAL_TIM_Base_Init(&htim2) != HAL_OK)
    {
        return HAL_ERROR;
    }

    TIM_MasterConfigTypeDef sMasterConfig = {0};
    sMasterConfig.MasterOutputTrigger = TIM_TRGO_UPDATE;
    sMasterConfig.MasterSlaveMode     = TIM_MASTERSLAVEMODE_DISABLE;
    if (HAL_TIMEx_MasterConfigSynchronization(&htim2, &sMasterConfig) != HAL_OK)
    {
        return HAL_ERROR;
    }

    return HAL_OK;
}

void HAL_ADC_MspInit(ADC_HandleTypeDef *adcHandle)
{
    GPIO_InitTypeDef GPIO_InitStruct = {0};

    __HAL_RCC_GPIOA_CLK_ENABLE();

    if (adcHandle->Instance == ADC1)
    {
        __HAL_RCC_ADC1_CLK_ENABLE();
        __HAL_RCC_DMA2_CLK_ENABLE();

        /* PA0 -> ADC1_IN0 */
        GPIO_InitStruct.Pin  = GPIO_PIN_0;
        GPIO_InitStruct.Mode = GPIO_MODE_ANALOG;
        GPIO_InitStruct.Pull = GPIO_NOPULL;
        HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

        /* DMA2 Stream 0 Channel 0 -> ADC1 (Multimode CDR) */
        hdma_adc1.Instance                 = DMA2_Stream0;
        hdma_adc1.Init.Channel             = DMA_CHANNEL_0;
        hdma_adc1.Init.Direction           = DMA_PERIPH_TO_MEMORY;
        hdma_adc1.Init.PeriphInc           = DMA_PINC_DISABLE;
        hdma_adc1.Init.MemInc              = DMA_MINC_ENABLE;
        hdma_adc1.Init.PeriphDataAlignment = DMA_PDATAALIGN_HALFWORD;
        hdma_adc1.Init.MemDataAlignment    = DMA_MDATAALIGN_HALFWORD;
        hdma_adc1.Init.Mode                = DMA_CIRCULAR;
        hdma_adc1.Init.Priority            = DMA_PRIORITY_VERY_HIGH;
        hdma_adc1.Init.FIFOMode            = DMA_FIFOMODE_DISABLE;
        HAL_DMA_Init(&hdma_adc1);
        __HAL_LINKDMA(adcHandle, DMA_Handle, hdma_adc1);

        HAL_NVIC_SetPriority(DMA2_Stream0_IRQn, 1, 0);
        HAL_NVIC_EnableIRQ(DMA2_Stream0_IRQn);
    }
    else if (adcHandle->Instance == ADC2)
    {
        __HAL_RCC_ADC2_CLK_ENABLE();

        /* PA1 -> ADC2_IN1 */
        GPIO_InitStruct.Pin  = GPIO_PIN_1;
        GPIO_InitStruct.Mode = GPIO_MODE_ANALOG;
        GPIO_InitStruct.Pull = GPIO_NOPULL;
        HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);
    }
    else if (adcHandle->Instance == ADC3)
    {
        __HAL_RCC_ADC3_CLK_ENABLE();

        /* PA2 -> ADC3_IN2 */
        GPIO_InitStruct.Pin  = GPIO_PIN_2;
        GPIO_InitStruct.Mode = GPIO_MODE_ANALOG;
        GPIO_InitStruct.Pull = GPIO_NOPULL;
        HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);
    }
}

void HAL_ADC_MspDeInit(ADC_HandleTypeDef *adcHandle)
{
    if (adcHandle->Instance == ADC1)
    {
        __HAL_RCC_ADC1_CLK_DISABLE();
        HAL_DMA_DeInit(adcHandle->DMA_Handle);
        HAL_NVIC_DisableIRQ(DMA2_Stream0_IRQn);
    }
    else if (adcHandle->Instance == ADC2)
    {
        __HAL_RCC_ADC2_CLK_DISABLE();
    }
    else if (adcHandle->Instance == ADC3)
    {
        __HAL_RCC_ADC3_CLK_DISABLE();
    }
}

HAL_StatusTypeDef ADC_Sync_Start(uint32_t sample_rate_hz)
{
    ADC_Sync_Stop();

    uint32_t smp = select_sample_time(sample_rate_hz);

    memset(g_adc_raw_ring, 0, sizeof(g_adc_raw_ring));
    g_dma_tc_wraps         = 0U;
    g_dma_ht_seen          = 0U;
    g_consumed_frames      = 0ULL;
    g_last_produced_frames = 0ULL;

    /* 1. Configure ADC1 (Master, TIM2 TRGO triggered, DMA continuous) */
    hadc1.Instance                   = ADC1;
    hadc1.Init.ClockPrescaler        = ADC_CLOCK_SYNC_PCLK_DIV4; /* 84 / 4 = 21 MHz */
    hadc1.Init.Resolution            = ADC_RESOLUTION_12B;
    hadc1.Init.ScanConvMode          = DISABLE;
    hadc1.Init.ContinuousConvMode    = DISABLE;
    hadc1.Init.DiscontinuousConvMode = DISABLE;
    hadc1.Init.ExternalTrigConvEdge  = ADC_EXTERNALTRIGCONVEDGE_RISING;
    hadc1.Init.ExternalTrigConv      = ADC_EXTERNALTRIGCONV_T2_TRGO;
    hadc1.Init.DataAlign             = ADC_DATAALIGN_RIGHT;
    hadc1.Init.NbrOfConversion       = 1U;
    hadc1.Init.DMAContinuousRequests = ENABLE;
    hadc1.Init.EOCSelection          = ADC_EOC_SINGLE_CONV;
    if (HAL_ADC_Init(&hadc1) != HAL_OK)
    {
        return HAL_ERROR;
    }

    /* 2. Configure ADC2 (Slave 1) */
    hadc2.Instance                   = ADC2;
    hadc2.Init.ClockPrescaler        = ADC_CLOCK_SYNC_PCLK_DIV4;
    hadc2.Init.Resolution            = ADC_RESOLUTION_12B;
    hadc2.Init.ScanConvMode          = DISABLE;
    hadc2.Init.ContinuousConvMode    = DISABLE;
    hadc2.Init.DiscontinuousConvMode = DISABLE;
    hadc2.Init.ExternalTrigConvEdge  = ADC_EXTERNALTRIGCONVEDGE_NONE;
    hadc2.Init.ExternalTrigConv      = ADC_SOFTWARE_START;
    hadc2.Init.DataAlign             = ADC_DATAALIGN_RIGHT;
    hadc2.Init.NbrOfConversion       = 1U;
    hadc2.Init.DMAContinuousRequests = DISABLE;
    hadc2.Init.EOCSelection          = ADC_EOC_SINGLE_CONV;
    if (HAL_ADC_Init(&hadc2) != HAL_OK)
    {
        return HAL_ERROR;
    }

    /* 3. Configure ADC3 (Slave 2) */
    hadc3.Instance                   = ADC3;
    hadc3.Init.ClockPrescaler        = ADC_CLOCK_SYNC_PCLK_DIV4;
    hadc3.Init.Resolution            = ADC_RESOLUTION_12B;
    hadc3.Init.ScanConvMode          = DISABLE;
    hadc3.Init.ContinuousConvMode    = DISABLE;
    hadc3.Init.DiscontinuousConvMode = DISABLE;
    hadc3.Init.ExternalTrigConvEdge  = ADC_EXTERNALTRIGCONVEDGE_NONE;
    hadc3.Init.ExternalTrigConv      = ADC_SOFTWARE_START;
    hadc3.Init.DataAlign             = ADC_DATAALIGN_RIGHT;
    hadc3.Init.NbrOfConversion       = 1U;
    hadc3.Init.DMAContinuousRequests = DISABLE;
    hadc3.Init.EOCSelection          = ADC_EOC_SINGLE_CONV;
    if (HAL_ADC_Init(&hadc3) != HAL_OK)
    {
        return HAL_ERROR;
    }

    /* 4. Configure Triple Regular Simultaneous Mode + DMA Mode 1 (ADC1, ADC2, ADC3 halfwords) */
    ADC_MultiModeTypeDef multimode = {0};
    multimode.Mode             = ADC_TRIPLEMODE_REGSIMULT;
    multimode.DMAAccessMode    = ADC_DMAACCESSMODE_1;
    multimode.TwoSamplingDelay = ADC_TWOSAMPLINGDELAY_5CYCLES;
    if (HAL_ADCEx_MultiModeConfigChannel(&hadc1, &multimode) != HAL_OK)
    {
        return HAL_ERROR;
    }

    /* 5. Configure Channels: PA0 (IN0), PA1 (IN1), PA2 (IN2) */
    ADC_ChannelConfTypeDef sConfig = {0};
    sConfig.Rank         = 1U;
    sConfig.SamplingTime = smp;

    sConfig.Channel = ADC_CHANNEL_0;
    if (HAL_ADC_ConfigChannel(&hadc1, &sConfig) != HAL_OK)
    {
        return HAL_ERROR;
    }

    sConfig.Channel = ADC_CHANNEL_1;
    if (HAL_ADC_ConfigChannel(&hadc2, &sConfig) != HAL_OK)
    {
        return HAL_ERROR;
    }

    sConfig.Channel = ADC_CHANNEL_2;
    if (HAL_ADC_ConfigChannel(&hadc3, &sConfig) != HAL_OK)
    {
        return HAL_ERROR;
    }

    /* 6. Configure TIM2 for exact sample rate */
    if (init_tim2(sample_rate_hz) != HAL_OK)
    {
        return HAL_ERROR;
    }

    /* 7. Start Slaves first, then Master Multimode DMA, then TIM2 trigger */
    if (HAL_ADC_Start(&hadc3) != HAL_OK)
    {
        return HAL_ERROR;
    }
    if (HAL_ADC_Start(&hadc2) != HAL_OK)
    {
        return HAL_ERROR;
    }
    if (HAL_ADCEx_MultiModeStart_DMA(&hadc1, (uint32_t *)g_adc_raw_ring, ADC_RAW_RING_HALFWORDS) != HAL_OK)
    {
        return HAL_ERROR;
    }

    g_running = 1U;
    if (HAL_TIM_Base_Start(&htim2) != HAL_OK)
    {
        ADC_Sync_Stop();
        return HAL_ERROR;
    }

    return HAL_OK;
}

void ADC_Sync_Stop(void)
{
    if (!g_running)
    {
        return;
    }

    /* Stop TIM2 first so no new triggers fire */
    HAL_TIM_Base_Stop(&htim2);

    /* Brief settle for in-flight conversion to finish DMA transfer */
    for (volatile uint32_t i = 0; i < 400U; i++)
    {
        __NOP();
    }

    /* Capture exact final produced frame count before aborting DMA */
    (void)get_produced_frames_snapshot();
    g_running = 0U;

    HAL_ADCEx_MultiModeStop_DMA(&hadc1);
    HAL_ADC_Stop(&hadc2);
    HAL_ADC_Stop(&hadc3);
}

uint32_t ADC_Sync_AvailableFrames(uint32_t *out_dropped_now, uint32_t *out_overflow_events)
{
    uint64_t produced = get_produced_frames_snapshot();
    if (produced <= g_consumed_frames)
    {
        return 0U;
    }

    uint64_t avail = produced - g_consumed_frames;
    /* Leave a small safety margin against active DMA write head */
    uint64_t max_safe = g_running ? (ADC_RAW_RING_FRAMES - 64U) : ADC_RAW_RING_FRAMES;

    if (avail > max_safe)
    {
        uint64_t drop = avail - (ADC_RAW_RING_FRAMES / 2U);
        g_consumed_frames += drop;
        if (out_dropped_now)
        {
            *out_dropped_now += (uint32_t)drop;
        }
        if (out_overflow_events)
        {
            *out_overflow_events += 1U;
        }
        avail = produced - g_consumed_frames;
    }

    return (uint32_t)avail;
}

uint32_t ADC_Sync_ReadVolts(float *dst_volts, uint32_t max_frames, float *last_frame_volts)
{
    uint32_t avail = ADC_Sync_AvailableFrames(NULL, NULL);
    uint32_t count = (avail < max_frames) ? avail : max_frames;

    const float scale = ADC_SYNC_LSB_V;
    uint32_t ring_idx = (uint32_t)(g_consumed_frames % ADC_RAW_RING_FRAMES);

    for (uint32_t i = 0; i < count; i++)
    {
        const uint16_t *src = &g_adc_raw_ring[ring_idx * ADC_SYNC_CHANNELS];
        float v0 = (float)(src[0] & 0x0FFFU) * scale;
        float v1 = (float)(src[1] & 0x0FFFU) * scale;
        float v2 = (float)(src[2] & 0x0FFFU) * scale;

        dst_volts[i * 3U + 0U] = v0;
        dst_volts[i * 3U + 1U] = v1;
        dst_volts[i * 3U + 2U] = v2;

        if (++ring_idx >= ADC_RAW_RING_FRAMES)
        {
            ring_idx = 0U;
        }
    }

    if (count > 0U && last_frame_volts != NULL)
    {
        uint32_t last = (count - 1U) * 3U;
        last_frame_volts[0] = dst_volts[last + 0U];
        last_frame_volts[1] = dst_volts[last + 1U];
        last_frame_volts[2] = dst_volts[last + 2U];
    }

    g_consumed_frames += count;
    return count;
}
