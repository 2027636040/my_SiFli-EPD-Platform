#ifndef NOTES_HOST_STORAGE_H
#define NOTES_HOST_STORAGE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STORAGE_PATH_MAX 512
#define STORAGE_SD_ROOT "/sdcard"
#define STORAGE_FLASH_ROOT "/flash"

typedef enum { STORAGE_FLASH = 0, STORAGE_SD = 1, STORAGE_COUNT = 2 } storage_volume_t;
typedef struct { uint64_t total, used; } storage_info_t;

void storage_lock(void);
void storage_unlock(void);
bool storage_available(storage_volume_t volume);
bool storage_session_valid(storage_volume_t volume, uint32_t session);
uint32_t storage_card_session(void);
bool storage_mkdirs(const char *path);
bool storage_info(storage_volume_t volume, storage_info_t *out);
bool storage_release_requested(void);
#endif
