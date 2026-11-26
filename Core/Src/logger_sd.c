#include "logger_sd.h"
#include "adc_sync.h"
#include "usb_device.h"
#include "ff.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 4096 frames x 6 bytes = 24,576 bytes (exact 48 SD sectors, isolated SRAM DMA TX buffer) */
#define WRITE_CHUNK_FRAMES 4096U

static const uint32_t kAllowedRatesHz[] = {
    1U,
    10U,
    100U,
    1000U,
    10000U,
    50000U,
    100000U
};

static FATFS g_fs;
static FIL   g_data_file;
static uint8_t g_fs_mounted    = 0U;
static uint32_t g_prealloc_mb  = 0U;

/* Dedicated 24 KB aligned SRAM buffer for SDIO TX DMA (never touched by ADC DMA) */
static uint16_t g_sd_tx_buf[WRITE_CHUNK_FRAMES * ADC_SYNC_CHANNELS] __attribute__((aligned(4)));
static uint8_t  g_header_buf[LOGGER_HEADER_SIZE] __attribute__((aligned(4)));

volatile LoggerStatus_t g_logger_status __attribute__((used));

static uint32_t snap_to_allowed_rate(uint32_t hz)
{
    const uint32_t count = (uint32_t)(sizeof(kAllowedRatesHz) / sizeof(kAllowedRatesHz[0]));
    for (uint32_t i = 0; i < count; i++)
    {
        if (hz == kAllowedRatesHz[i])
        {
            return hz;
        }
    }
    uint32_t best = kAllowedRatesHz[0];
    uint32_t best_diff = (hz > best) ? (hz - best) : (best - hz);
    for (uint32_t i = 1U; i < count; i++)
    {
        uint32_t cand = kAllowedRatesHz[i];
        uint32_t diff = (hz > cand) ? (hz - cand) : (cand - hz);
        if (diff < best_diff)
        {
            best = cand;
            best_diff = diff;
        }
    }
    return best;
}

static uint32_t parse_rate_from_text(const char *text)
{
    const char *p = text;
    while (*p != '\0')
    {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        {
            p++;
        }
        if (*p == '\0')
        {
            break;
        }
        if (*p == '#')
        {
            while (*p != '\0' && *p != '\n')
            {
                p++;
            }
            continue;
        }

        const char *line_end = p;
        while (*line_end != '\0' && *line_end != '\n' && *line_end != '\r')
        {
            line_end++;
        }

        const char *q = p;
        while (q < line_end && !isdigit((unsigned char)*q))
        {
            q++;
        }

        if (q < line_end)
        {
            char *endptr = NULL;
            unsigned long val = strtoul(q, &endptr, 10);
            if (endptr > q && val > 0UL)
            {
                while (endptr < line_end && (*endptr == ' ' || *endptr == '\t'))
                {
                    endptr++;
                }
                uint32_t mult = 1U;
                if (endptr < line_end)
                {
                    char u = (char)tolower((unsigned char)*endptr);
                    if (u == 'k')
                    {
                        mult = 1000U;
                    }
                    else if (u == 'm')
                    {
                        mult = 1000000U;
                    }
                }
                return snap_to_allowed_rate((uint32_t)val * mult);
            }
        }

        p = line_end;
    }

    return LOGGER_DEFAULT_RATE_HZ;
}

