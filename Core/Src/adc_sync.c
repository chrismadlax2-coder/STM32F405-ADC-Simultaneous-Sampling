#include "adc_sync.h"
#include "sdio.h"
#include <string.h>

ADC_HandleTypeDef hadc1;
ADC_HandleTypeDef hadc2;
ADC_HandleTypeDef hadc3;
DMA_HandleTypeDef hdma_adc1;
TIM_HandleTypeDef htim2;

/* Stage 1: 72 KB circular DMA ring buffer in main SRAM (DMA2 accessible) */
static uint16_t g_dma_ring[ADC_DMA_RING_HALFWORDS] __attribute__((aligned(4)));

/* Stage 2: 63 KB overflow FIFO in zero-wait-state CCMRAM (NOLOAD -> 0 Flash bytes) */
static uint16_t g_ccm_fifo[ADC_CCM_FIFO_HALFWORDS] __attribute__((section(".ccmbss"), aligned(4)));

/* Stage 1 DMA tracking (monotonic 64-bit frame counters) */
static volatile uint32_t g_dma_tc_wraps    = 0U;
static volatile uint32_t g_dma_ht_seen     = 0U;
static uint64_t g_dma_drained_frames       = 0ULL;
static uint64_t g_last_produced_frames     = 0ULL;

/* Stage 2 CCMRAM FIFO indices (single-threaded main/pump context) */
static uint32_t g_ccm_head                 = 0U; /* write index in frames [0..ADC_CCM_FIFO_FRAMES-1] */
static uint32_t g_ccm_tail                 = 0U; /* read  index in frames [0..ADC_CCM_FIFO_FRAMES-1] */
static uint32_t g_ccm_count                = 0U; /* current frames stored in CCMRAM FIFO */

/* Overflow statistics accumulated by ADC_Sync_Pump() */
static uint32_t g_dropped_accum            = 0U;
static uint32_t g_overflow_accum           = 0U;
static uint8_t  g_running                  = 0U;

