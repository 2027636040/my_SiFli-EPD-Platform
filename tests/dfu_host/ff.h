/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DFU_HOST_FF_H
#define DFU_HOST_FF_H

#include <stdint.h>
#include <stdio.h>

#define FF_LFN_UNICODE 2
#define FF_USE_LFN     1
#define FF_FS_READONLY 0
#define FF_FS_MINIMIZE 0
#define FF_MIN_SS      512
#define FF_MAX_SS      512

typedef unsigned int UINT;
typedef uint32_t DWORD;
typedef uint32_t FSIZE_t;
typedef uint8_t BYTE;

typedef enum
{
    FR_OK = 0,
    FR_DISK_ERR,
    FR_INT_ERR,
    FR_NOT_READY,
    FR_NO_FILE,
    FR_NO_PATH,
    FR_INVALID_NAME,
    FR_DENIED,
    FR_EXIST,
} FRESULT;

#define FA_READ       0x01
#define FA_WRITE      0x02
#define FA_CREATE_NEW 0x04

typedef struct
{
    BYTE csize;
    uint16_t ssize;
} FATFS;

typedef struct
{
    FILE *fp;
    FSIZE_t size;
    FSIZE_t pos;
    int open;
} FIL;

FRESULT f_open(FIL *fp, const char *path, BYTE mode);
FRESULT f_close(FIL *fp);
FRESULT f_read(FIL *fp, void *buff, UINT btr, UINT *br);
FRESULT f_write(FIL *fp, const void *buff, UINT btw, UINT *bw);
FRESULT f_lseek(FIL *fp, FSIZE_t ofs);
FRESULT f_sync(FIL *fp);
FRESULT f_unlink(const char *path);
FRESULT f_mkdir(const char *path);
FRESULT f_getfree(const char *path, DWORD *nclst, FATFS **fatfs);

static inline FSIZE_t f_tell(const FIL *fp) { return fp ? fp->pos : 0; }
static inline FSIZE_t f_size(const FIL *fp) { return fp ? fp->size : 0; }

#endif