static FRESULT write_default_config_file(uint32_t rate_hz)
{
    FIL cfg;
    FRESULT fr = f_open(&cfg, LOGGER_CONFIG_FILE, FA_CREATE_ALWAYS | FA_WRITE);
    if (fr != FR_OK)
    {
        return fr;
    }

    char content[384];
    int len = snprintf(content, sizeof(content),
                       "# WeActStudio STM32F405 3-Channel Simultaneous ADC Config\r\n"
                       "# Supported sample rates (Hz): 1, 10, 100, 1000, 10000, 50000, 100000\r\n"
                       "# You can also write: 1 Hz, 10 Hz, 100 Hz, 1 kHz, 10 kHz, 50 kHz, 100 kHz\r\n"
                       "# Pins: CH1=PA0 (ADC1), CH2=PA1 (ADC2), CH3=PA2 (ADC3)\r\n"
                       "SAMPLE_RATE_HZ=%lu\r\n",
                       (unsigned long)rate_hz);

    UINT bw = 0;
    fr = f_write(&cfg, content, (UINT)len, &bw);
    (void)f_sync(&cfg);
    (void)f_close(&cfg);
    return fr;
}

static FRESULT load_or_create_config(uint32_t *out_rate_hz, uint32_t *out_created_default)
{
    *out_rate_hz         = LOGGER_DEFAULT_RATE_HZ;
    *out_created_default = 0U;

    FIL cfg;
    FRESULT fr = f_open(&cfg, LOGGER_CONFIG_FILE, FA_READ);
    if (fr == FR_NO_FILE)
    {
        fr = write_default_config_file(LOGGER_DEFAULT_RATE_HZ);
        if (fr == FR_OK)
        {
            *out_created_default = 1U;
        }
        return fr;
    }
    if (fr != FR_OK)
    {
        return fr;
    }

    char buf[384];
    UINT br = 0;
    memset(buf, 0, sizeof(buf));
    fr = f_read(&cfg, buf, sizeof(buf) - 1U, &br);
    (void)f_close(&cfg);
    if (fr != FR_OK)
    {
        return fr;
    }

    *out_rate_hz = parse_rate_from_text(buf);
    return FR_OK;
}

static FRESULT find_next_data_filename(char *out_name, size_t max_len)
{
    FILINFO fno;
    for (uint32_t idx = 1U; idx <= 9999U; idx++)
    {
        snprintf(out_name, max_len, "0:/adc_%04lu.bin", (unsigned long)idx);
        FRESULT fr = f_stat(out_name, &fno);
        if (fr == FR_NO_FILE)
        {
            return FR_OK;
        }
        if (fr != FR_OK)
        {
            return fr;
        }
    }
    snprintf(out_name, max_len, "0:/adc_9999.bin");
    return FR_OK;
}

static uint32_t try_preallocate_contiguous(FIL *fp, uint32_t sample_rate_hz)
{
    /* Pre-allocate contiguous FAT32 clusters to eliminate FAT1/FAT2 random-seek stalls during logging */
    static const uint32_t kHighCandidatesMB[] = { 64U, 32U, 16U, 8U };
    static const uint32_t kMidCandidatesMB[]  = { 16U, 8U, 4U };
    static const uint32_t kLowCandidatesMB[]  = { 1U };

    const uint32_t *list = kLowCandidatesMB;
    uint32_t count = 1U;

    if (sample_rate_hz >= 50000U)
    {
        list  = kHighCandidatesMB;
        count = 4U;
    }
    else if (sample_rate_hz >= 10000U)
    {
        list  = kMidCandidatesMB;
        count = 3U;
    }

    for (uint32_t i = 0; i < count; i++)
    {
        FSIZE_t bytes = (FSIZE_t)list[i] * (FSIZE_t)(1024U * 1024U);
        if (f_expand(fp, bytes, 1) == FR_OK)
        {
            return list[i];
        }
    }
    return 0U;
}

