#ifndef NOTES_HOST_UNISTD_H
#define NOTES_HOST_UNISTD_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
#define unlink notes_host_unlink
int close(int fd);
int read(int fd, void *out, size_t size);
int write(int fd, const void *data, size_t size);
off_t lseek(int fd, off_t position, int origin);
int unlink(const char *path);
int rmdir(const char *path);
int fsync(int fd);
uint32_t rt_tick_get(void);
void rt_thread_yield(void);
#endif
