#ifndef __LOGGER_SD_H__
#define __LOGGER_SD_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

#define LOGGER_CONFIG_FILE         "0:/adc_config.txt"
#define LOGGER_HEADER_SIZE         1024U
#define LOGGER_DEFAULT_RATE_HZ     100U
#define LOGGER_ERR_USB_HOST_ACTIVE 0x600U

typedef enum
{
    LOGGER_STATE_STOPPED  = 0,
    LOGGER_STATE_SAMPLING = 1,
    LOGGER_STATE_ERROR    = 2
} LoggerState_t;

typedef struct
{
    uint32_t magic;                  /* 0x41444333 ("ADC3") */
    uint32_t state;                  /* LoggerState_t */
    uint32_t sample_rate_hz;         /* Active configured rate (100..1000000) */
    uint32_t config_created_default; /* 1 if adc_config.txt was missing & created */
    uint32_t last_error;             /* 0 = OK, else error code */
    uint32_t total_frames;           /* Total 3-ch frames written in current/last session */
    uint32_t dropped_frames;         /* Frames dropped due to SD write bandwidth limit */
    uint32_t overflow_events;        /* Number of ring buffer overflow events */
    uint32_t session_count;          /* Total completed/started sessions */
    uint32_t last_file_size;         /* Final binary file size (1024 + total_frames * 12) */
    uint32_t start_tick_ms;
    uint32_t stop_tick_ms;
    float    last_volts[3];          /* Latest [PA0, PA1, PA2] voltage readings (V) */
    char     active_filename[32];    /* e.g. "0:/adc_0001.bin" */
} LoggerStatus_t;

extern volatile LoggerStatus_t g_logger_status;

HAL_StatusTypeDef Logger_InitOnBoot(void);
HAL_StatusTypeDef Logger_SetConfigRate(uint32_t rate_hz);
HAL_StatusTypeDef Logger_StartSampling(void);
HAL_StatusTypeDef Logger_StopSampling(void);
void Logger_ProcessSampling(void);

#ifdef __cplusplus
}
#endif

#endif /* __LOGGER_SD_H__ */