static void build_1kb_header(uint8_t *buf, const char *status_str)
{
    memset(buf, 0, LOGGER_HEADER_SIZE);

    uint32_t duration_ms = 0U;
    if (g_logger_status.stop_tick_ms >= g_logger_status.start_tick_ms)
    {
        duration_ms = g_logger_status.stop_tick_ms - g_logger_status.start_tick_ms;
    }

    (void)snprintf((char *)buf, LOGGER_HEADER_SIZE,
                   "MAGIC=STM32F405_ADC3CH_V2\n"
                   "STATUS=%s\n"
                   "BOARD=WeActStudio_STM32F405RGT6\n"
                   "MODE=TRIPLE_REGULAR_SIMULTANEOUS\n"
                   "CHANNELS=3\n"
                   "CH1_PIN=PA0 (ADC1_IN0)\n"
                   "CH2_PIN=PA1 (ADC2_IN1)\n"
                   "CH3_PIN=PA2 (ADC3_IN2)\n"
                   "SAMPLE_RATE_HZ=%lu\n"
                   "ADC_RESOLUTION_BITS=12\n"
                   "ADC_MAX_CODE=4095\n"
                   "VREF_V=3.300000\n"
                   "SCALE_V_PER_LSB=0.0008058608\n"
                   "DATA_FORMAT=UINT16_LE\n"
                   "DATA_UNIT=V\n"
                   "BYTES_PER_FRAME=%u\n"
                   "HEADER_SIZE_BYTES=%u\n"
                   "TOTAL_FRAMES=%lu\n"
                   "DROPPED_FRAMES=%lu\n"
                   "OVERFLOW_EVENTS=%lu\n"
                   "PREALLOC_MB=%lu\n"
                   "DURATION_MS=%lu\n"
                   "PAYLOAD_OFFSET_BYTES=%u\n"
                   "END_HEADER\n",
                   status_str,
                   (unsigned long)g_logger_status.sample_rate_hz,
                   (unsigned int)ADC_SYNC_BYTES_PER_FRAME,
                   (unsigned int)LOGGER_HEADER_SIZE,
                   (unsigned long)g_logger_status.total_frames,
                   (unsigned long)g_logger_status.dropped_frames,
                   (unsigned long)g_logger_status.overflow_events,
                   (unsigned long)g_prealloc_mb,
                   (unsigned long)duration_ms,
                   (unsigned int)LOGGER_HEADER_SIZE);
}

static HAL_StatusTypeDef mount_sd(void)
{
    if (g_fs_mounted)
    {
        return HAL_OK;
    }
    FRESULT fr = f_mount(&g_fs, "0:", 1);
    if (fr != FR_OK)
    {
        g_logger_status.last_error = 0x100U | (uint32_t)fr;
        return HAL_ERROR;
    }
    g_fs_mounted = 1U;
    return HAL_OK;
}

static void unmount_sd(void)
{
    if (g_fs_mounted)
    {
        (void)f_mount(NULL, "0:", 0);
        g_fs_mounted = 0U;
    }
}

static HAL_StatusTypeDef flush_frames_to_sd(uint32_t min_chunk_frames)
{
    uint32_t dropped_delta  = 0U;
    uint32_t overflow_delta = 0U;
    uint32_t avail = ADC_Sync_BufferedFrames(&dropped_delta, &overflow_delta);

    g_logger_status.dropped_frames  += dropped_delta;
    g_logger_status.overflow_events += overflow_delta;

    while (avail >= min_chunk_frames && avail > 0U)
    {
        uint32_t req = (avail > WRITE_CHUNK_FRAMES) ? WRITE_CHUNK_FRAMES : avail;
        if (min_chunk_frames >= 1024U && req >= min_chunk_frames)
        {
            req = (req / min_chunk_frames) * min_chunk_frames;
        }

        float last_v[3] = {0.0f, 0.0f, 0.0f};
        uint32_t got = ADC_Sync_ReadRawToBuffer(g_sd_tx_buf, req, last_v);
        if (got == 0U)
        {
            break;
        }

        g_logger_status.last_volts[0] = last_v[0];
        g_logger_status.last_volts[1] = last_v[1];
        g_logger_status.last_volts[2] = last_v[2];

        UINT bytes_to_write = (UINT)(got * ADC_SYNC_BYTES_PER_FRAME);
        UINT bw = 0;
        FRESULT fr = f_write(&g_data_file, g_sd_tx_buf, bytes_to_write, &bw);
        if (fr != FR_OK || bw != bytes_to_write)
        {
            g_logger_status.last_error = 0x300U | (uint32_t)fr;
            return HAL_ERROR;
        }

        g_logger_status.total_frames += got;

        /* Return after one 24 KB burst at high rates so button polling & LED stay responsive */
        if (min_chunk_frames >= 1024U)
        {
            break;
        }

        dropped_delta  = 0U;
        overflow_delta = 0U;
        avail = ADC_Sync_BufferedFrames(&dropped_delta, &overflow_delta);
        g_logger_status.dropped_frames  += dropped_delta;
        g_logger_status.overflow_events += overflow_delta;
    }

    return HAL_OK;
}

