#ifndef __ADC_SYNC_H__
#define __ADC_SYNC_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

#define ADC_SYNC_CHANNELS        3U
#define ADC_SYNC_VREF_V          3.3f
#define ADC_SYNC_MAX_CODE        4095.0f
#define ADC_SYNC_LSB_V           (ADC_SYNC_VREF_V / ADC_SYNC_MAX_CODE)
#define ADC_SYNC_BYTES_PER_FRAME (ADC_SYNC_CHANNELS * sizeof(uint16_t)) /* 6 bytes */

/* Stage 1 (Main SRAM, DMA2_Stream0): 12288 frames x 6 B = 73,728 B (72 KB) */
#define ADC_DMA_RING_FRAMES      12288U
#define ADC_DMA_RING_HALFWORDS   (ADC_DMA_RING_FRAMES * ADC_SYNC_CHANNELS)

/* Stage 2 (64 KB CCMRAM, CPU-pumped during SD wait): 10752 frames x 6 B = 64,512 B (63 KB) */
/* Combined with 24 KB SD TX buffer = 27,136 frames (159 KB) -> 271.4 ms @ 100 kHz! */
#define ADC_CCM_FIFO_FRAMES      10752U
#define ADC_CCM_FIFO_HALFWORDS   (ADC_CCM_FIFO_FRAMES * ADC_SYNC_CHANNELS)

extern ADC_HandleTypeDef hadc1;
extern ADC_HandleTypeDef hadc2;
extern ADC_HandleTypeDef hadc3;
extern DMA_HandleTypeDef hdma_adc1;
extern TIM_HandleTypeDef htim2;

HAL_StatusTypeDef ADC_Sync_Start(uint32_t sample_rate_hz);
void ADC_Sync_Stop(void);

/* Pumps completed DMA frames from SRAM ring into 63 KB CCMRAM FIFO (also called during SD wait) */
void ADC_Sync_Pump(void);

/* Returns total frames currently buffered (CCMRAM FIFO + SRAM DMA ring) and fetches cumulative drops */
uint32_t ADC_Sync_BufferedFrames(uint32_t *out_dropped_delta, uint32_t *out_overflow_delta);

/* Copies up to max_frames from the 2-stage FIFO into an isolated SRAM TX buffer */
uint32_t ADC_Sync_ReadRawToBuffer(uint16_t *dst_raw, uint32_t max_frames, float *last_frame_volts);

#ifdef __cplusplus
}
#endif

#endif /* __ADC_SYNC_H__ */
