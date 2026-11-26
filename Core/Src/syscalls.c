#include "main.h"
#include <errno.h>
#include <sys/stat.h>

/* Redirect printf/stdout to USART1 (PA9 TX, 115200 8N1) */
int _write(int file, char *ptr, int len)
{
    (void)file;
    if (huart1.Instance == USART1)
    {
        HAL_UART_Transmit(&huart1, (uint8_t *)ptr, (uint16_t)len, 100);
    }
    return len;
}

int _close(int file)
{
    (void)file;
    return -1;
}

int _fstat(int file, struct stat *st)
{
    (void)file;
    st->st_mode = S_IFCHR;
    return 0;
}

int _isatty(int file)
{
    (void)file;
    return 1;
}

int _lseek(int file, int ptr, int dir)
{
    (void)file;
    (void)ptr;
    (void)dir;
    return 0;
}

int _read(int file, char *ptr, int len)
{
    (void)file;
    (void)ptr;
    (void)len;
    return 0;
}