HAL_StatusTypeDef Logger_InitOnBoot(void)
{
    memset((void *)&g_logger_status, 0, sizeof(g_logger_status));
    g_logger_status.magic          = 0x41444333U;
    g_logger_status.state          = LOGGER_STATE_STOPPED;
    g_logger_status.sample_rate_hz = LOGGER_DEFAULT_RATE_HZ;

    if (mount_sd() != HAL_OK)
    {
        g_logger_status.state = LOGGER_STATE_ERROR;
        printf("[BOOT] SD mount failed (err=0x%lX)\r\n", (unsigned long)g_logger_status.last_error);
        return HAL_ERROR;
    }

    uint32_t rate_hz = LOGGER_DEFAULT_RATE_HZ;
    uint32_t created = 0U;
    FRESULT fr = load_or_create_config(&rate_hz, &created);
    unmount_sd();

    if (fr != FR_OK)
    {
        g_logger_status.last_error = 0x200U | (uint32_t)fr;
        g_logger_status.state      = LOGGER_STATE_ERROR;
        printf("[BOOT] Config load/create failed (FRESULT=%d)\r\n", (int)fr);
        return HAL_ERROR;
    }

    g_logger_status.sample_rate_hz         = rate_hz;
    g_logger_status.config_created_default = created;
    g_logger_status.last_error             = 0U;
    g_logger_status.state                  = LOGGER_STATE_STOPPED;

    /* Expose SD card to PC via built-in USB port while idle/stopped */
    USB_MSC_Attach();

    printf("[BOOT] Ready (USB MSC active while stopped)! Config %s (%s) -> %lu Hz\r\n",
           LOGGER_CONFIG_FILE,
           created ? "created default" : "loaded",
           (unsigned long)rate_hz);
    return HAL_OK;
}

HAL_StatusTypeDef Logger_SetConfigRate(uint32_t rate_hz)
{
    if (g_logger_status.state == LOGGER_STATE_SAMPLING)
    {
        return HAL_BUSY;
    }
    USB_MSC_Detach();
    if (mount_sd() != HAL_OK)
    {
        g_logger_status.state = LOGGER_STATE_ERROR;
        return HAL_ERROR;
    }
    uint32_t snapped = snap_to_allowed_rate(rate_hz);
    FRESULT fr = write_default_config_file(snapped);
    unmount_sd();
    if (fr != FR_OK)
    {
        g_logger_status.last_error = 0x240U | (uint32_t)fr;
        g_logger_status.state      = LOGGER_STATE_ERROR;
        return HAL_ERROR;
    }
    g_logger_status.sample_rate_hz = snapped;
    g_logger_status.last_error     = 0U;
    g_logger_status.state          = LOGGER_STATE_STOPPED;
    USB_MSC_Attach();
    return HAL_OK;
}

