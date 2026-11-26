#ifndef __ADC_SYNC_H__
#define __ADC_SYNC_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

#define ADC_SYNC_CHANNELS       3U
#define ADC_SYNC_VREF_V         3.3f
#define ADC_SYNC_MAX_CODE       4095.0f
#define ADC_SYNC_LSB_V          (ADC_SYNC_VREF_V / ADC_SYNC_MAX_CODE)

/* 8192 frames x 3 channels x 2 bytes = 48 KB circular raw DMA buffer in SRAM */
#define ADC_RAW_RING_FRAMES     8192U
#define ADC_RAW_RING_HALFWORDS  (ADC_RAW_RING_FRAMES * ADC_SYNC_CHANNELS)

extern ADC_HandleTypeDef hadc1;
extern ADC_HandleTypeDef hadc2;
extern ADC_HandleTypeDef hadc3;
extern DMA_HandleTypeDef hdma_adc1;
extern TIM_HandleTypeDef htim2;

HAL_StatusTypeDef ADC_Sync_Start(uint32_t sample_rate_hz);
void ADC_Sync_Stop(void);

/* Returns number of complete 3-channel frames available to read in ring buffer */
uint32_t ADC_Sync_AvailableFrames(uint32_t *out_dropped_now, uint32_t *out_overflow_events);

/* Reads up to max_frames from ring buffer and converts to float32 Volts [ch1, ch2, ch3] */
uint32_t ADC_Sync_ReadVolts(float *dst_volts, uint32_t max_frames, float *last_frame_volts);

#ifdef __cplusplus
}
#endif

#endif /* __ADC_SYNC_H__ */