static uint32_t select_sample_time(uint32_t sample_rate_hz)
{
    /* f_ADC = 21 MHz (APB2 84 MHz / 4), 12-bit = SMP + 12 cycles */
    if (sample_rate_hz >= 100000U)
    {
        return ADC_SAMPLETIME_84CYCLES;  /* 96 cycles = 4.57 us (< 10 us) */
    }
    if (sample_rate_hz >= 50000U)
    {
        return ADC_SAMPLETIME_144CYCLES; /* 156 cycles = 7.43 us (< 20 us) */
    }
    return ADC_SAMPLETIME_480CYCLES;     /* 492 cycles = 23.43 us (max accuracy for <= 10 kHz) */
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

    uint32_t hw_transferred = ADC_DMA_RING_HALFWORDS - ndtr;
    uint32_t frames_in_wrap = hw_transferred / ADC_SYNC_CHANNELS;
    uint64_t total = ((uint64_t)wraps1 * (uint64_t)ADC_DMA_RING_FRAMES) + (uint64_t)frames_in_wrap;

    if (total < g_last_produced_frames)
    {
        total += ADC_DMA_RING_FRAMES;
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

/* Override weak SDIO wait hook: actively drain SRAM DMA ring into 63 KB CCMRAM while SD card is busy */
void SDIO_WaitIdleHook(void)
{
    if (g_running)
    {
        ADC_Sync_Pump();
    }
}

void ADC_Sync_Pump(void)
{
    uint64_t produced = get_produced_frames_snapshot();
    if (produced <= g_dma_drained_frames)
    {
        return;
    }

    uint64_t dma_avail = produced - g_dma_drained_frames;
    uint64_t max_safe  = g_running ? (ADC_DMA_RING_FRAMES - 128U) : ADC_DMA_RING_FRAMES;

    /* Overflow ONLY happens if BOTH CCMRAM FIFO (63KB) AND SRAM DMA ring (72KB) are completely full */
    if (dma_avail > max_safe)
    {
        uint64_t drop = dma_avail - (ADC_DMA_RING_FRAMES / 2U);
        g_dma_drained_frames += drop;
        g_dropped_accum      += (uint32_t)drop;
        g_overflow_accum     += 1U;
        dma_avail             = produced - g_dma_drained_frames;
    }

    uint32_t ccm_free = ADC_CCM_FIFO_FRAMES - g_ccm_count;
    uint32_t to_copy  = (dma_avail < (uint64_t)ccm_free) ? (uint32_t)dma_avail : ccm_free;

    while (to_copy > 0U)
    {
        uint32_t src_idx = (uint32_t)(g_dma_drained_frames % ADC_DMA_RING_FRAMES);
        uint32_t src_lim = ADC_DMA_RING_FRAMES - src_idx;
        uint32_t dst_lim = ADC_CCM_FIFO_FRAMES - g_ccm_head;

        uint32_t chunk = to_copy;
        if (chunk > src_lim)
        {
            chunk = src_lim;
        }
        if (chunk > dst_lim)
        {
            chunk = dst_lim;
        }

        memcpy(&g_ccm_fifo[g_ccm_head * ADC_SYNC_CHANNELS],
               &g_dma_ring[src_idx * ADC_SYNC_CHANNELS],
               chunk * ADC_SYNC_BYTES_PER_FRAME);

        g_dma_drained_frames += chunk;
        g_ccm_head           += chunk;
        if (g_ccm_head >= ADC_CCM_FIFO_FRAMES)
        {
            g_ccm_head = 0U;
        }
        g_ccm_count += chunk;
        to_copy     -= chunk;
    }
}

uint32_t ADC_Sync_BufferedFrames(uint32_t *out_dropped_delta, uint32_t *out_overflow_delta)
{
    ADC_Sync_Pump();

    if (out_dropped_delta != NULL)
    {
        *out_dropped_delta = g_dropped_accum;
        g_dropped_accum    = 0U;
    }
    if (out_overflow_delta != NULL)
    {
        *out_overflow_delta = g_overflow_accum;
        g_overflow_accum    = 0U;
    }

    uint64_t produced  = get_produced_frames_snapshot();
    uint64_t dma_rem   = (produced > g_dma_drained_frames) ? (produced - g_dma_drained_frames) : 0ULL;
    return g_ccm_count + (uint32_t)dma_rem;
}

uint32_t ADC_Sync_ReadRawToBuffer(uint16_t *dst_raw, uint32_t max_frames, float *last_frame_volts)
{
    uint32_t copied = 0U;

    while (copied < max_frames)
    {
        if (g_ccm_count == 0U)
        {
            ADC_Sync_Pump();
            if (g_ccm_count == 0U)
            {
                break;
            }
        }

        uint32_t rem     = max_frames - copied;
        uint32_t src_lim = ADC_CCM_FIFO_FRAMES - g_ccm_tail;
        uint32_t chunk   = (g_ccm_count < rem) ? g_ccm_count : rem;
        if (chunk > src_lim)
        {
            chunk = src_lim;
        }

        memcpy(&dst_raw[copied * ADC_SYNC_CHANNELS],
               &g_ccm_fifo[g_ccm_tail * ADC_SYNC_CHANNELS],
               chunk * ADC_SYNC_BYTES_PER_FRAME);

        g_ccm_tail += chunk;
        if (g_ccm_tail >= ADC_CCM_FIFO_FRAMES)
        {
            g_ccm_tail = 0U;
        }
        g_ccm_count -= chunk;
        copied      += chunk;
    }

    if (copied > 0U && last_frame_volts != NULL)
    {
        const uint16_t *last = &dst_raw[(copied - 1U) * ADC_SYNC_CHANNELS];
        last_frame_volts[0] = (float)(last[0] & 0x0FFFU) * ADC_SYNC_LSB_V;
        last_frame_volts[1] = (float)(last[1] & 0x0FFFU) * ADC_SYNC_LSB_V;
        last_frame_volts[2] = (float)(last[2] & 0x0FFFU) * ADC_SYNC_LSB_V;
    }

    /* Immediately top up CCMRAM from SRAM DMA ring while we have CPU */
    ADC_Sync_Pump();
    return copied;
}

static HAL_StatusTypeDef init_tim2(uint32_t sample_rate_hz)
{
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

        GPIO_InitStruct.Pin  = GPIO_PIN_0;
        GPIO_InitStruct.Mode = GPIO_MODE_ANALOG;
        GPIO_InitStruct.Pull = GPIO_NOPULL;
        HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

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

        GPIO_InitStruct.Pin  = GPIO_PIN_1;
        GPIO_InitStruct.Mode = GPIO_MODE_ANALOG;
        GPIO_InitStruct.Pull = GPIO_NOPULL;
        HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);
    }
    else if (adcHandle->Instance == ADC3)
    {
        __HAL_RCC_ADC3_CLK_ENABLE();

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

    g_dma_tc_wraps         = 0U;
    g_dma_ht_seen          = 0U;
    g_dma_drained_frames   = 0ULL;
    g_last_produced_frames = 0ULL;
    g_ccm_head             = 0U;
    g_ccm_tail             = 0U;
    g_ccm_count            = 0U;
    g_dropped_accum        = 0U;
    g_overflow_accum       = 0U;

    hadc1.Instance                   = ADC1;
    hadc1.Init.ClockPrescaler        = ADC_CLOCK_SYNC_PCLK_DIV4;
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

    ADC_MultiModeTypeDef multimode = {0};
    multimode.Mode             = ADC_TRIPLEMODE_REGSIMULT;
    multimode.DMAAccessMode    = ADC_DMAACCESSMODE_1;
    multimode.TwoSamplingDelay = ADC_TWOSAMPLINGDELAY_5CYCLES;
    if (HAL_ADCEx_MultiModeConfigChannel(&hadc1, &multimode) != HAL_OK)
    {
        return HAL_ERROR;
    }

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

    if (init_tim2(sample_rate_hz) != HAL_OK)
    {
        return HAL_ERROR;
    }

    if (HAL_ADC_Start(&hadc3) != HAL_OK)
    {
        return HAL_ERROR;
    }
    if (HAL_ADC_Start(&hadc2) != HAL_OK)
    {
        return HAL_ERROR;
    }
    if (HAL_ADCEx_MultiModeStart_DMA(&hadc1, (uint32_t *)g_dma_ring, ADC_DMA_RING_HALFWORDS) != HAL_OK)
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

    HAL_TIM_Base_Stop(&htim2);

    for (volatile uint32_t i = 0; i < 400U; i++)
    {
        __NOP();
    }

    (void)get_produced_frames_snapshot();
    g_running = 0U;

    HAL_ADCEx_MultiModeStop_DMA(&hadc1);
    HAL_ADC_Stop(&hadc2);
    HAL_ADC_Stop(&hadc3);

    /* Final drain from DMA ring into CCMRAM FIFO */
    ADC_Sync_Pump();
}