HAL_StatusTypeDef Logger_StartSampling(void)
{
    if (g_logger_status.state == LOGGER_STATE_SAMPLING)
    {
        return HAL_OK;
    }

    /* Safety interlock: block starting recording while connected to a PC USB host */
    if (USB_MSC_IsHostConnected())
    {
        g_logger_status.last_error = LOGGER_ERR_USB_HOST_ACTIVE;
        printf("[BLOCKED] Board is connected to PC via USB! Disconnect from PC before recording.\r\n");
        return HAL_BUSY;
    }

    /* Detach USB Mass Storage BEFORE STM32 mounts FatFs (prevents FAT corruption!) */
    USB_MSC_Detach();

    g_logger_status.last_error      = 0U;
    g_logger_status.total_frames    = 0U;
    g_logger_status.dropped_frames  = 0U;
    g_logger_status.overflow_events = 0U;
    g_logger_status.last_file_size  = 0U;
    g_prealloc_mb                   = 0U;

    if (mount_sd() != HAL_OK)
    {
        g_logger_status.state = LOGGER_STATE_ERROR;
        printf("[START] SD mount failed (err=0x%lX)\r\n", (unsigned long)g_logger_status.last_error);
        return HAL_ERROR;
    }

    uint32_t rate_hz = LOGGER_DEFAULT_RATE_HZ;
    uint32_t created = 0U;
    FRESULT fr = load_or_create_config(&rate_hz, &created);
    if (fr != FR_OK)
    {
        g_logger_status.last_error = 0x200U | (uint32_t)fr;
        g_logger_status.state      = LOGGER_STATE_ERROR;
        unmount_sd();
        return HAL_ERROR;
    }
    g_logger_status.sample_rate_hz         = rate_hz;
    g_logger_status.config_created_default = created;

    char fname[32];
    fr = find_next_data_filename(fname, sizeof(fname));
    if (fr != FR_OK)
    {
        g_logger_status.last_error = 0x210U | (uint32_t)fr;
        g_logger_status.state      = LOGGER_STATE_ERROR;
        unmount_sd();
        return HAL_ERROR;
    }
    strncpy((char *)g_logger_status.active_filename, fname, sizeof(g_logger_status.active_filename) - 1U);

    fr = f_open(&g_data_file, fname, FA_CREATE_ALWAYS | FA_WRITE);
    if (fr != FR_OK)
    {
        g_logger_status.last_error = 0x220U | (uint32_t)fr;
        g_logger_status.state      = LOGGER_STATE_ERROR;
        unmount_sd();
        return HAL_ERROR;
    }

    /* Pre-allocate contiguous SD sectors BEFORE starting ADC capture */
    g_prealloc_mb = try_preallocate_contiguous(&g_data_file, rate_hz);

    g_logger_status.start_tick_ms = HAL_GetTick();
    g_logger_status.stop_tick_ms  = g_logger_status.start_tick_ms;

    /* Reserve exact 1024-byte (1 KB) header at offset 0 */
    build_1kb_header(g_header_buf, "RECORDING");
    UINT bw = 0;
    fr = f_write(&g_data_file, g_header_buf, LOGGER_HEADER_SIZE, &bw);
    if (fr != FR_OK || bw != LOGGER_HEADER_SIZE)
    {
        g_logger_status.last_error = 0x230U | (uint32_t)fr;
        g_logger_status.state      = LOGGER_STATE_ERROR;
        (void)f_close(&g_data_file);
        unmount_sd();
        return HAL_ERROR;
    }

    if (ADC_Sync_Start(rate_hz) != HAL_OK)
    {
        g_logger_status.last_error = 0x400U;
        g_logger_status.state      = LOGGER_STATE_ERROR;
        (void)f_close(&g_data_file);
        unmount_sd();
        return HAL_ERROR;
    }

    g_logger_status.session_count++;
    g_logger_status.state = LOGGER_STATE_SAMPLING;
    printf("[START] Session #%lu -> %s @ %lu Hz (prealloc=%lu MB, 159 KB buffer)\r\n",
           (unsigned long)g_logger_status.session_count,
           fname,
           (unsigned long)rate_hz,
           (unsigned long)g_prealloc_mb);
    return HAL_OK;
}

