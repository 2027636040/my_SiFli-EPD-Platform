#ifndef NOTES_HOST_STORAGE_FILE_H
#define NOTES_HOST_STORAGE_FILE_H
#include "storage.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool storage_file_recover(const char *path);
bool storage_file_commit(const char *temporary, const char *path);
bool storage_file_replace(const char *path, const void *data, size_t size);
bool storage_file_import(const char *source, const char *destination);
bool storage_file_import_session(const char *source, const char *destination,
                                 storage_volume_t volume, uint32_t expected_session);
#endif