void Logger_ProcessSampling(void)
{
    if (g_logger_status.state != LOGGER_STATE_SAMPLING)
    {
        return;
    }

    uint32_t min_chunk = WRITE_CHUNK_FRAMES; /* 4096 frames = 24 KB (48 sectors) for >= 50 kHz */
    if (g_logger_status.sample_rate_hz <= 10U)
    {
        min_chunk = 1U;
    }
    else if (g_logger_status.sample_rate_hz <= 100U)
    {
        min_chunk = 32U;
    }
    else if (g_logger_status.sample_rate_hz <= 1000U)
    {
        min_chunk = 256U;
    }
    else if (g_logger_status.sample_rate_hz <= 10000U)
    {
        min_chunk = 1024U;
    }

    if (flush_frames_to_sd(min_chunk) != HAL_OK)
    {
        printf("[ERROR] SD write error (0x%lX), stopping session\r\n",
               (unsigned long)g_logger_status.last_error);
        (void)Logger_StopSampling();
        g_logger_status.state = LOGGER_STATE_ERROR;
    }
}

HAL_StatusTypeDef Logger_StopSampling(void)
{
    if (g_logger_status.state != LOGGER_STATE_SAMPLING)
    {
        return HAL_OK;
    }

    ADC_Sync_Stop();
    g_logger_status.stop_tick_ms = HAL_GetTick();

    /* Drain EVERY remaining frame from both CCMRAM FIFO and SRAM DMA ring */
    while (ADC_Sync_BufferedFrames(NULL, NULL) > 0U)
    {
        if (flush_frames_to_sd(1U) != HAL_OK)
        {
            break;
        }
    }

    /* Truncate pre-allocated contiguous file to exact recorded byte length */
    FSIZE_t exact_size = (FSIZE_t)LOGGER_HEADER_SIZE +
                         ((FSIZE_t)g_logger_status.total_frames * (FSIZE_t)ADC_SYNC_BYTES_PER_FRAME);
    FRESULT fr_trunc = f_lseek(&g_data_file, exact_size);
    if (fr_trunc == FR_OK)
    {
        fr_trunc = f_truncate(&g_data_file);
    }

    /* Rewrite final 1 KB header at offset 0 */
    build_1kb_header(g_header_buf, "COMPLETE");
    FRESULT fr_seek  = f_lseek(&g_data_file, 0);
    UINT bw = 0;
    FRESULT fr_hdr   = (fr_seek == FR_OK) ? f_write(&g_data_file, g_header_buf, LOGGER_HEADER_SIZE, &bw) : fr_seek;
    FRESULT fr_sync  = f_sync(&g_data_file);
    FRESULT fr_close = f_close(&g_data_file);

    FILINFO fno = {0};
    if (f_stat((const char *)g_logger_status.active_filename, &fno) == FR_OK)
    {
        g_logger_status.last_file_size = (uint32_t)fno.fsize;
    }

    unmount_sd();

    if (fr_trunc != FR_OK || fr_hdr != FR_OK || bw != LOGGER_HEADER_SIZE || fr_sync != FR_OK || fr_close != FR_OK)
    {
        g_logger_status.last_error = 0x500U | (uint32_t)fr_hdr;
        g_logger_status.state      = LOGGER_STATE_ERROR;
        return HAL_ERROR;
    }

    g_logger_status.state = LOGGER_STATE_STOPPED;

    /* Re-attach USB Mass Storage so PC immediately sees the newly written adc_XXXX.bin */
    USB_MSC_Attach();

    printf("[STOP] Saved %s: %lu frames (%lu bytes, dropped=%lu, prealloc=%lu MB)\r\n",
           (const char *)g_logger_status.active_filename,
           (unsigned long)g_logger_status.total_frames,
           (unsigned long)g_logger_status.last_file_size,
           (unsigned long)g_logger_status.dropped_frames,
           (unsigned long)g_prealloc_mb);
    return HAL_OK;
}
